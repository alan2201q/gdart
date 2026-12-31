#pragma once

#include <Geode/Geode.hpp>
#include <Geode/ui/SliderNode.hpp>

#include <vector>

// A small bar above the editor's toolbar that scales the selected art as a whole. Its pixels stay the same.
class ResizeBar : public cocos2d::CCLayer {
public:
    static bool canResize(EditorUI* ui);  // whether imported art is selected
    static void show(EditorUI* ui);

protected:
    struct Piece {
        GameObject* object;
        cocos2d::CCPoint offset;  // from the first piece, at the original size
        float scaleX, scaleY;
    };

    bool init(EditorUI* ui);
    void resize(float blocks);
    void update(float) override;
    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void registerWithTouchDispatcher() override;

    EditorUI* m_ui = nullptr;
    geode::Ref<cocos2d::CCArray> m_objects;
    std::vector<Piece> m_pieces;
    cocos2d::CCPoint m_middle;               // like the offsets
    float m_blocks = 1, m_factor = 1, m_wanted = 1;  // longest side at the start; factor now and next
    unsigned m_selected = 0;
    bool m_undoable = false, m_finished = false;
    cocos2d::CCLabelBMFont* m_label = nullptr;
};
