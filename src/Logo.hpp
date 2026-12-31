#pragma once

#include <Geode/Geode.hpp>

#include <vector>

// The hand-drawn "gdart!" logo. A pen writes it letter by letter, then it wobbles and hops.
class Logo : public cocos2d::CCNode {
public:
    // With a card it sits on a square sheet of paper. Null if the pictures are missing.
    static Logo* create(float width, bool card = false);
    void replay() { m_time = 0; }
    void update(float dt) override;

protected:
    bool init(float width, bool card);
    void show();

    std::vector<cocos2d::CCSprite*> m_letters;
    std::vector<cocos2d::CCSize> m_cells;
    float m_time = 0;
};