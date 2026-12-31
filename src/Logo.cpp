#include "Logo.hpp"

#include <Geode/ui/GeodeUI.hpp>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <typeinfo>

using namespace geode::prelude;

namespace {
    constexpr float kLoop = 8.f;                     // seconds
    constexpr float kErase = 7.4f, kEraseLength = .35f;
    constexpr int kFrames = 10, kColumns = 5;        // each letter's sheet: from the first dot of the pen to all of it
    constexpr float kWobbles = 6.f;                  // new poses per second, like a cartoon drawn by hand

    struct Letter {
        char const* file;
        float x, y;           // middle, in the units of the pictures: 4 pixels each
        float start, length;  // when the pen writes it
    };
    // In the order a pen would write them.
    Letter const kLetters[] = {
        {"logo-g.png"_spr, 12.f, 34.5f, .1f, .4f},
        {"logo-d.png"_spr, 36.f, 53.5f, .5f, .35f},
        {"logo-a.png"_spr, 57.5f, 57.f, .85f, .3f},
        {"logo-r.png"_spr, 77.f, 57.5f, 1.15f, .25f},
        {"logo-t.png"_spr, 98.5f, 36.5f, 1.4f, .5f},
        {"logo-bang.png"_spr, 129.5f, 65.5f, 2.05f, .2f},
        {"logo-dot.png"_spr, 127.5f, 37.5f, 2.35f, .05f},
    };
    constexpr float kWide = 135.f, kHigh = 91.f;

    float hop(float time, float start) {
        float p = (time - start) / .4f;
        return p <= 0.f || p >= 1.f ? 0.f : 4.f * p * (1.f - p);
    }

    // Always the same for the same pose, from -1 to 1.
    float jitter(int letter, int pose) {
        return std::sin(letter * 12.9f + pose * 78.2f);
    }
}

Logo* Logo::create(float width, bool card) {
    auto ret = new Logo();
    if (ret->init(width, card)) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool Logo::init(float width, bool card) {
    if (!CCNode::init()) return false;
    this->setAnchorPoint({.5f, .5f});
    auto page = CCNode::create();
    page->setContentSize({kWide, kHigh});
    page->setAnchorPoint({.5f, .5f});
    if (card) {
        auto paper = CCSprite::create("logo-card.png"_spr);
        if (!paper) return false;
        this->setContentSize(paper->getContentSize());
        paper->setPosition(paper->getContentSize() / 2);
        this->addChild(paper);
        page->setScale(this->getContentWidth() * .91f / kWide);
    }
    else this->setContentSize(page->getContentSize());
    page->setPosition(this->getContentSize() / 2);
    this->addChild(page, 1);
    for (auto const& letter : kLetters) {
        auto sprite = CCSprite::create(letter.file);
        if (!sprite) return false;
        auto size = sprite->getTexture()->getContentSize();
        m_cells.push_back({size.width / kColumns, size.height * kColumns / kFrames});
        page->addChild(sprite);
        m_letters.push_back(sprite);
    }
    this->setScale(width / this->getContentWidth());
    show();
    this->scheduleUpdate();
    return true;
}

void Logo::update(float dt) {
    m_time = std::fmod(m_time + std::min(dt, .1f), kLoop);
    show();
}

void Logo::show() {
    int pose = static_cast<int>(m_time * kWobbles);
    for (int n = 0; n < static_cast<int>(m_letters.size()); n++) {
        auto const& letter = kLetters[n];
        auto sprite = m_letters[n];
        float drawn = std::clamp((m_time - letter.start) / letter.length, 0.f, 1.f);
        // At the end the pen takes everything back quickly.
        if (m_time > kErase) drawn = std::clamp(1.f - (m_time - kErase) / kEraseLength, 0.f, 1.f);
        int frame = static_cast<int>(std::ceil(drawn * kFrames)) - 1;
        sprite->setVisible(frame >= 0);
        if (frame < 0) continue;
        auto cell = m_cells[n];
        sprite->setTextureRect({frame % kColumns * cell.width, static_cast<float>(frame / kColumns) * cell.height, cell.width, cell.height});
        float lift = 0;
        if (n >= 5) lift = (hop(m_time, 3.f) + hop(m_time, 3.45f) + hop(m_time, 5.6f) + hop(m_time, 6.05f)) * (n == 5 ? 9.f : 5.f);
        else lift = hop(m_time, 4.3f + n * .12f) * 6.f;  // a wave through the letters
        sprite->setPosition({letter.x + jitter(n + 7, pose) * .5f, letter.y + jitter(n + 13, pose) * .5f + lift});
        sprite->setRotation(jitter(n, pose) * (n == 6 ? 0.f : 1.6f));
    }
}
// The logo in Geode's mod list and on the mod's page moves too.
$on_mod(Loaded) {
    ModLogoUIEvent().listen([](CCNode* node, std::string_view id, std::optional<Mod*>) {
        // Geode sends whole list rows through the same event.
        if (!node || id != Mod::get()->getID() || !std::string_view(typeid(*node).name()).contains("ModLogoSprite")) return false;
        auto old = node->getChildByID("animated-logo"_spr);
        if (!old) {
            auto size = node->getContentSize();
            auto logo = Logo::create(size.width, true);
            if (!logo) return false;  // the still picture stays
            logo->setID("animated-logo"_spr);
            logo->setPosition(size / 2);
            node->addChild(logo, 10);
            old = logo;
        }
        for (auto child : node->getChildrenExt()) child->setVisible(child == old);
        return false;
    }).leak();
}
