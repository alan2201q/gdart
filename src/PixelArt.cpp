#include "PixelArt.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>

// Reads pixel art back the way it was drawn: finds how large its pixels are and where they start, then takes one color for each.
namespace pix {
namespace {
    constexpr double kTurn = 6.283185307179586;

    uint8_t const* at(Image const& image, int x, int y) { return &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4]; }

    // Sum over the channels, 0 to 765. Transparent is far from everything but transparent.
    int apart(uint8_t const* a, uint8_t const* b) {
        if (a[3] < 128 || b[3] < 128) return a[3] < 128 && b[3] < 128 ? 0 : 765;
        return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
    }

    Area inside(Area part, Image const& image) {
        if (part.empty()) return {0, 0, image.width, image.height};
        int x = std::clamp(part.x, 0, image.width - 1), y = std::clamp(part.y, 0, image.height - 1);
        return {x, y, std::clamp(part.x + part.w - x, 1, image.width - x), std::clamp(part.y + part.h - y, 1, image.height - y)};
    }

    // A few frames say enough about all of them.
    std::vector<Image const*> some(Animation const& source) {
        std::vector<Image const*> out;
        size_t const all = source.frames.size(), count = std::min<size_t>(all, 6);
        for (size_t n = 0; n < count; n++) out.push_back(&source.frames[n * all / count]);
        return out;
    }

    // How much the colors change at each place along one side. Small changes are noise, and past a point an edge is an edge.
    struct Edges {
        std::vector<std::pair<int, double>> places;
        double all = 0;

        Edges(std::vector<Image const*> const& images, Area area, bool across) {
            int const length = across ? area.w : area.h, other = across ? area.h : area.w;
            for (int n = 1; n < length; n++) {
                double sum = 0;
                for (auto image : images) {
                    for (int m = 0; m < other; m++) {
                        int x = area.x + (across ? n : m), y = area.y + (across ? m : n);
                        sum += std::clamp(apart(at(*image, x, y), across ? at(*image, x - 1, y) : at(*image, x, y - 1)) - 36, 0, 150);
                    }
                }
                if (sum > 0) places.push_back({(across ? area.x : area.y) + n, sum}), all += sum;
            }
        }

        // 1 if all edges are a multiple of `size` apart, about 0 if they are anywhere. `start` is where the lines are then.
        double match(double size, double* start = nullptr) const {
            if (all <= 0) return 0;
            double c = 0, s = 0;
            for (auto [place, sum] : places) {
                double angle = kTurn * place / size;
                c += std::cos(angle) * sum, s += std::sin(angle) * sum;
            }
            if (start) *start = std::atan2(s, c) / kTurn * size;
            return std::sqrt(c * c + s * s) / all;
        }
    };

    // The cells of the grid whose middle is in the area.
    struct Cells {
        int x = 0, y = 0, w = 0, h = 0;
        Cells(Grid const& grid, Area area) {
            auto range = [&](float start, int from, int length, int& first, int& count) {
                first = static_cast<int>(std::ceil((from - start) / grid.size - .5f - .02f));
                count = std::max(1, static_cast<int>(std::ceil((from + length - start) / grid.size - .5f - .02f)) - first);
            };
            range(grid.x, area.x, area.w, x, w), range(grid.y, area.y, area.h, y, h);
        }
    };

    // The color of one cell: the median of its inner part, where neighbors do not blur in. `off` gets how unlike the inside is.
    std::array<uint8_t, 4> cellColor(Image const& image, Grid const& grid, int cx, int cy, double* off = nullptr) {
        auto range = [&](float start, int cell, int most) {
            float a = start + (cell + .25f) * grid.size, b = start + (cell + .75f) * grid.size;
            int first = std::clamp(static_cast<int>(std::ceil(a - .5f)), 0, most - 1), last = std::clamp(static_cast<int>(std::floor(b - .5f)), 0, most - 1);
            if (last < first) first = last = std::clamp(static_cast<int>(start + (cell + .5f) * grid.size), 0, most - 1);
            // A few places are enough for huge pixels.
            return std::array<int, 3>{first, last, std::max(1, (last - first) / 8)};
        };
        auto across = range(grid.x, cx, image.width), down = range(grid.y, cy, image.height);
        std::array<std::vector<uint8_t>, 4> all;
        for (int y = down[0]; y <= down[1]; y += down[2]) {
            for (int x = across[0]; x <= across[1]; x += across[2]) {
                auto p = at(image, x, y);
                all[3].push_back(p[3]);
                for (int c = 0; c < 3 && p[3] >= 128; c++) all[c].push_back(p[c]);
            }
        }
        std::array<uint8_t, 4> out{};
        for (int c = 0; c < 4; c++) {
            if (all[c].empty()) continue;
            std::nth_element(all[c].begin(), all[c].begin() + all[c].size() / 2, all[c].end());
            out[c] = all[c][all[c].size() / 2];
        }
        if (off) {
            double sum = 0, count = 0;
            for (int y = down[0]; y <= down[1]; y += down[2]) {
                for (int x = across[0]; x <= across[1]; x += across[2], count++) sum += apart(at(image, x, y), out.data());
            }
            *off = sum / count;
        }
        return out;
    }

    // Whether the cells really are one color each, but for one in `strict`.
    bool plainCells(std::vector<Image const*> const& images, Grid const& grid, Area area, int strict) {
        Cells cells(grid, area);
        int bad = 0, busy = 0;
        for (auto image : images) {
            std::array<uint8_t, 4> before{};
            for (int y = 0; y < cells.h; y++) {
                for (int x = 0; x < cells.w; x++) {
                    double off = 0;
                    auto color = cellColor(*image, grid, cells.x + x, cells.y + y, &off);
                    // Large empty areas prove nothing.
                    if ((x && apart(color.data(), before.data()) > 36) || off > 30) busy++, bad += off > 30;
                    before = color;
                }
            }
        }
        return bad * strict <= busy;
    }

    // White or black: more likely an eye or a shirt than a hole when it is inside.
    bool plainShade(std::array<uint8_t, 4> const& c) {
        int const light = c[0] + c[1] + c[2];
        return light > 700 || light < 60;
    }

    // The color most of the border has, or false.
    bool backgroundOf(std::vector<Image const*> const& images, std::array<uint8_t, 4>& color) {
        std::map<std::array<uint8_t, 4>, int> bins;
        std::vector<uint8_t const*> border;
        for (auto image : images) {
            for (int x = 0; x < image->width; x++) border.push_back(at(*image, x, 0)), border.push_back(at(*image, x, image->height - 1));
            for (int y = 0; y < image->height; y++) border.push_back(at(*image, 0, y)), border.push_back(at(*image, image->width - 1, y));
        }
        for (auto p : border) bins[p[3] < 128 ? std::array<uint8_t, 4>{} : std::array<uint8_t, 4>{p[0], p[1], p[2], 255}]++;
        color = std::max_element(bins.begin(), bins.end(), [](auto const& a, auto const& b) { return a.second < b.second; })->first;
        auto same = std::count_if(border.begin(), border.end(), [&](uint8_t const* p) { return apart(p, color.data()) < 36; });
        return same * 10 >= static_cast<ptrdiff_t>(border.size()) * 7;
    }
}

Grid findGrid(Animation const& source, Area part, float size) {
    if (source.frames.empty() || source.frames[0].empty()) return {};
    auto images = some(source);
    for (auto image : images) {
        if (image->width != images[0]->width || image->height != images[0]->height) return {};
    }
    auto area = inside(part, *images[0]);
    Edges across(images, area, true), down(images, area, false);
    auto place = [&](double wanted) {
        double x = 0, y = 0;
        across.match(wanted, &x), down.match(wanted, &y);
        return Grid{static_cast<float>(wanted), static_cast<float>(x), static_cast<float>(y)};
    };
    if (size > 0) return place(size);

    int const longest = std::max(area.w, area.h);
    auto score = [&](double wanted) { return std::min(across.match(wanted), down.match(wanted)); };
    double const largest = std::min(128., longest / 5.), least = 1.9;
    if (across.places.size() > 2 && down.places.size() > 2 && largest > least) {
        // Even steps of 1 / size, small enough that lines never drift far over the whole length.
        struct Try {
            double size, score;
        };
        std::vector<Try> tries;
        double const step = 1. / (6. * longest);
        for (double f = 1 / largest; f <= 1 / least; f += step) tries.push_back({1 / f, score(1 / f)});
        // A half or a third of the true size matches nearly as well, so the largest good one is right.
        std::vector<Try> peaks;
        for (size_t n = 0; n < tries.size(); n++) {
            if (tries[n].score < .75 || (n && tries[n - 1].score > tries[n].score) || (n + 1 < tries.size() && tries[n + 1].score > tries[n].score)) continue;
            auto best = tries[n];
            for (double width = step / 2; width > step / 200; width /= 2) {
                for (double f : {1 / best.size - width, 1 / best.size + width}) {
                    if (double s = score(1 / f); s > best.score) best = {1 / f, s};
                }
            }
            // Nearly always a whole number.
            if (double whole = std::round(best.size); std::abs(whole - best.size) * longest / best.size < 1 && score(whole) > best.score - .02) best = {whole, score(whole)};
            peaks.push_back(best);
        }
        double top = 0;
        for (auto const& p : peaks) top = std::max(top, p.score);
        for (auto const& p : peaks) {
            // Flat drawings with straight edges nearly fit some odd size, so those have to fit better. At such a size
            // every edge is rounded to a pixel of the file, which costs a little by itself.
            bool const whole = p.size == std::round(p.size);
            double const rounded = std::sin(kTurn / 2 / p.size) / (kTurn / 2 / p.size);
            if (p.score < top * .93 || (!whole && p.score < .9 * rounded)) continue;
            auto grid = place(p.size);
            if (plainCells(images, grid, area, whole ? 12 : 40)) return grid;
        }
    }
    // Sprites straight out of a game are small and have few colors.
    if (std::max(images[0]->width, images[0]->height) > 160) return {};
    std::map<uint32_t, int> colors;
    for (auto image : images) {
        for (int y = 0; y < image->height; y++) {
            for (int x = 0; x < image->width; x++) {
                auto p = at(*image, x, y);
                if (p[3] >= 128) colors[p[0] | p[1] << 8 | p[2] << 16]++;
                else if (p[3] > 8) return {};  // soft edges
                if (colors.size() > 48) return {};
            }
        }
    }
    return {1, 0, 0};
}

bool gapsInArt(Animation const& source) {
    std::array<uint8_t, 4> back{};
    return !source.frames.empty() && !source.frames[0].empty() && backgroundOf(some(source), back) && back[3] && !plainShade(back);
}

std::vector<Area> findSprites(Animation const& source, Grid const& grid) {
    std::vector<Area> out;
    if (source.frames.empty() || source.frames[0].empty()) return out;
    auto images = some(source);
    std::array<uint8_t, 4> back{};
    if (!backgroundOf(images, back)) return out;
    int const width = images[0]->width, height = images[0]->height;
    Area const all{0, 0, width, height};
    Grid field = grid.size > 0 ? grid : Grid{std::max(1.f, std::max(width, height) / 300.f), 0, 0};
    Cells cells(field, all);
    std::vector<char> filled(static_cast<size_t>(cells.w) * cells.h);
    for (auto image : images) {
        for (int y = 0; y < cells.h; y++) {
            for (int x = 0; x < cells.w; x++) {
                if (apart(cellColor(*image, field, cells.x + x, cells.y + y).data(), back.data()) > 24) filled[static_cast<size_t>(y) * cells.w + x] = 1;
            }
        }
    }
    // One empty pixel in between still belongs together, such as a spark next to a character.
    constexpr int kReach = 2;
    for (int start = 0; start < static_cast<int>(filled.size()); start++) {
        if (filled[start] != 1) continue;
        std::vector<int> open{start};
        filled[start] = 2;
        int x1 = cells.w, y1 = cells.h, x2 = 0, y2 = 0;
        for (size_t n = 0; n < open.size(); n++) {
            int x = open[n] % cells.w, y = open[n] / cells.w;
            x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
            for (int ny = std::max(0, y - kReach); ny <= std::min(cells.h - 1, y + kReach); ny++) {
                for (int nx = std::max(0, x - kReach); nx <= std::min(cells.w - 1, x + kReach); nx++) {
                    if (auto& next = filled[static_cast<size_t>(ny) * cells.w + nx]; next == 1) next = 2, open.push_back(ny * cells.w + nx);
                }
            }
        }
        if (open.size() < 6) continue;
        // With a rim of background around it, which is how the background is recognized later.
        auto line = [&](float from, int cell) { return static_cast<int>(std::lround(from + cell * field.size)); };
        int left = std::max(0, line(field.x, cells.x + x1 - 1)), top = std::max(0, line(field.y, cells.y + y1 - 1));
        out.push_back({left, top, std::min(width, line(field.x, cells.x + x2 + 2)) - left, std::min(height, line(field.y, cells.y + y2 + 2)) - top});
        if (out.size() > 1500) return {};
    }
    return out;
}

std::vector<Image> readCells(Animation const& source, Area part, Grid const& grid) {
    std::vector<Image> out;
    auto area = inside(part, source.frames[0]);
    Cells cells(grid, area);
    size_t noisy = 0, count = 0;
    std::map<uint32_t, int> amounts;
    for (auto const& image : source.frames) {
        Image native{cells.w, cells.h, std::vector<uint8_t>(static_cast<size_t>(cells.w) * cells.h * 4)};
        for (int i = 0; i < cells.w * cells.h; i++, count++) {
            double off = 0;
            auto color = cellColor(image, grid, cells.x + i % cells.w, cells.y + i / cells.w, &off);
            noisy += off > .5;
            if (color[3] < 128) continue;
            std::copy_n(color.begin(), 3, &native.rgba[i * 4ull]);
            native.rgba[i * 4ull + 3] = 255;
            amounts[color[0] | color[1] << 8 | color[2] << 16]++;
        }
        out.push_back(std::move(native));
    }
    // JPG and lossy WebP turn one color into many. Joins those again, the most common one is the closest to the truth.
    std::vector<std::pair<uint32_t, int>> sorted(amounts.begin(), amounts.end());
    std::stable_sort(sorted.begin(), sorted.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
    if (noisy * 40 < count) return out;
    auto away = [](uint32_t a, uint32_t b) {
        auto part = [](uint32_t c, int s) { return static_cast<int>(c >> s & 255); };
        return std::abs(part(a, 0) - part(b, 0)) + std::abs(part(a, 8) - part(b, 8)) + std::abs(part(a, 16) - part(b, 16));
    };
    std::vector<uint32_t> kept;
    std::map<uint32_t, uint32_t> becomes;
    // What is only there once or twice is most likely a common color next to a hard edge.
    constexpr int kJoined = 26, kRare = 60;
    for (auto [color, n] : sorted) {
        auto best = std::min_element(kept.begin(), kept.end(), [&](uint32_t a, uint32_t b) { return away(a, color) < away(b, color); });
        if (best == kept.end() || away(*best, color) > (n * 1000 < static_cast<int>(count) && amounts[*best] > n * 6 ? kRare : kJoined)) kept.push_back(color), becomes[color] = color;
        else becomes[color] = *best;
    }
    for (auto& image : out) {
        for (size_t i = 0; i < image.rgba.size(); i += 4) {
            auto p = &image.rgba[i];
            if (p[3] < 128) continue;
            uint32_t color = becomes[p[0] | p[1] << 8 | p[2] << 16];
            p[0] = static_cast<uint8_t>(color), p[1] = static_cast<uint8_t>(color >> 8), p[2] = static_cast<uint8_t>(color >> 16);
        }
    }
    return out;
}

void clearCells(std::vector<Image>& images, Animation const& source, bool clearGaps) {
    // The background of the whole file, as long as it is around this part as well. A sprite cut out closely has mostly its
    // own outline along the edge.
    std::array<uint8_t, 4> back{}, own{};
    std::vector<Image const*> all, cut;
    for (auto const& image : images) cut.push_back(&image);
    all = some(source);
    bool found = backgroundOf(all, back) && back[3];
    if (found) {
        size_t same = 0, border = 0;
        for (auto image : cut) {
            for (int y = 0; y < image->height; y++) {
                for (int x = 0; x < image->width; x++) {
                    if (x && y && x + 1 < image->width && y + 1 < image->height) continue;
                    border++, same += apart(at(*image, x, y), back.data()) < 36;
                }
            }
        }
        found = same * 8 >= border;
    }
    backgroundOf(cut, own);
    if (!found) back = own;
    if (!back[3]) return;  // transparent already
    constexpr int kSame = 13;
    int const w = images[0].width, h = images[0].height;
    size_t const smallest = plainShade(back) ? 12 : 1;
    for (auto& image : images) {
        std::vector<char> known(static_cast<size_t>(w) * h);
        for (int start = 0; start < w * h; start++) {
            if (known[start] || apart(&image.rgba[start * 4ull], back.data()) > kSame) continue;
            std::vector<int> open{start};
            known[start] = 1;
            bool outside = false;
            for (size_t n = 0; n < open.size(); n++) {
                int x = open[n] % w, y = open[n] / w;
                auto visit = [&](int nx, int ny) {
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) return void(outside = true);
                    int i = ny * w + nx;
                    if (!known[i] && apart(&image.rgba[i * 4ull], back.data()) <= kSame) known[i] = 1, open.push_back(i);
                };
                visit(x - 1, y), visit(x + 1, y), visit(x, y - 1), visit(x, y + 1);
            }
            if (!outside && !(clearGaps && open.size() >= smallest)) continue;
            for (int i : open) image.rgba[i * 4ull + 3] = 0;
        }
    }
}
}
