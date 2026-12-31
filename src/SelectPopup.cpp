#include "SelectPopup.hpp"

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace {
    constexpr float kWidth = 420.f, kHeight = 280.f;
    constexpr float kViewWidth = 396.f, kViewHeight = 206.f;
    CCPoint const kViewCorner{12.f, 40.f};
}

SelectPopup* SelectPopup::create(std::shared_ptr<pix::Animation> image, pix::Grid grid, std::vector<pix::Area> sprites, pix::Area part, Function<void(pix::Area)> done) {
    auto ret = new SelectPopup();
    if (ret->init(std::move(image), grid, std::move(sprites), part, std::move(done))) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool SelectPopup::init(std::shared_ptr<pix::Animation> image, pix::Grid grid, std::vector<pix::Area> sprites, pix::Area part, Function<void(pix::Area)> done) {
    if (!Popup::init(kWidth, kHeight, "GJ_square05.png")) return false;
    m_image = std::move(image);
    m_grid = grid;
    m_sprites = std::move(sprites);
    m_part = part;
    m_done = std::move(done);
    this->setTitle("Click a sprite or drag a box", "goldFont.fnt", .5f, 16.f);

    auto const& first = m_image->frames[0];
    m_width = static_cast<float>(first.width), m_height = static_cast<float>(first.height);
    auto pixels = first.rgba;
    for (size_t i = 0; i < pixels.size(); i++) pixels[i] = i % 4 == 3 ? pixels[i] : static_cast<uint8_t>(pixels[i] * pixels[i | 3] / 255);
    auto texture = new CCTexture2D();
    bool ok = texture->initWithData(pixels.data(), kCCTexture2DPixelFormat_RGBA8888, first.width, first.height, {m_width, m_height});
    texture->autorelease();
    if (!ok) return false;
    m_fit = std::min(kViewWidth / m_width, kViewHeight / m_height);
    // Enlarged pixels stay sharp, shrunk ones get smooth.
    m_fit * CCDirector::get()->getContentScaleFactor() >= 1 || m_grid.size > 0 ? texture->setAliasTexParameters() : texture->setAntiAliasTexParameters();

    auto back = CCLayerColor::create({60, 60, 75, 255}, kViewWidth, kViewHeight);
    back->setPosition(kViewCorner);
    m_mainLayer->addChild(back);
    auto clip = CCClippingNode::create(CCLayerColor::create({255, 255, 255, 255}, kViewWidth, kViewHeight));
    clip->setPosition(kViewCorner);
    clip->setContentSize({kViewWidth, kViewHeight});
    m_mainLayer->addChild(clip);
    m_view = clip;
    m_picture = CCNode::create();
    clip->addChild(m_picture);
    auto sprite = CCSprite::createWithTexture(texture);
    sprite->setAnchorPoint({0.f, 0.f});
    sprite->setScaleX(m_width / sprite->getContentSize().width);
    sprite->setScaleY(m_height / sprite->getContentSize().height);
    m_picture->addChild(sprite);
    m_lines = CCDrawNode::create();
    m_lines->disableDrawArea();
    // Lines are see-through in part, which the usual blending of this node does not expect.
    m_lines->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    m_picture->addChild(m_lines);

    m_info = CCLabelBMFont::create("", "chatFont.fnt");
    m_info->setAnchorPoint({0.f, .5f});
    m_info->setPosition(kViewCorner.x + 2.f, 21.f);
    m_mainLayer->addChild(m_info);

    auto addButton = [this](char const* text, char const* look, float x, auto action) {
        auto label = ButtonSprite::create(text, "goldFont.fnt", look, .8f);
        label->setScale(.6f);
        auto button = CCMenuItemExt::createSpriteExtra(label, [action](CCMenuItemSpriteExtra*) { action(); });
        button->setPosition(x, 21.f);
        m_buttonMenu->addChild(button);
    };
    auto finish = [this](pix::Area chosen) {
        auto done = std::move(m_done);
        this->onClose(nullptr);
        if (done) done(chosen);
    };
    addButton("Whole picture", "GJ_button_05.png", 270.f, [finish] { finish({}); });
    addButton("Use this", "GJ_button_01.png", 370.f, [this, finish] { finish(m_part); });

    m_picture->setScale(m_fit);
    zoom(m_fit, m_view->convertToWorldSpace({kViewWidth / 2, kViewHeight / 2}));
    this->setMouseEnabled(true);
    return true;
}

CCPoint SelectPopup::pixelAt(CCPoint world) {
    auto point = m_picture->convertToNodeSpace(world);
    return ccp(point.x, m_height - point.y);
}

void SelectPopup::zoom(float scale, CCPoint world) {
    auto fixed = m_picture->convertToNodeSpace(world), at = m_view->convertToNodeSpace(world);
    m_picture->setScale(std::clamp(scale, m_fit, std::max(m_fit, 12.f)));
    float now = m_picture->getScale();
    // No empty space next to a picture that is larger than the view, and a smaller one is centered.
    auto along = [](float wanted, float size, float room) { return size <= room ? (room - size) / 2 : std::clamp(wanted, room - size, 0.f); };
    m_picture->setPosition(along(at.x - fixed.x * now, m_width * now, kViewWidth), along(at.y - fixed.y * now, m_height * now, kViewHeight));
    redraw();
}

void SelectPopup::choose(CCPoint from, CCPoint to) {
    auto range = [&](float a, float b, float start, float most, int& first, int& length) {
        if (a > b) std::swap(a, b);
        float cell = m_grid.size > 0 ? m_grid.size : 1.f;
        a = std::floor((std::clamp(a, 0.f, most - 1) - start) / cell) * cell + start;
        b = std::ceil((std::clamp(b, 1.f, most) - start) / cell) * cell + start;
        first = std::max(0, static_cast<int>(std::lround(a)));
        length = std::max(1, std::min(static_cast<int>(most), static_cast<int>(std::lround(b))) - first);
    };
    range(from.x, to.x, m_grid.size > 0 ? m_grid.x : 0.f, m_width, m_part.x, m_part.w);
    range(from.y, to.y, m_grid.size > 0 ? m_grid.y : 0.f, m_height, m_part.y, m_part.h);
}

void SelectPopup::redraw() {
    m_lines->clear();
    float const line = 1.f / m_picture->getScale();
    auto box = [&](float x1, float y1, float x2, float y2, ccColor4F fill, float border, ccColor4F color) {
        if (x2 > x1 && y2 > y1) m_lines->drawRect(ccp(x1, m_height - y2), ccp(x2, m_height - y1), fill, border, color);
    };
    ccColor4F const none{0, 0, 0, 0}, shade{0, 0, 0, .55f};
    for (auto const& s : m_sprites) box(s.x, s.y, s.x + s.w, s.y + s.h, none, line * .5f, {.3f, .75f, 1.f, .8f});
    if (!m_part.empty()) {
        float x1 = m_part.x, y1 = m_part.y, x2 = x1 + m_part.w, y2 = y1 + m_part.h;
        box(0, 0, m_width, y1, shade, 0, none), box(0, y2, m_width, m_height, shade, 0, none);
        box(0, y1, x1, y2, shade, 0, none), box(x2, y1, m_width, y2, shade, 0, none);
        box(x1, y1, x2, y2, none, line, {.4f, 1.f, .4f, 1.f});
    }
    float const cell = m_grid.size > 0 ? m_grid.size : 1.f;
    auto cells = [&](float length) { return std::max(1, static_cast<int>(std::lround(length / cell))); };
    m_info->setString(m_part.empty() ? "Whole picture. Scroll to zoom." : fmt::format("{} x {} pixels", cells(m_part.w), cells(m_part.h)).c_str());
    m_info->limitLabelWidth(190.f, .75f, .1f);
}

bool SelectPopup::ccTouchBegan(CCTouch* touch, CCEvent* event) {
    auto point = m_view->convertToNodeSpace(touch->getLocation());
    if (!CCRect(0.f, 0.f, kViewWidth, kViewHeight).containsPoint(point)) return Popup::ccTouchBegan(touch, event);
    m_dragging = true, m_moved = false;
    m_start = touch->getLocation(), m_startPixel = pixelAt(m_start);
    return true;
}

void SelectPopup::ccTouchMoved(CCTouch* touch, CCEvent* event) {
    if (!m_dragging) return Popup::ccTouchMoved(touch, event);
    if (!m_moved && ccpDistance(m_start, touch->getLocation()) < 4.f) return;
    m_moved = true;
    choose(m_startPixel, pixelAt(touch->getLocation()));
    redraw();
}

void SelectPopup::ccTouchEnded(CCTouch* touch, CCEvent* event) {
    if (!m_dragging) return Popup::ccTouchEnded(touch, event);
    m_dragging = false;
    if (m_moved) return;
    // A click takes the smallest sprite there, or everything if there is none.
    m_part = {};
    for (auto const& s : m_sprites) {
        bool in = m_startPixel.x >= s.x && m_startPixel.y >= s.y && m_startPixel.x < s.x + s.w && m_startPixel.y < s.y + s.h;
        if (in && (m_part.empty() || s.w * s.h < m_part.w * m_part.h)) m_part = s;
    }
    redraw();
}

void SelectPopup::ccTouchCancelled(CCTouch* touch, CCEvent* event) {
    if (!m_dragging) return Popup::ccTouchCancelled(touch, event);
    m_dragging = false;
}

bool SelectPopup::scrollWheel(float y, float) {
    if (y != 0 && !m_dragging) zoom(m_picture->getScale() * (y < 0 ? 1.25f : .8f), geode::cocos::getMousePos());
    return true;
}
