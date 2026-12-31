#pragma once

#include "Converter.hpp"

namespace pix {
    // A single picture as in lossy WebP, or an empty one.
    Image decodeVp8(uint8_t const* data, size_t size);

    bool isVideo(std::wstring const& path);  // by its ending
    // MP4 and MOV through Windows, WebM with VP8 or VP9 through libvpx, with transparency.
    // COM has to be running on this thread.
    Animation loadVideo(std::wstring const& path, std::string& error, std::atomic<float>* progress = nullptr);
}
