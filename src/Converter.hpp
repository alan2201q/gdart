#pragma once

// Image -> layered rectangles. Knows nothing about Geometry Dash, so it can be tested outside the game.

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace pix {
    struct Color {
        uint8_t r = 0, g = 0, b = 0;
        bool operator==(Color const&) const = default;
    };

    struct Image {
        int width = 0, height = 0;
        std::vector<uint8_t> rgba;  // straight alpha, top row first
        bool empty() const { return width <= 0 || height <= 0; }
    };

    // One frame for a still image.
    struct Animation {
        std::vector<Image> frames;
        std::vector<int> delays;  // milliseconds
        std::string note;         // something the user should know, mostly empty
    };

    // A part of the picture in its own pixels. Empty: all of it.
    struct Area {
        int x = 0, y = 0, w = 0, h = 0;
        bool empty() const { return w <= 0 || h <= 0; }
        bool operator==(Area const&) const = default;
    };

    // Where the pixels of enlarged pixel art are: how large each one is and where one of them starts. 0: there is no such grid.
    struct Grid {
        float size = 0, x = 0, y = 0;
    };

    constexpr float kManual = -99;  // use the detail, colors and simplify that were set

    constexpr int kMostColors = 128;
    constexpr int kMostPixels = 1024;      // on the longest side of a still
    constexpr int kMostMoviePixels = 256;  // every frame costs memory, time and objects
    constexpr int kMostMovieArt = 400;     // pixel art is never made smaller, so it gets more room

    struct Options {
        int detail = 64;       // pixels on the longest side
        int colors = 16;       // 1 to kMostColors
        int maxFrames = 0;     // longer animations skip frames but keep their speed, 0: all frames
        int maxObjects = 0;    // detail is lowered until the result fits, 0: no limit
        bool removeBackground = false;
        bool clearGaps = false;  // also inside, such as between legs. Would remove white letters from a logo on white.
        int simplify = 4;      // 0 to 20: drop objects that hardly change the picture
        float autoLevel = kManual;  // -3 to 10: choose detail, colors and simplify to match
        Area part;             // only use this part
        bool pixelArt = false;  // take every drawn pixel as it is, instead of detail, colors and simplify
        float pixelSize = 0;   // of that art in the file, 0: find out
        float quality = 10;    // of that art: 10 is exact, less joins similar colors and drops tiny details
        bool slopes = true;    // stills that are not pixel art may use squares turned by 45 degrees
    };

    // Hue in whole degrees, saturation and brightness in hundredths: what the game stores exactly.
    struct Hsv {
        int h = 0, s = 0, v = 0;
    };

    // In pixels of the result, y down. Higher layers are drawn on top.
    // A turned one stands on its corner: x and w count along x + y, y and h along x - y. It covers the pixels whose middle is inside.
    struct Rect {
        int x, y, w, h;
        int color;
        int layer;
        int set = 0;  // when it is visible, see Result::sets
        bool turned = false;
        // Turned: how far it reaches past the outer pixel middles, at the start and end of x + y, then of x - y.
        // 1 covers these pixels fully, .5 cuts their corners.
        float grow[4] = {1, 1, 1, 1};
    };

    // The game draws everything on one Z layer in one go, which only works for 16384 objects. Past that it draws the
    // lowest ones again on top of the picture. So large pictures are spread over several Z layers, with room left for the level.
    // Takes how many objects lie below in the picture and how many there are. One or two layers end at B4, more go up from there.
    constexpr int kMostInZLayer = 12000;
    constexpr int kZLayers[] = {-5, -3, -1, 1, 3, 5, 7, 9, 11};  // B5 to B1, T1 to T4
    inline int zLayerOf(int below, int total) {
        if (total <= kMostInZLayer) return -3;
        constexpr int layers = sizeof(kZLayers) / sizeof(int);
        int each = total / layers + 1;
        if (each < kMostInZLayer) each = kMostInZLayer;
        return kZLayers[below / each];
    }

    // Calls action(x, y) for every pixel of a rectangle.
    template <class Shape, class Action>
    void eachPixel(Shape const& r, Action&& action) {
        if (!r.turned) {
            for (int y = r.y; y < r.y + r.h; y++) {
                for (int x = r.x; x < r.x + r.w; x++) action(x, y);
            }
            return;
        }
        for (int u = r.x; u < r.x + r.w; u++) {
            for (int v = r.y + ((u + r.y) & 1); v < r.y + r.h; v += 2) action((u + v) / 2, (u - v) / 2);
        }
    }

    struct Result {
        int width = 0, height = 0;
        std::vector<Color> palette;  // as the game will show it
        std::vector<Hsv> tones;      // the same colors as HSV
        std::vector<int> pixels;     // the first frame: palette index, or -1 for transparent
        std::vector<std::vector<int>> pictures;  // all frames
        std::vector<int> delays;                 // milliseconds for each frame
        std::vector<std::vector<char>> sets;     // for animations: in which frames a set is visible. Set 0 always is.
        int triggers = 0;                        // that the animation needs
        std::vector<Rect> rects;
        int opaque = 0;              // pixels that are not transparent
        bool reduced = false;        // detail was lowered to stay under maxObjects
        int detail = 0, colors = 0, simplify = 0;  // the settings that were used in the end
        int shades = 0;              // colors that can really be seen
        int blocks = 0;              // suggested size in the level
        float pixelSize = 0;         // of the pixel art that was read, otherwise 0
        float difference = 0;        // to the original, 0 is identical
        std::string error;
    };

    // `progress` goes from 0 to 1 while the work is done, for another thread to read. That thread can set it to kStop
    // when the result is not needed anymore.
    constexpr float kStop = 2;
    Animation load(std::wstring const& path, std::string& error, std::atomic<float>* progress = nullptr);
    // Whether the picture stands on one plain color that is better taken away.
    bool flatBackground(Animation const& source);
    // Whether closed in areas of the background color are gaps, such as between legs, rather than letters of a logo.
    bool gapsInside(Animation const& source);
    // The same for pixel art: areas of a white or black background color are rather a shirt or an eye.
    bool gapsInArt(Animation const& source);
    // Finds the grid of pixel art, or only where it starts if the size is known.
    Grid findGrid(Animation const& source, Area part = {}, float size = 0);
    // What stands on its own on a plain background, such as the poses on a sprite sheet.
    std::vector<Area> findSprites(Animation const& source, Grid const& grid);
    Image shrink(Image const& image, int longest);
    Result convert(Animation const& source, Options const& options, std::atomic<float>* progress = nullptr);
    // Draws the rectangles the way the game would. The outcome matches Result::pictures.
    std::vector<int> draw(Result const& result, int frame = 0);
}
