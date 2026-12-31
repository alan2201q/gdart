#pragma once

#include "Converter.hpp"

#include <Geode/Geode.hpp>

namespace pix {
    constexpr int kSquare = 211;  // plain square, one block large, fully recolorable

    // Puts the picture in the middle of the screen as one undo step. `blocks` is the length of its longest side.
    // Animations start by themselves shortly before the picture comes into view, and loop.
    // Returns the number of objects.
    geode::Result<int> place(EditorUI* ui, Result const& picture, float blocks);
    // Objects it will take at this size: very large rectangles are cut up.
    int countObjects(Result const& picture, float blocks);
}
