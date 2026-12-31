#pragma once

#include "Converter.hpp"

namespace pix {
    bool isWebP(std::vector<uint8_t> const& file);
    // Windows only reads WebP with an extension that many PCs lack.
    Image readWebP(std::vector<uint8_t> const& file, std::string& error);
}
