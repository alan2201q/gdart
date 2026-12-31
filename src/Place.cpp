#include "Place.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

using namespace geode::prelude;

namespace {
    constexpr float kBlock = 30.f;
    using pix::kSquare;
    constexpr float kGroundOffset = 90.f; // level strings count y from the ground
    // The game stops drawing objects whose middle is about 110 units off screen, however large they are.
    constexpr float kLongest = 200.f;
    // Tiny overlap, so no hairlines show between neighbors.
    constexpr float kOverlap = 0.06f;
    constexpr int kFirstGroup = 1000;

    float unitOf(pix::Result const& picture, float blocks) {
        return blocks * kBlock / std::max(picture.width, picture.height);
    }

    int piecesOf(int pixels, float unit) {
        return std::clamp(static_cast<int>(std::ceil(pixels * unit / kLongest)), 1, pixels);
    }

    // Along the sides of a turned one, in pixels.
    CCSize sizeOf(pix::Rect const& r) {
        return CCSize{r.w - 1 + r.grow[0] + r.grow[1], r.h - 1 + r.grow[2] + r.grow[3]} / std::sqrt(2.f);
    }

    int turnedPieces(float length, float unit) {
        return std::max(1, static_cast<int>(std::ceil(length * unit / kLongest)));
    }

    // Groups that must not be given out: the low ones, which people use for their own things, and those that a trigger
    // refers to without anything being in them yet. The game itself skips those with objects.
    std::unordered_set<int> reservedGroups(LevelEditorLayer* layer) {
        std::unordered_set<int> out;
        for (int n = 1; n < kFirstGroup; n++) out.insert(n);
        for (auto object : CCArrayExt<GameObject*>(layer->m_objects)) {
            auto trigger = typeinfo_cast<EffectGameObject*>(object);
            if (!trigger) continue;
            out.insert({trigger->m_targetGroupID, trigger->m_centerGroupID, trigger->m_targetModCenterID, trigger->m_rotationTargetID});
            if (auto chance = typeinfo_cast<ChanceTriggerGameObject*>(object)) {
                for (auto const& one : chance->m_chanceObjects) out.insert(one.m_groupID);
            }
            if (auto spawn = typeinfo_cast<SpawnTriggerGameObject*>(object)) {
                for (auto const& one : spawn->m_remapObjects) out.insert({one.m_groupID, one.m_chance});
            }
        }
        return out;
    }

    // All colors are made from one pure red channel: turn the hue, scale saturation and brightness.
    void makeRed(LevelEditorLayer* layer, int channel) {
        GJEffectManager* managers[] = {layer->m_levelSettings->m_effectManager, layer->m_effectManager};
        for (auto manager : managers) {
            if (!manager) continue;
            auto action = manager->getColorAction(channel);
            if (!action) continue;
            action->m_fromColor = action->m_toColor = action->m_color = ccColor3B{255, 0, 0};
            action->m_fromOpacity = action->m_toOpacity = action->m_currentOpacity = 1.f;
            action->m_blending = false;
            action->m_playerColor = -1;
            action->m_copyID = 0;
            manager->colorActionChanged(action);
        }
        layer->updateLevelColors();
    }
}

namespace pix {
    int countObjects(Result const& picture, float blocks) {
        float unit = unitOf(picture, blocks);
        int count = 0;
        for (auto const& r : picture.rects) count += r.turned ? turnedPieces(sizeOf(r).width, unit) * turnedPieces(sizeOf(r).height, unit) : piecesOf(r.w, unit) * piecesOf(r.h, unit);
        return count + picture.triggers;
    }

    geode::Result<int> place(EditorUI* ui, Result const& picture, float blocks) {
        auto layer = ui->m_editorLayer;
        if (layer->m_playbackMode != PlaybackMode::Not) return Err("Stop the playtest first.");
        if (picture.rects.empty()) return Err("There is nothing to place.");

        int channel = layer->getNextColorChannel();
        if (channel < 1 || channel > 999) return Err("This level has no free color channel left.");
        auto taken = reservedGroups(layer);
        bool enough = true;
        auto newGroup = [&] {
            int group = layer->getNextFreeGroupID(taken);
            if (group < 1 || group > 9999 || !taken.insert(group).second) enough = false;
            return group;
        };
        int frames = static_cast<int>(picture.delays.size());
        bool moves = frames > 1;
        int group = newGroup();               // the whole picture, to move it around
        std::vector<int> setGroups, steps;    // one for each set of objects, one for each frame
        for (size_t n = 0; moves && n < picture.sets.size(); n++) setGroups.push_back(n ? newGroup() : 0);
        for (int f = 0; moves && f < frames; f++) steps.push_back(newGroup());
        int begin = moves ? newGroup() : 0;
        if (!enough) return Err("This level has not enough free groups left.");
        // Later frames get an editor layer of their own, so the first one stays visible while building.
        int hidden = 0;
        if (moves) {
            for (auto object : CCArrayExt<GameObject*>(layer->m_objects)) hidden = std::max<int>(hidden, object->m_editorLayer);
            hidden = std::max<int>(hidden, layer->m_currentLayer) + 1;
        }

        float unit = unitOf(picture, blocks);
        auto win = CCDirector::sharedDirector()->getWinSize();
        auto middle = layer->m_objectLayer->convertToNodeSpace(ccp(win.width / 2, win.height / 2));
        // Bottom left corner on the grid.
        float left = std::round((middle.x - picture.width * unit / 2) / kBlock) * kBlock;
        float bottom = std::round((middle.y - kGroundOffset - picture.height * unit / 2) / kBlock) * kBlock;

        std::string objects;
        // From the bottom up, so that every Z layer gets a slice of the picture.
        std::vector<Rect const*> order;
        for (auto const& r : picture.rects) order.push_back(&r);
        std::stable_sort(order.begin(), order.end(), [](Rect const* a, Rect const* b) { return a->layer < b->layer; });
        int const total = countObjects(picture, blocks) - picture.triggers;
        int below = 0;
        for (auto one : order) {
            auto const& r = *one;
            auto const& tone = picture.tones[r.color];
            auto hsv = fmt::format("{}a{:.2f}a{:.2f}a0a0", tone.h, tone.s / 100.f, tone.v / 100.f);
            // Everything in units, y down from the top of the picture.
            auto write = [&](float x, float y, float w, float h, int rotation) {
                // 21/22 channels, 41-44 HSV, 24/25 Z layer and order, 121 no touch, 64/67 no fade or enter effect, 128/129 size
                fmt::format_to(
                    std::back_inserter(objects),
                    "1,{},2,{:.4f},3,{:.4f},21,{},22,{},41,1,42,1,43,{},44,{},24,{},25,{},121,1,64,1,67,1,128,{:.3f},129,{:.3f}",
                    kSquare, left + x, bottom + picture.height * unit - y, channel, channel, hsv, hsv,
                    zLayerOf(below++, total), r.layer + 1, std::ceil((w + kOverlap) / kBlock * 1000) / 1000, std::ceil((h + kOverlap) / kBlock * 1000) / 1000
                );
                if (rotation) fmt::format_to(std::back_inserter(objects), ",6,{}", rotation);
                fmt::format_to(std::back_inserter(objects), ",57,{}", group);
                if (moves && r.set) {
                    fmt::format_to(std::back_inserter(objects), ".{}", setGroups[r.set]);
                    if (!picture.sets[r.set][0]) fmt::format_to(std::back_inserter(objects), ",20,{}", hidden);
                }
                objects += ';';
            };
            if (r.turned) {
                // Turned clockwise by 45 degrees, its width runs along x + y (right and down) and its height along x - y.
                auto size = sizeOf(r);
                int across = turnedPieces(size.width, unit), down = turnedPieces(size.height, unit);
                float u1 = r.x - r.grow[0], u2 = r.x + r.w - 1 + r.grow[1], v1 = r.y - r.grow[2], v2 = r.y + r.h - 1 + r.grow[3];
                for (int i = 0; i < across; i++) {
                    for (int j = 0; j < down; j++) {
                        float u = u1 + (u2 - u1) * (i + .5f) / across, v = v1 + (v2 - v1) * (j + .5f) / down;
                        write(((u + v) / 2 + .5f) * unit, ((u - v) / 2 + .5f) * unit, size.width * unit / across, size.height * unit / down, 45);
                    }
                }
                continue;
            }
            int across = piecesOf(r.w, unit), down = piecesOf(r.h, unit);
            for (int i = 0; i < across; i++) {
                for (int j = 0; j < down; j++) {
                    int x1 = r.x + r.w * i / across, x2 = r.x + r.w * (i + 1) / across;
                    int y1 = r.y + r.h * j / down, y2 = r.y + r.h * (j + 1) / down;
                    write((x1 + x2) * unit / 2, (y1 + y2) * unit / 2, (x2 - x1) * unit, (y2 - y1) * unit, 0);
                }
            }
        }

        if (moves) {
            // One trigger waits for the player. It hides all later frames and starts the loop. The loop shows the first frame
            // and starts every other one at its own time, so rounding never adds up and the speed stays that of the GIF.
            float x = std::max(15.f, left - 600.f), y = std::max(bottom + picture.height * unit, 300.f) + 60.f;
            auto trigger = [&](std::string const& what, int in) {
                // 62 spawn triggered, 87 multi trigger, 20 editor layer. Where these are makes no difference, so all of them
                // sit in one spot next to the first one, on a layer of their own.
                fmt::format_to(std::back_inserter(objects), "1,{},2,{:.1f},3,{:.1f},36,1", what.substr(0, 4), in ? x + kBlock : x, y);
                if (in) fmt::format_to(std::back_inserter(objects), ",57,{},62,1,87,1,20,{}", in, hidden + 1);
                objects += what.substr(4) + ";";
            };
            auto toggle = [&](int set, bool on, int in) { trigger(fmt::format("1049,51,{}{}", setGroups[set], on ? ",56,1" : ""), in); };
            // The game looks at triggers 240 times a second. Aiming between two of these moments always hits the same one.
            auto spawn = [&](int target, int time, int in) { trigger(fmt::format("1268,51,{},63,{:.4f}", target, std::max(0., (std::round(time * 0.24) - 0.5) / 240)), in); };
            spawn(begin, 0, 0);
            for (size_t n = 1; n < picture.sets.size(); n++) {
                if (!picture.sets[n][0]) toggle(static_cast<int>(n), false, begin);
            }
            spawn(steps[0], 0, begin);
            int time = 0;
            for (int f = 0; f < frames; f++) {
                auto before = (f + frames - 1) % frames;
                for (size_t n = 1; n < picture.sets.size(); n++) {
                    if (picture.sets[n][f] != picture.sets[n][before]) toggle(static_cast<int>(n), picture.sets[n][f], steps[f]);
                }
                time += picture.delays[f];
                spawn(steps[(f + 1) % frames], time, steps[0]);
            }
        }

        makeRed(layer, channel);
        auto created = layer->createObjectsFromString(objects, true, true);
        if (!created || !created->count()) return Err("The game did not create any objects.");
        auto placed = CCArray::create();
        placed->addObjectsFromArray(created);
        layer->addToUndoList(UndoObject::createWithArray(placed, UndoCommand::Paste), false);
        layer->updateLevelColors();

        ui->deselectAll();
        ui->selectObjects(placed, true);
        ui->updateButtons();
        ui->updateObjectInfoLabel();
        int count = placed->count();
        log::info("placed {} of {} objects, {} frames, {} triggers, channel {}, group {}", count, countObjects(picture, blocks), frames, picture.triggers, channel, group);
        return Ok(count);
    }
}
