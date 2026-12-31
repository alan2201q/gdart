// pixtest <image> <detail> <colors> <max objects> <remove background 0/1, 2 with gaps, 3 automatic> <out.bmp> [simplify] [auto level] [max frames]
// Converts like the mod does, checks that the objects redraw every frame exactly, and saves up to 6 frames side by side.
#include "../src/Converter.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numeric>
#include <string>
#include <thread>

// OKLab, as the converter uses it.
std::array<double, 3> lab(double red, double green, double blue) {
    auto light = [](double c) { return c /= 255, c <= .04045 ? c / 12.92 : std::pow((c + .055) / 1.055, 2.4); };
    double r = light(red), g = light(green), b = light(blue);
    double l = std::cbrt(.4122214708 * r + .5363325363 * g + .0514459929 * b), m = std::cbrt(.2119034982 * r + .6806995451 * g + .1073969566 * b), s = std::cbrt(.0883024619 * r + .2817188376 * g + .6299787005 * b);
    return {.2104542553 * l + .793617785 * m - .0040720468 * s, 1.9779984951 * l - 2.428592205 * m + .4505937099 * s, .0259040371 * l + .7827717662 * m - .808675766 * s};
}

// How true the colors are over the whole length: the usual difference, whether all of it got darker or paler,
// and how much of the original has a color that the palette has nothing close to.
void checkColors(pix::Animation const& source, pix::Result const& r) {
    double difference = 0, light = 0, vivid = 0, vividBefore = 0, lost = 0, count = 0, zone[3][4] = {};  // darks, middle, lights: difference, lighter, vivid, count
    std::vector<std::array<double, 3>> tones;
    for (auto c : r.palette) tones.push_back(lab(c.r, c.g, c.b));
    int total = std::max(1, std::accumulate(source.delays.begin(), source.delays.end(), 0)), samples = source.frames.size() > 1 ? 30 : 1;
    auto at = [](std::vector<int> const& delays, int time) {
        size_t f = 0;
        for (; f + 1 < delays.size() && time >= delays[f]; f++) time -= delays[f];
        return f;
    };
    for (int n = 0; n < samples; n++) {
        int time = static_cast<int>((n + .5) * total / samples);
        auto const& image = source.frames[at(source.delays, time)];
        auto const& picture = r.pictures[at(r.delays, time)];
        if (std::abs(static_cast<double>(image.width) / image.height - static_cast<double>(r.width) / r.height) > .05) return void(std::printf(" | colors not compared (cropped)"));
        for (int y = 0; y < image.height; y += 2) {
            for (int x = 0; x < image.width; x += 2) {
                auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                int now = picture[y * r.height / image.height * r.width + x * r.width / image.width];
                if (p[3] < 128 || now < 0) continue;
                auto want = lab(p[0], p[1], p[2]), have = tones[now];
                auto apart = [&](std::array<double, 3> const& c) { return std::hypot(c[0] - want[0], c[1] - want[1], c[2] - want[2]); };
                auto& z = zone[want[0] < .4 ? 0 : want[0] < .8 ? 1 : 2];
                z[0] += apart(have), z[1] += have[0] - want[0], z[2] += std::hypot(have[1], have[2]) - std::hypot(want[1], want[2]), z[3]++;
                double least = 9;
                for (auto const& t : tones) least = std::min(least, apart(t));
                difference += apart(have), light += have[0] - want[0], vivid += std::hypot(have[1], have[2]), vividBefore += std::hypot(want[1], want[2]), lost += least > .06, count++;
            }
        }
    }
    auto show = [&](char const* name, double const* z) {
        if (z[3] > count * .005) std::printf(", %s %.4f/%+.4f/%+.4f", name, z[0] / z[3], z[1] / z[3], z[2] / z[3]);
    };
    std::printf(" | COLORS off %.4f, lighter %+.4f, vivid %.1f%%, lost %.2f%%", difference / count, light / count, vividBefore > count * .001 ? vivid * 100 / vividBefore : 100., lost * 100 / count);
    show("darks", zone[0]), show("middle", zone[1]), show("lights", zone[2]);
}

// Every pixel of the file in every frame, against what the objects show at that moment.
void checkFrames(pix::Animation const& source, pix::Result const& r) {
    int x1 = 1 << 30, y1 = 1 << 30, x2 = 0, y2 = 0;  // empty borders are cut off
    for (auto const& image : source.frames) {
        for (int i = 0; i < image.width * image.height; i++) {
            if (image.rgba[i * 4 + 3] < 128) continue;
            int x = i % image.width, y = i / image.width;
            x1 = std::min(x1, x), y1 = std::min(y1, y), x2 = std::max(x2, x + 1), y2 = std::max(y2, y + 1);
        }
    }
    std::vector<std::array<double, 3>> tones;
    for (auto c : r.palette) tones.push_back(lab(c.r, c.g, c.b));
    double same = 0, seen = 0, count = 0, worst = 0, sum = 0;
    int time = 0, whole = 0;
    for (size_t f = 0; f < source.frames.size(); f++) {
        int now = time + source.delays[f] / 2;
        size_t n = 0;
        for (; n + 1 < r.delays.size() && now >= r.delays[n]; n++) now -= r.delays[n];
        time += source.delays[f];
        auto const& image = source.frames[f];
        double wrong = 0, all = 0, equal = 0;
        for (int y = y1; y < y2; y++) {
            for (int x = x1; x < x2; x++) {
                auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                int c = r.pictures[n][(y - y1) * r.height / (y2 - y1) * r.width + (x - x1) * r.width / (x2 - x1)];
                bool there = p[3] >= 128;
                if (!there && c < 0) continue;
                all++;
                if (there != (c >= 0)) { wrong++, sum += .5; continue; }
                auto const& have = r.palette[c];
                equal += std::max({std::abs(have.r - p[0]), std::abs(have.g - p[1]), std::abs(have.b - p[2])}) <= 4;
                auto want = lab(p[0], p[1], p[2]);
                double off = std::hypot(tones[c][0] - want[0], tones[c][1] - want[1], tones[c][2] - want[2]);
                sum += off, wrong += off > .05;
            }
        }
        same += equal, seen += wrong, count += all, worst = std::max(worst, wrong * 100 / std::max(1., all)), whole += equal == all;
    }
    std::printf("\nFRAMES %zu: right color %.2f%%, visibly wrong %.2f%% (worst frame %.2f%%), off by %.4f, perfect frames %d\n", source.frames.size(), same * 100 / count, seen * 100 / count, worst, sum / count, whole);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 7) return 2;
    std::string error;
    auto opened = std::chrono::steady_clock::now();
    auto source = pix::load(argv[1], error);
    auto reading = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - opened).count();
    if (!error.empty()) return std::printf("LOAD FAILED: %s\n", error.c_str()), 1;
    if (std::getenv("PIXTEST_GRID")) {
        // Average colors of 4 x 4 fields, to compare with what a browser shows at the same time.
        for (int time : {0, 1000}) {
            int f = 0, t = 0;
            while (f + 1 < static_cast<int>(source.frames.size()) && t + source.delays[f] <= time) t += source.delays[f++];
            auto const& image = source.frames[f];
            for (int n = 0; n < 16; n++) {
                double sum[3] = {}, count = 0;
                for (int y = image.height * (n / 4) / 4; y < image.height * (n / 4 + 1) / 4; y++) {
                    for (int x = image.width * (n % 4) / 4; x < image.width * (n % 4 + 1) / 4; x++, count++) {
                        for (int c = 0; c < 3; c++) sum[c] += image.rgba[(static_cast<size_t>(y) * image.width + x) * 4 + c];
                    }
                }
                std::printf("%.1f %.1f %.1f ", sum[0] / count, sum[1] / count, sum[2] / count);
            }
        }
        return 0;
    }
    pix::Options options;
    options.detail = _wtoi(argv[2]), options.colors = _wtoi(argv[3]), options.maxObjects = _wtoi(argv[4]), options.removeBackground = _wtoi(argv[5]) != 0, options.clearGaps = _wtoi(argv[5]) == 2;
    if (_wtoi(argv[5]) == 3) options.removeBackground = pix::flatBackground(source), options.clearGaps = pix::gapsInside(source);  // like the mod
    options.simplify = argc > 7 ? _wtoi(argv[7]) : 0, options.autoLevel = argc > 8 ? static_cast<float>(_wtof(argv[8])) : 0;
    if (options.autoLevel == 0) options.autoLevel = pix::kManual;
    if (std::getenv("PIXTEST_STRAIGHT")) options.slopes = false;
    // PIXTEST_ART: pixel art. auto, or the size of its pixels. PIXTEST_PART: x,y,w,h, or n for the nth sprite.
    if (char const* art = std::getenv("PIXTEST_ART")) {
        auto t = std::chrono::steady_clock::now();
        auto grid = pix::findGrid(source);
        auto sprites = pix::findSprites(source, grid);
        std::printf("grid %.3f at %.2f, %.2f, %zu sprites, %lld ms | ", grid.size, grid.x, grid.y, sprites.size(), static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count()));
        if (!std::strcmp(art, "find")) return std::printf("\n"), 0;
        if (_wtoi(argv[5]) == 3) options.clearGaps = pix::gapsInArt(source);
        if (char const* quality = std::getenv("PIXTEST_QUALITY")) options.quality = static_cast<float>(std::atof(quality));
        options.pixelArt = true, options.pixelSize = static_cast<float>(std::atof(art));
        if (char const* part = std::getenv("PIXTEST_PART")) {
            auto& p = options.part;
            if (std::sscanf(part, "%d,%d,%d,%d", &p.x, &p.y, &p.w, &p.h) != 4) p = sprites.at(std::atoi(part));
        }
    }
    if (char const* save = std::getenv("PIXTEST_RAW")) {
        std::ofstream(save, std::ios::binary).write(reinterpret_cast<char const*>(source.frames[0].rgba.data()), static_cast<std::streamsize>(source.frames[0].rgba.size()));
        return std::printf("%dx%d\n", source.frames[0].width, source.frames[0].height), 0;
    }
    std::printf("read in %lld ms | ", static_cast<long long>(reading));
    if (argc > 9) options.maxFrames = _wtoi(argv[9]);
    auto start = std::chrono::steady_clock::now();
    // With PIXTEST_STOP set, the work is stopped again and again at different moments, as when settings change.
    if (std::getenv("PIXTEST_STOP")) {
        double worst = 0;
        for (int n = 0; n < 25; n++) {
            std::atomic<float> bar = 0;
            pix::Result stopped;
            std::thread work([&] { stopped = pix::convert(source, options, &bar); });
            while (bar < n / 25.f) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            auto asked = std::chrono::steady_clock::now();
            bar = pix::kStop;
            work.join();
            worst = std::max(worst, std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count());
        }
        return std::printf("stopped 25 times, slowest %.2f s\n", worst), 0;
    }
    // Watches the progress the way the window does: seconds at which each tenth of the bar was reached, and the longest pause.
    std::atomic<float> progress = 0;
    std::atomic<bool> done = false;
    std::string marks;
    double pause = 0;
    std::thread watch([&] {
        auto since = [&](auto from) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); };
        float last = 0;
        int tenth = 1;
        for (auto moved = std::chrono::steady_clock::now(); !done; std::this_thread::sleep_for(std::chrono::milliseconds(5))) {
            float now = progress;
            pause = std::max(pause, since(moved));
            if (now < last) marks += " BACKWARDS";
            if (now > last + .002f) last = now, moved = std::chrono::steady_clock::now();
            char text[16];
            for (; tenth <= 10 && now >= tenth * .1f - .0001f; tenth++) std::snprintf(text, sizeof(text), " %.1f", since(start)), marks += text;
        }
    });
    auto r = pix::convert(source, options, &progress);
    done = true;
    watch.join();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    if (!r.error.empty()) return std::printf("FAILED: %s\n", r.error.c_str()), 1;
    int frames = static_cast<int>(r.pictures.size()), runs = 0;  // runs: what simple importers do, one object per run of equal pixels
    bool exact = r.delays.size() == r.pictures.size();
    for (int f = 0; f < frames; f++) {
        auto const& p = r.pictures[f];
        for (int i = 0; i < static_cast<int>(p.size()); i++) runs += p[i] >= 0 && (i % r.width == 0 || p[i - 1] != p[i]);
        exact &= pix::draw(r, f) == p;
    }
    int objects = static_cast<int>(r.rects.size());
    if (std::getenv("PIXTEST_RECTS")) {
        for (auto const& x : r.rects) std::printf("RECT %02x%02x%02x %d,%d %dx%d layer %d\n", r.palette[x.color].r, r.palette[x.color].g, r.palette[x.color].b, x.x, x.y, x.w, x.h, x.layer);
        std::printf("light:");
        for (int i = 0; i < static_cast<int>(r.pixels.size()); i++) std::printf("%s%02x", i % r.width ? "" : "\n", r.pixels[i] + 1);
        std::printf("\n");
    }
    bool fits = !options.maxObjects || objects + r.triggers <= options.maxObjects;
    std::printf("%dx%d -> %dx%d | colors %d, simplify %d | runs %d, objects %d | off by %.4f | layers %d | %lld ms | redraw %s | limit %s%s", source.frames[0].width,
        source.frames[0].height, r.width, r.height, r.shades, r.simplify, runs, objects, r.difference, r.rects.back().layer + 1, static_cast<long long>(ms),
        exact ? "exact" : "WRONG", fits ? "ok" : "EXCEEDED", r.reduced ? " (detail lowered)" : "");
    std::printf(" | bar%s, longest pause %.1f s", marks.c_str(), pause);
    if (frames > 1 && std::getenv("PIXTEST_REUSE")) {
        std::vector<std::vector<int>> unique;
        std::string order;
        double changed = 0, back = 0;
        for (int f = 0; f < frames; f++) {
            auto at = std::find(unique.begin(), unique.end(), r.pictures[f]);
            order += " " + std::to_string(at - unique.begin());
            if (at == unique.end()) unique.push_back(r.pictures[f]);
            for (size_t i = 0; i < r.pixels.size(); i++) changed += r.pictures[f][i] != r.pictures[(f + 1) % frames][i];
        }
        size_t moving = 0;
        for (size_t i = 0; i < r.pixels.size(); i++) {
            bool any = false;
            for (int f = 1; f < frames; f++) any |= r.pictures[f][i] != r.pictures[0][i];
            moving += any;
        }
        std::vector<std::array<int, 5>> boxes;
        for (auto const& x : r.rects) boxes.push_back({x.x, x.y, x.w, x.h, x.color});
        std::sort(boxes.begin(), boxes.end());
        back = static_cast<double>(boxes.size() - (std::unique(boxes.begin(), boxes.end()) - boxes.begin()));
        std::printf("\nREUSE %zu different of %d frames:%s | %.1f%% of pixels change per frame, %.1f%% ever | %.0f objects are copies of another\n", unique.size(), frames, order.c_str(), changed * 100 / frames / r.pixels.size(), moving * 100. / r.pixels.size(), back);
    }
    if (frames > 1) {
        int fixed = static_cast<int>(std::count_if(r.rects.begin(), r.rects.end(), [](pix::Rect const& x) { return x.set == 0; }));
        std::printf(" | frames %zu -> %d, %d ms -> %d ms, always there %d, triggers %d, sets %zu", source.frames.size(), frames,
            std::accumulate(source.delays.begin(), source.delays.end(), 0), std::accumulate(r.delays.begin(), r.delays.end(), 0), fixed, r.triggers, r.sets.size());
    }
    // The real shapes, 8 places per pixel each way.
    int const fine = 8, fw = r.width * fine;
    std::vector<int> real(frames == 1 ? static_cast<size_t>(fw) * r.height * fine : 0, -1);
    int turned = 0, holes = 0, specks = 0;
    // Like the game, which can only draw 16384 objects of a Z layer: past that the first ones come again.
    bool const oneLayer = std::getenv("PIXTEST_ONELAYER");
    std::vector<pix::Rect> drawn;
    for (int n = 0, start = 0; n < objects; n++) {
        auto z = [&](int i) { return oneLayer ? -3 : pix::zLayerOf(i, objects); };
        if (n && z(n) != z(n - 1)) start = n;
        if (n && z(n) < z(n - 1)) std::printf(" | Z LAYERS WRONG");
        drawn.push_back(r.rects[start + (n - start) % 16384]);
    }
    for (auto const& x : drawn) {
        if (frames > 1) break;
        turned += x.turned;
        int fh = r.height * fine, left = x.x, right = x.x + x.w, top = x.y, bottom = x.y + x.h;
        if (x.turned) left = (x.x + x.y) / 2 - 2, right = (x.x + x.w + x.y + x.h) / 2 + 3, top = (x.x - x.y - x.h) / 2 - 2, bottom = (x.x + x.w - x.y) / 2 + 3;
        left = std::max(0, left * fine), right = std::min(fw, right * fine), top = std::max(0, top * fine), bottom = std::min(fh, bottom * fine);
        for (int n = 0; n < std::max(0, bottom - top) * std::max(0, right - left); n++) {
            int i = (top + n / (right - left)) * fw + left + n % (right - left);
            float const seam = .005f;  // the game gets a tiny overlap as well
            float px = (i % fw + .5f) / fine, py = (i / fw + .5f) / fine, u = px + py - 1, v = px - py;
            bool in = x.turned ? u > x.x - x.grow[0] - seam && u < x.x + x.w - 1 + x.grow[1] + seam && v > x.y - x.grow[2] - seam && v < x.y + x.h - 1 + x.grow[3] + seam : px > x.x && px < x.x + x.w && py > x.y && py < x.y + x.h;
            if (in) real[i] = x.color;
        }
    }
    for (int i = 0; i < static_cast<int>(real.size()); i++) {
        int x = i % fw / fine, y = i / fw / fine;
        auto at = [&](int ax, int ay) { return ax < 0 || ay < 0 || ax >= r.width || ay >= r.height ? -1 : r.pixels[ay * r.width + ax]; };
        int sx = x + (i % fw % fine < fine / 2 ? -1 : 1), sy = y + (i / fw % fine < fine / 2 ? -1 : 1);
        specks += real[i] != at(x, y) && (real[i] != at(sx, y) || real[i] != at(x, sy));
        bool solid = real[i] < 0;
        for (int n = 0; n < 9 && solid; n++) {
            int nx = x + n % 3 - 1, ny = y + n / 3 - 1;
            solid = nx >= 0 && ny >= 0 && nx < r.width && ny < r.height && r.pixels[ny * r.width + nx] >= 0;
        }
        holes += solid;
    }
    std::printf(" | turned %d, gaps %d, specks %.3f%%", turned, holes, real.empty() ? 0. : specks * 100. / real.size());
    checkColors(source, r);
    if (std::getenv("PIXTEST_FRAMES")) checkFrames(source, r);
    std::printf(" | background %s%s\n", options.removeBackground ? "removed" : "kept", options.clearGaps ? ", gaps too" : "");

    int shown = std::min(frames, 6), zoom = std::max(1, 512 / std::max(r.width, r.height)), one = r.width * zoom, w = one * shown, h = r.height * zoom, stride = (w * 3 + 3) / 4 * 4;
    std::vector<uint8_t> file(54 + static_cast<size_t>(stride) * h);
    auto put = [&](int at, int value) { std::memcpy(&file[at], &value, 4); };
    file[0] = 'B', file[1] = 'M', put(2, static_cast<int>(file.size())), put(10, 54), put(14, 40), put(18, w), put(22, h);
    file[26] = 1, file[28] = 24;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int p = frames == 1 ? real[y * fine / zoom * fw + x * fine / zoom] : r.pictures[x / one * frames / shown][y / zoom * r.width + x % one / zoom];
            bool dark = (x / 8 + y / 8) % 2;
            pix::Color c = p >= 0 ? r.palette[p] : dark ? pix::Color{70, 70, 120} : pix::Color{90, 90, 150};
            auto to = &file[54 + static_cast<size_t>(h - 1 - y) * stride + x * 3];
            to[0] = c.b, to[1] = c.g, to[2] = c.r;
        }
    }
    std::ofstream(argv[6], std::ios::binary).write(reinterpret_cast<char const*>(file.data()), static_cast<std::streamsize>(file.size()));
    return exact && fits ? 0 : 1;
}
