#pragma once

#include "Converter.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>

#include <memory>

// Shows the whole picture to choose a part of it: click a sprite or drag a box.
class SelectPopup : public geode::Popup {
public:
    // `done` gets the chosen part, an empty one for the whole picture.
    static SelectPopup* create(std::shared_ptr<pix::Animation> image, pix::Grid grid, std::vector<pix::Area> sprites, pix::Area part, geode::Function<void(pix::Area)> done);

protected:
    bool init(std::shared_ptr<pix::Animation> image, pix::Grid grid, std::vector<pix::Area> sprites, pix::Area part, geode::Function<void(pix::Area)> done);

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    bool scrollWheel(float y, float x) override;

    cocos2d::CCPoint pixelAt(cocos2d::CCPoint world);       // in the picture, y down
    void zoom(float scale, cocos2d::CCPoint world);         // what is at that place stays there
    void choose(cocos2d::CCPoint from, cocos2d::CCPoint to);  // a box, widened to whole pixels of the art
    void redraw();

    std::shared_ptr<pix::Animation> m_image;
    pix::Grid m_grid;
    std::vector<pix::Area> m_sprites;
    pix::Area m_part;
    geode::Function<void(pix::Area)> m_done;
    float m_width = 0, m_height = 0, m_fit = 1;
    cocos2d::CCNode* m_view = nullptr;     // the window onto the picture
    cocos2d::CCNode* m_picture = nullptr;  // one unit for each pixel of the file
    cocos2d::CCDrawNode* m_lines = nullptr;
    cocos2d::CCLabelBMFont* m_info = nullptr;
    bool m_dragging = false, m_moved = false;
    cocos2d::CCPoint m_start, m_startPixel;
};
