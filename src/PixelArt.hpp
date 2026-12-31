#pragma once

#include "Converter.hpp"

namespace pix {
    // One pixel for each cell of the grid in that part of the picture.
    std::vector<Image> readCells(Animation const& source, Area part, Grid const& grid);
    // Clears the background of what readCells() gave. Unlike with photos, only that very color belongs to it.
    void clearCells(std::vector<Image>& images, Animation const& source, bool clearGaps);
}
