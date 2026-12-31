#include "Converter.hpp"
#include "PixelArt.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <thread>
#include <unordered_map>

namespace pix {
namespace {
    // A stretch of the progress bar that one step of the work fills. Never moves the bar back.
    struct Meter {
        std::atomic<float>* bar = nullptr;
        float from = 0, to = 1;

        void set(double share) const {
            if (!bar) return;
            float value = from + (to - from) * static_cast<float>(std::clamp(share, 0., 1.)), now = bar->load();
            while (now < value && !bar->compare_exchange_weak(now, value)) {}
        }
        bool stopped() const { return bar && bar->load() >= kStop; }
        Meter part(double a, double b) const {
            return {bar, from + (to - from) * static_cast<float>(a), from + (to - from) * static_cast<float>(b)};
        }
    };

    // Adds up what several threads get done.
    struct Tally {
        Meter meter;
        double total = 1;
        std::atomic<double> done = 0;
        void add(double amount) { meter.set((done += amount) / total); }
    };

    // Runs action(0) to action(count - 1) on half of the PC, so the game keeps the rest.
    template <class Action>
    void parallel(int count, Action&& action, Meter meter = {}) {
        std::atomic<int> next = 0;
        Tally tally{meter, static_cast<double>(count)};
        auto work = [&] {
            for (int i; (i = next++) < count;) action(i), tally.add(1);
        };
        std::vector<std::thread> threads;
        int most = static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u));
        for (int n = 1; n < std::min(count, most); n++) threads.emplace_back(work);
        work();
        for (auto& thread : threads) thread.join();
    }

    struct Lab {
        float l = 0, a = 0, b = 0;
    };

    float distance(Lab const& p, Lab const& q) {
        float l = p.l - q.l, a = p.a - q.a, b = p.b - q.b;
        return l * l + a * a + b * b;
    }

    std::array<float, 256> const& linearTable() {
        static auto const table = [] {
            std::array<float, 256> t{};
            for (int i = 0; i < 256; i++) {
                float c = i / 255.f;
                t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
            }
            return t;
        }();
        return table;
    }

    uint8_t encode(float c) {
        c = std::clamp(c, 0.f, 1.f);
        c = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
        return static_cast<uint8_t>(std::lround(c * 255.f));
    }

    // OKLab: equal distances look about equally different.
    Lab toLab(Color c) {
        auto const& t = linearTable();
        float r = t[c.r], g = t[c.g], b = t[c.b];
        float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
        float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
        float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
        return {
            0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
            1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
            0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s,
        };
    }

    Color fromLab(Lab const& c) {
        float l = c.l + 0.3963377774f * c.a + 0.2158037573f * c.b;
        float m = c.l - 0.1055613458f * c.a - 0.0638541728f * c.b;
        float s = c.l - 0.0894841775f * c.a - 1.2914855480f * c.b;
        l = l * l * l, m = m * m * m, s = s * s * s;
        return {
            encode(4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s),
            encode(-1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s),
            encode(-0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s),
        };
    }

    Hsv toHsv(Color c) {
        float r = c.r / 255.f, g = c.g / 255.f, b = c.b / 255.f;
        float high = std::max({r, g, b}), low = std::min({r, g, b}), d = high - low, h = 0;
        if (d > 0) {
            if (high == r) h = std::fmod((g - b) / d, 6.f);
            else if (high == g) h = (b - r) / d + 2;
            else h = (r - g) / d + 4;
        }
        int hue = static_cast<int>(std::lround(h * 60));
        if (hue > 180) hue -= 360;  // the game's range is -180 to 180
        if (hue < -180) hue += 360;
        return {hue, static_cast<int>(std::lround(high > 0 ? d / high * 100 : 0)), static_cast<int>(std::lround(high * 100))};
    }

    Color fromHsv(Hsv c) {
        float h = static_cast<float>((c.h + 360) % 360) / 60, s = c.s / 100.f, v = c.v / 100.f;
        int i = static_cast<int>(h) % 6;
        float f = h - std::floor(h), p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
        float rgb[6][3] = {{v, t, p}, {q, v, p}, {p, v, t}, {p, q, v}, {t, p, v}, {v, p, q}};
        auto byte = [](float x) { return static_cast<uint8_t>(std::lround(x * 255)); };
        return {byte(rgb[i][0]), byte(rgb[i][1]), byte(rgb[i][2])};
    }

    uint32_t pixelAt(Image const& image, int x, int y) {
        auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
        if (p[3] == 0) return 0;
        return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
    }

    // Pixel art that was saved enlarged: finds how many times, so it can be read back exactly.
    int pixelArtScale(Image const& image) {
        int scale = 0;
        for (int y = 0; y < image.height; y++) {
            for (int x = 1; x < image.width; x++) {
                if (pixelAt(image, x, y) != pixelAt(image, x - 1, y)) scale = std::gcd(scale, x);
            }
            if (scale == 1) return 1;
        }
        for (int x = 0; x < image.width; x++) {
            for (int y = 1; y < image.height; y++) {
                if (pixelAt(image, x, y) != pixelAt(image, x, y - 1)) scale = std::gcd(scale, y);
            }
            if (scale == 1) return 1;
        }
        scale = std::gcd(scale, std::gcd(image.width, image.height));
        return std::max(1, scale);
    }

    // Averages the area each new pixel covers, in linear light, so nothing gets dark fringes.
    Image resample(Image const& image, int width, int height) {
        if (width == image.width && height == image.height) return image;
        auto const& table = linearTable();
        struct Span {
            int first;
            std::vector<float> weights;
        };
        auto spans = [](int from, int to) {
            std::vector<Span> out(to);
            double ratio = static_cast<double>(from) / to;
            for (int i = 0; i < to; i++) {
                double a = i * ratio, b = (i + 1) * ratio;
                int first = std::min(static_cast<int>(a), from - 1), last = std::clamp(static_cast<int>(std::ceil(b)), first + 1, from);
                out[i].first = first;
                for (int n = first; n < last; n++) {
                    out[i].weights.push_back(static_cast<float>(std::max(0.0, std::min(b, n + 1.0) - std::max(a, static_cast<double>(n)))));
                }
            }
            return out;
        };
        auto across = spans(image.width, width), down = spans(image.height, height);
        std::vector<float> rows(static_cast<size_t>(width) * image.height * 4);
        for (int y = 0; y < image.height; y++) {
            for (int x = 0; x < width; x++) {
                float sum[4] = {}, total = 0;
                for (size_t n = 0; n < across[x].weights.size(); n++) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + across[x].first + n) * 4];
                    float w = across[x].weights[n], alpha = p[3] / 255.f * w;
                    for (int c = 0; c < 3; c++) sum[c] += table[p[c]] * alpha;
                    sum[3] += alpha;
                    total += w;
                }
                for (int c = 0; c < 4; c++) rows[(static_cast<size_t>(y) * width + x) * 4 + c] = total > 0 ? sum[c] / total : 0;
            }
        }
        Image out{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height * 4)};
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                float sum[4] = {}, total = 0;
                for (size_t n = 0; n < down[y].weights.size(); n++) {
                    auto p = &rows[((down[y].first + n) * width + x) * 4];
                    float w = down[y].weights[n];
                    for (int c = 0; c < 4; c++) sum[c] += p[c] * w;
                    total += w;
                }
                auto p = &out.rgba[(static_cast<size_t>(y) * width + x) * 4];
                float alpha = total > 0 ? sum[3] / total : 0;
                for (int c = 0; c < 3; c++) p[c] = sum[3] > 0 ? encode(sum[c] / sum[3]) : 0;
                p[3] = static_cast<uint8_t>(std::lround(std::clamp(alpha, 0.f, 1.f) * 255));
            }
        }
        return out;
    }

    constexpr float kBackground = 0.03f;  // how far a background color may be off at most
    constexpr float kClean = 0.009f;      // and when the background is one exact color, so a white shirt on white stays
    constexpr float kFringe = 0.09f;      // specks this close to the background are leftovers of it

    // How far a color is from the background. Next to black, OKLab makes a lot out of differences nobody can see.
    float awayFrom(Color c, Color back) {
        float r = (c.r - back.r) / 255.f, g = (c.g - back.g) / 255.f, b = (c.b - back.b) / 255.f;
        return std::min(std::sqrt(distance(toLab(c), toLab(back))), std::sqrt((r * r + g * g + b * b) / 3));
    }

    // Colors closer than `least` become the more common one of them. Shades of a color may differ more than colors do.
    void joinColors(std::vector<Image>& images, float least) {
        std::map<uint32_t, size_t> amounts;
        auto key = [](uint8_t const* p) { return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16); };
        for (auto const& image : images) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                if (image.rgba[i + 3] >= 128) amounts[key(&image.rgba[i])]++;
            }
        }
        struct Tone {
            uint32_t color;
            size_t count;
            Lab lab;
        };
        auto distance = [](Lab p, Lab q) {
            p.a *= 2.2f, p.b *= 2.2f, q.a *= 2.2f, q.b *= 2.2f;
            return pix::distance(p, q);
        };
        std::vector<Tone> tones, kept;
        for (auto [c, n] : amounts) tones.push_back({c, n, toLab({static_cast<uint8_t>(c), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c >> 16)})});
        std::stable_sort(tones.begin(), tones.end(), [](Tone const& a, Tone const& b) { return a.count > b.count; });
        std::map<uint32_t, uint32_t> becomes;
        for (auto const& t : tones) {
            auto best = std::min_element(kept.begin(), kept.end(), [&](Tone const& a, Tone const& b) { return distance(a.lab, t.lab) < distance(b.lab, t.lab); });
            bool const own = best == kept.end() || distance(best->lab, t.lab) > least * least;
            becomes[t.color] = own ? t.color : best->color;
            if (own) kept.push_back(t);
        }
        for (auto& image : images) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                auto p = &image.rgba[i];
                if (p[3] < 128) continue;
                uint32_t c = becomes[key(p)];
                p[0] = static_cast<uint8_t>(c), p[1] = static_cast<uint8_t>(c >> 8), p[2] = static_cast<uint8_t>(c >> 16);
            }
        }
    }

    // Cuts off flat frames around the picture, such as a thin line along the edge, that would be taken for the background.
    // Only thin ones or ones that hardly differ from what is inside: a square logo on white has to stay.
    void cutFrames(std::vector<Image>& images) {
        int left = 0, top = 0, right = images[0].width, bottom = images[0].height;  // what is left, without the last ones
        int const longest = std::max(right, bottom);
        constexpr float kSame = .012f;
        // The color that nearly all of the edge of a part has in all frames.
        auto edge = [&](int x1, int y1, int x2, int y2, Lab& color) {
            std::vector<Lab> all;
            for (auto const& image : images) {
                auto add = [&](int x, int y) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                    all.push_back(p[3] < 128 ? Lab{9, 9, 9} : toLab({p[0], p[1], p[2]}));
                };
                for (int x = x1; x < x2; x++) add(x, y1), add(x, y2 - 1);
                for (int y = y1; y < y2; y++) add(x1, y), add(x2 - 1, y);
            }
            for (size_t n = 0; n < 8; n++) {
                color = all[n * all.size() / 8];
                size_t same = std::count_if(all.begin(), all.end(), [&](Lab const& c) { return distance(c, color) < kSame * kSame; });
                if (color.l < 2 && same * 100 >= all.size() * 97) return true;
            }
            return false;
        };
        for (int round = 0; round < 4; round++) {
            Lab outer, inner;
            if (!edge(left, top, right, bottom, outer)) break;
            auto plain = [&](int x1, int y1, int x2, int y2) {
                size_t other = 0, all = 0;
                for (auto const& image : images) {
                    for (int y = y1; y < y2; y++) {
                        for (int x = x1; x < x2; x++, all++) {
                            auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                            other += p[3] < 128 || distance(toLab({p[0], p[1], p[2]}), outer) >= kSame * kSame;
                        }
                    }
                }
                return other * 50 <= all;
            };
            int x1 = left, y1 = top, x2 = right, y2 = bottom;
            while (y2 - y1 > 8 && plain(x1, y1, x2, y1 + 1)) y1++;
            while (y2 - y1 > 8 && plain(x1, y2 - 1, x2, y2)) y2--;
            while (x2 - x1 > 8 && plain(x1, y1, x1 + 1, y2)) x1++;
            while (x2 - x1 > 8 && plain(x2 - 1, y1, x2, y2)) x2--;
            // Blur between the two belongs to neither.
            int const blur = std::max(1, longest / 200);
            if (x1 == left || y1 == top || x2 == right || y2 == bottom || x2 - x1 <= 8 + 2 * blur || y2 - y1 <= 8 + 2 * blur) break;
            int const thick = std::max({x1 - left, y1 - top, right - x2, bottom - y2});
            x1 += blur, y1 += blur, x2 -= blur, y2 -= blur;
            if (!edge(x1, y1, x2, y2, inner)) break;
            if (thick * 33 > longest && distance(outer, inner) > .08f * .08f) break;
            left = x1, top = y1, right = x2, bottom = y2;
        }
        if (!left && !top && right == images[0].width && bottom == images[0].height) return;
        for (auto& image : images) {
            Image part{right - left, bottom - top, {}};
            for (int y = top; y < bottom; y++) {
                auto row = image.rgba.begin() + (static_cast<ptrdiff_t>(y) * image.width + left) * 4;
                part.rgba.insert(part.rgba.end(), row, row + static_cast<ptrdiff_t>(part.width) * 4);
            }
            image = std::move(part);
        }
    }

    // Clears what is connected to the border and close to the most common border color of all frames.
    // `clearGaps` also clears areas of that color that are closed in. `soft` repairs the blurred edges.
    void removeBackground(std::vector<Image>& images, bool clearGaps, bool soft) {
        int w = images[0].width, h = images[0].height;
        size_t const area = static_cast<size_t>(w) * h;
        std::vector<int> border;
        for (int x = 0; x < w; x++) border.insert(border.end(), {x, (h - 1) * w + x});
        for (int y = 0; y < h; y++) border.insert(border.end(), {y * w, y * w + w - 1});
        auto colorOf = [](Image const& image, int i) { return Color{image.rgba[i * 4ull], image.rgba[i * 4ull + 1], image.rgba[i * 4ull + 2]}; };
        struct Bin {
            int count = 0;
            Color example;
        };
        std::map<int, Bin> bins;  // by coarse color
        for (auto const& image : images) {
            for (int i : border) {
                if (image.rgba[i * 4ull + 3] < 128) continue;
                auto c = colorOf(image, i);
                auto& bin = bins[(c.r >> 4) << 8 | (c.g >> 4) << 4 | c.b >> 4];
                if (!bin.count++) bin.example = c;
            }
        }
        if (bins.empty()) return;  // already transparent all around
        auto common = std::max_element(bins.begin(), bins.end(), [](auto const& a, auto const& b) { return a.second.count < b.second.count; });
        auto target = toLab(common->second.example);
        // How clean the background is decides how strict to be.
        std::vector<Color> close;
        for (auto const& image : images) {
            for (int i : border) {
                if (image.rgba[i * 4ull + 3] < 128) continue;
                if (auto c = colorOf(image, i); awayFrom(c, common->second.example) < kBackground) close.push_back(c);
            }
        }
        double sum[3] = {};
        for (auto const& c : close) sum[0] += c.r, sum[1] += c.g, sum[2] += c.b;
        auto part = [&](int n) { return static_cast<uint8_t>(std::lround(sum[n] / close.size())); };
        Color const back{part(0), part(1), part(2)};
        target = toLab(back);
        std::vector<float> off;
        for (auto const& c : close) off.push_back(awayFrom(c, back));
        std::nth_element(off.begin(), off.begin() + off.size() * 95 / 100, off.end());
        float strict = std::clamp(off[off.size() * 95 / 100] * 1.5f, kClean, kBackground);
        // On black, up to about 12 of 255 looks like black.
        bool const dark = std::max({back.r, back.g, back.b}) < 24;
        if (dark) strict = .048f;
        float const loose = std::max(strict, kBackground);


        parallel(static_cast<int>(images.size()), [&](int f) {
            auto& image = images[f];
            // A movie already uses the PC for several frames at once.
            auto rows = [&](auto&& action) {
                if (images.size() == 1) return parallel(h, action);
                for (int y = 0; y < h; y++) action(y);
            };
            std::vector<float> away(area);  // from the background color, 0 where it is transparent
            rows([&](int y) {
                for (int i = y * w; i < (y + 1) * w; i++) away[i] = image.rgba[i * 4ull + 3] < 16 ? 0 : awayFrom(colorOf(image, i), back);
            });
            std::vector<char> clear(area);
            std::vector<int> open;
            auto around = [&](int i, auto&& visit) {
                int x = i % w, y = i / w;
                if (x) visit(i - 1);
                if (x + 1 < w) visit(i + 1);
                if (y) visit(i - w);
                if (y + 1 < h) visit(i + w);
            };
            auto visit = [&](int i) {
                if (!clear[i] && away[i] <= strict) clear[i] = 1, open.push_back(i);
            };
            for (int i : border) visit(i);
            while (!open.empty()) {
                int i = open.back();
                open.pop_back();
                around(i, visit);
            }

            // Connected areas of what `belongs` accepts. `decide` gets each one and whether it touches cleared pixels.
            auto areas = [&](auto&& belongs, auto&& decide) {
                std::vector<char> known(area);
                std::vector<int> part;
                for (int start = 0; start < static_cast<int>(area); start++) {
                    if (known[start] || clear[start] || !belongs(start)) continue;
                    part.assign(1, start);
                    known[start] = 1;
                    bool touches = false;
                    for (size_t n = 0; n < part.size(); n++) {
                        around(part[n], [&](int next) {
                            if (clear[next]) touches = true;
                            else if (!known[next] && belongs(next)) known[next] = 1, part.push_back(next);
                        });
                    }
                    if (decide(part, touches)) {
                        for (int i : part) clear[i] = 1;
                    }
                }
            };
            // Gaps the background cannot be reached through. Small ones may be eyes or teeth and stay.
            float const enclosed = dark ? strict : std::min(strict, .018f);
            if (clearGaps) {
                areas([&](int i) { return away[i] <= enclosed; }, [&](std::vector<int> const& part, bool) { return part.size() >= std::max<size_t>(12, area / (images.size() > 1 ? 400 : 700)); });
            }
            // Compression leaves specks around everything. A large area, such as a shirt, is no speck.
            areas([&](int i) { return away[i] <= loose; }, [&](std::vector<int> const& part, bool touches) { return touches && part.size() < std::max<size_t>(4, area / 800); });
            // Loose crumbs that are too small to be seen as anything.
            areas([](int) { return true; }, [&](std::vector<int> const& part, bool) {
                if (part.size() < area / 6000) return true;
                int low = h, high = 0;  // tiny writing, such as a signature
                for (int i : part) low = std::min(low, i / w), high = std::max(high, i / w);
                if (part.size() < area / 1500 && high - low < std::max(w, h) / 60) return true;
                return part.size() < area / 2000 && std::all_of(part.begin(), part.end(), [&](int i) { return away[i] < kFringe; });
            });

            // Edges are a mix of the background and what is next to it. Finds that color further in and how much of it there is,
            // or a light seam would stay around everything.
            if (soft) {
                constexpr int kDeep = 3;
                auto const before = image.rgba;
                auto labAt = [&](int i) { return toLab({before[i * 4ull], before[i * 4ull + 1], before[i * 4ull + 2]}); };
                rows([&](int y) {
                    for (int x = 0; x < w; x++) {
                        int i = y * w + x, best = kDeep * kDeep + 1, toX = 0, toY = 0;
                        if (clear[i]) continue;
                        for (int dy = -kDeep; dy <= kDeep; dy++) {
                            for (int dx = -kDeep; dx <= kDeep; dx++) {
                                int nx = x + dx, ny = y + dy, d = dx * dx + dy * dy;
                                if (d < best && nx >= 0 && ny >= 0 && nx < w && ny < h && clear[ny * w + nx]) best = d, toX = dx, toY = dy;
                            }
                        }
                        if (best > kDeep * kDeep) continue;
                        // Straight away from the background, as long as the color keeps moving away from it as well.
                        float length = std::sqrt(static_cast<float>(best));
                        int inner = i;
                        for (int step = 1; step <= 4; step++) {
                            int nx = x - static_cast<int>(std::lround(toX / length * step)), ny = y - static_cast<int>(std::lround(toY / length * step));
                            if (nx < 0 || ny < 0 || nx >= w || ny >= h || clear[ny * w + nx] || away[ny * w + nx] < away[inner] + .02f) break;
                            inner = ny * w + nx;
                        }
                        if (inner == i) continue;
                        auto own = labAt(i), full = labAt(inner);
                        float l = full.l - target.l, a = full.a - target.a, b = full.b - target.b, whole = l * l + a * a + b * b;
                        float share = std::clamp(((own.l - target.l) * l + (own.a - target.a) * a + (own.b - target.b) * b) / whole, 0.f, 1.f);
                        Lab mix{target.l + l * share, target.a + a * share, target.b + b * share};
                        if (distance(mix, own) > .06f * .06f) continue;  // a color of its own, not a mix
                        for (int c = 0; c < 3; c++) image.rgba[i * 4ull + c] = before[inner * 4ull + c];
                        image.rgba[i * 4ull + 3] = static_cast<uint8_t>(std::lround(before[i * 4ull + 3] * share));
                    }
                });
            }
            for (size_t i = 0; i < area; i++) {
                if (clear[i]) image.rgba[i * 4ull + 3] = 0;
            }
        });
    }
    std::vector<Lab> makePalette(Image const& image, int count) {
        std::map<uint32_t, float> histogram;
        for (size_t i = 0; i < image.rgba.size(); i += 4) {
            if (image.rgba[i + 3] < 128) continue;
            histogram[image.rgba[i] | image.rgba[i + 1] << 8 | image.rgba[i + 2] << 16] += 1;
        }
        struct Point {
            Lab color;
            float weight = 0;
        };
        std::vector<Point> points;
        for (auto [rgb, n] : histogram) {
            points.push_back({toLab({static_cast<uint8_t>(rgb), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb >> 16)}), n});
        }
        if (points.size() > 6000) {
            // Photos: count close colors together, which is much faster and looks the same.
            std::map<std::array<int, 3>, Point> bins;
            for (auto const& p : points) {
                auto& bin = bins[{static_cast<int>(p.color.l * 64), static_cast<int>(std::floor(p.color.a * 64)), static_cast<int>(std::floor(p.color.b * 64))}];
                float all = bin.weight + p.weight, part = p.weight / all;
                bin.color.l += (p.color.l - bin.color.l) * part;
                bin.color.a += (p.color.a - bin.color.a) * part;
                bin.color.b += (p.color.b - bin.color.b) * part;
                bin.weight = all;
            }
            points.clear();
            for (auto const& [key, p] : bins) points.push_back(p);
        }
        std::vector<Lab> palette;
        if (points.empty()) return palette;
        if (static_cast<int>(points.size()) <= count) {
            for (auto const& p : points) palette.push_back(p.color);
            return palette;
        }
        // Start at the most common color, then keep adding the worst represented one. No randomness: same image, same result.
        palette.push_back(std::max_element(points.begin(), points.end(), [](auto const& a, auto const& b) { return a.weight < b.weight; })->color);
        std::vector<float> away(points.size(), std::numeric_limits<float>::max());
        while (static_cast<int>(palette.size()) < count) {
            size_t worst = 0;
            float most = -1;
            for (size_t i = 0; i < points.size(); i++) {
                away[i] = std::min(away[i], distance(points[i].color, palette.back()));
                float score = away[i] * std::sqrt(points[i].weight);
                if (score > most) most = score, worst = i;
            }
            if (most <= 0) break;
            palette.push_back(points[worst].color);
        }
        for (int round = 0; round < 16; round++) {
            struct Sum {
                double l = 0, a = 0, b = 0, weight = 0;
            };
            std::vector<Sum> sums(palette.size());
            for (auto const& p : points) {
                size_t best = 0;
                float least = std::numeric_limits<float>::max();
                for (size_t n = 0; n < palette.size(); n++) {
                    if (float d = distance(p.color, palette[n]); d < least) least = d, best = n;
                }
                auto& s = sums[best];
                s.l += p.color.l * p.weight, s.a += p.color.a * p.weight, s.b += p.color.b * p.weight, s.weight += p.weight;
            }
            float moved = 0;
            for (size_t n = 0; n < palette.size(); n++) {
                if (sums[n].weight <= 0) continue;
                Lab next{static_cast<float>(sums[n].l / sums[n].weight), static_cast<float>(sums[n].a / sums[n].weight), static_cast<float>(sums[n].b / sums[n].weight)};
                moved += distance(next, palette[n]);
                palette[n] = next;
            }
            if (moved < 1e-7f) break;
        }
        // The average of a group is muddied by blurred edges: black outlines turn gray and white turns dull.
        // Where most of a group is close to one color, that color is the true one.
        std::vector<std::vector<Point const*>> groups(palette.size());
        for (auto const& p : points) {
            size_t best = 0;
            for (size_t n = 1; n < palette.size(); n++) {
                if (distance(p.color, palette[n]) < distance(p.color, palette[best])) best = n;
            }
            groups[best].push_back(&p);
        }
        for (size_t n = 0; n < palette.size(); n++) {
            auto& group = groups[n];
            std::sort(group.begin(), group.end(), [](Point const* a, Point const* b) { return a->weight > b->weight; });
            constexpr float kClose = .035f * .035f;
            float whole = 0, most = 0;
            Lab center;
            for (auto p : group) whole += p->weight;
            for (size_t c = 0; c < std::min<size_t>(group.size(), 24); c++) {
                float weight = 0;
                Lab sum;
                for (auto p : group) {
                    if (distance(p->color, group[c]->color) > kClose) continue;
                    weight += p->weight;
                    sum.l += p->color.l * p->weight, sum.a += p->color.a * p->weight, sum.b += p->color.b * p->weight;
                }
                if (weight > most) most = weight, center = {sum.l / weight, sum.a / weight, sum.b / weight};
            }
            if (most > whole * .4f) palette[n] = center;
        }
        return palette;
    }

    // Some pixels of frames from all over the movie, for its palette.
    Image sampled(std::vector<Image> const& images, int step) {
        int const samples = std::min(static_cast<int>(images.size()), 32);
        Image out{0, 1, {}};
        for (int n = 0; n < samples; n++) {
            auto const& image = images[n * images.size() / samples];
            for (int y = n % step; y < image.height; y += step) {
                for (int x = n / step % step; x < image.width; x += step) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                    out.rgba.insert(out.rgba.end(), p, p + 4);
                }
            }
        }
        out.width = static_cast<int>(out.rgba.size() / 4);
        return out;
    }

    // One pixel of every color there is, nothing if there are more than `most`.
    Image everyColor(std::vector<Image> const& images, int most) {
        std::set<uint32_t> known;
        Image out{0, 1, {}};
        for (auto const& image : images) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                auto p = &image.rgba[i];
                if (p[3] < 128 || !known.insert(p[0] | p[1] << 8 | p[2] << 16).second) continue;
                if (static_cast<int>(known.size()) > most) return {};
                out.rgba.insert(out.rgba.end(), p, p + 4);
            }
        }
        out.width = static_cast<int>(known.size());
        return out;
    }

    // One frame says little about the colors of a whole movie. Takes more until nearly all of it has one that is close.
    // `close` is how far a color may be off.
    int colorsNeeded(std::vector<Image> const& images, int least, int most, float close) {
        auto some = sampled(images, 4);
        for (int count = least; count < most; count += count < 32 ? 4 : 8) {
            auto palette = makePalette(some, count);
            size_t lost = 0, all = 0;
            for (size_t i = 0; i < some.rgba.size(); i += 4) {
                if (some.rgba[i + 3] < 128) continue;
                auto color = toLab({some.rgba[i], some.rgba[i + 1], some.rgba[i + 2]});
                all++;
                lost += std::none_of(palette.begin(), palette.end(), [&](Lab const& c) { return distance(c, color) < close * close; });
            }
            if (lost * 50 <= all) return count;
        }
        return std::max(least, most);
    }

    int nearest(std::vector<Lab> const& palette, Lab const& color) {
        int best = 0;
        for (size_t n = 1; n < palette.size(); n++) {
            if (distance(palette[n], color) < distance(palette[best], color)) best = static_cast<int>(n);
        }
        return best;
    }

    std::vector<int> assign(Image const& image, std::vector<Lab> const& palette) {
        std::vector<int> out(static_cast<size_t>(image.width) * image.height, -1);
        std::unordered_map<uint32_t, int> known;
        for (size_t i = 0; i < out.size(); i++) {
            auto p = &image.rgba[i * 4];
            if (p[3] < 128) continue;
            uint32_t rgb = p[0] | p[1] << 8 | p[2] << 16;
            auto [it, fresh] = known.try_emplace(rgb, 0);
            if (fresh) it->second = nearest(palette, toLab({p[0], p[1], p[2]}));
            out[i] = it->second;
        }
        return out;
    }

    struct Box {
        int x, y, w, h;
        bool turned = false;
    };

    // Covers every pixel whose level is `own` with few rectangles. They may also run under higher levels.
    std::vector<Box> coverOnce(std::vector<int> const& level, int width, int height, int own, int strategy) {
        int x1 = width, y1 = height, x2 = -1, y2 = -1;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                if (level[y * width + x] != own) continue;
                x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
            }
        }
        std::vector<Box> boxes;
        if (x2 < 0) return boxes;
        // Nothing outside these bounds can help.
        int w = x2 - x1 + 1, h = y2 - y1 + 1;
        std::vector<char> usable(static_cast<size_t>(w) * h), open(usable.size());
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int l = level[(y + y1) * width + x + x1];
                usable[y * w + x] = l >= own;
                open[y * w + x] = l == own;
            }
        }
        std::vector<int> left(usable.size()), right(usable.size());  // how far a row can be used from here
        for (int y = 0; y < h; y++) {
            for (int x = 0, start = 0; x < w; x++) {
                if (!usable[y * w + x]) start = x + 1;
                left[y * w + x] = start;
            }
            for (int x = w - 1, end = w - 1; x >= 0; x--) {
                if (!usable[y * w + x]) end = x - 1;
                right[y * w + x] = end;
            }
        }
        std::vector<int> seeds;
        for (int i = 0; i < w * h; i++) {
            if (open[i]) seeds.push_back(i);
        }
        if (strategy <= 1) {
            // Pixels with the least room around them have the fewest options, so they choose first.
            std::vector<int> room(usable.size());
            for (int x = 0; x < w; x++) {
                for (int y = 0; y < h;) {
                    int end = y;
                    while (end < h && usable[end * w + x]) end++;
                    for (int n = y; n < end; n++) room[n * w + x] = strategy ? std::min(end - y, right[n * w + x] - left[n * w + x] + 1) : (end - y) * (right[n * w + x] - left[n * w + x] + 1);
                    y = std::max(end, y + 1);
                }
            }
            std::stable_sort(seeds.begin(), seeds.end(), [&](int a, int b) { return room[a] < room[b]; });
        }
        else if (strategy == 2) std::reverse(seeds.begin(), seeds.end());
        else if (strategy == 3) std::stable_sort(seeds.begin(), seeds.end(), [&](int a, int b) { return a % w < b % w; });

        auto const wanted = open;
        std::vector<int> prefix(static_cast<size_t>(w + 1) * h);  // open pixels left of x, per row
        auto recount = [&](int y) {
            int* row = &prefix[static_cast<size_t>(y) * (w + 1)];
            for (int x = 0; x < w; x++) row[x + 1] = row[x] + open[y * w + x];
        };
        for (int y = 0; y < h; y++) recount(y);
        for (int seed : seeds) {
            if (!open[seed]) continue;
            // Try every largest rectangle around this pixel and take the one that covers the most open pixels.
            int x = seed % w, y = seed / w, most = 0, topLeft = 0, topRight = w - 1;
            Box best{x, y, 1, 1};
            for (int top = y; top >= 0 && usable[top * w + x]; top--) {
                topLeft = std::max(topLeft, left[top * w + x]);
                topRight = std::min(topRight, right[top * w + x]);
                if (top > 0 && usable[(top - 1) * w + x] && left[(top - 1) * w + x] <= topLeft && right[(top - 1) * w + x] >= topRight) continue;
                int l = topLeft, r = topRight, bottom = y, gain = 0, counted = top - 1;
                while (true) {
                    while (bottom + 1 < h && usable[(bottom + 1) * w + x] && left[(bottom + 1) * w + x] <= l && right[(bottom + 1) * w + x] >= r) bottom++;
                    for (int row = counted + 1; row <= bottom; row++) gain += prefix[static_cast<size_t>(row) * (w + 1) + r + 1] - prefix[static_cast<size_t>(row) * (w + 1) + l];
                    counted = bottom;
                    if (gain > most) most = gain, best = {l, top, r - l + 1, bottom - top + 1};
                    if (bottom + 1 >= h || !usable[(bottom + 1) * w + x]) break;
                    bottom++;
                    l = std::max(l, left[bottom * w + x]);
                    r = std::min(r, right[bottom * w + x]);
                    gain = 0, counted = top - 1;  // narrower now, so count again
                }
            }
            for (int row = best.y; row < best.y + best.h; row++) {
                std::fill_n(open.begin() + row * w + best.x, best.w, char(0));
                recount(row);
            }
            boxes.push_back(best);
        }

        // Later rectangles can make earlier ones unnecessary.
        std::vector<int> times(usable.size());
        auto each = [&](Box const& b, auto&& action) {
            for (int y = b.y; y < b.y + b.h; y++) {
                for (int x = b.x; x < b.x + b.w; x++) {
                    if (wanted[y * w + x]) action(times[y * w + x]);
                }
            }
        };
        for (auto const& b : boxes) each(b, [](int& n) { n++; });
        std::stable_sort(boxes.begin(), boxes.end(), [](Box const& a, Box const& b) { return a.w * a.h < b.w * b.h; });
        std::erase_if(boxes, [&](Box const& b) {
            bool needed = false;
            each(b, [&](int& n) { needed |= n < 2; });
            if (!needed) each(b, [](int& n) { n--; });
            return !needed;
        });
        for (auto& b : boxes) b.x += x1, b.y += y1;
        return boxes;
    }

    std::vector<Box> cover(std::vector<int> const& level, int w, int h, int own, bool thorough) {
        auto best = coverOnce(level, w, h, own, 0);
        for (int strategy = 1; thorough && strategy < 5; strategy++) {
            if (auto next = coverOnce(level, w, h, own, strategy); next.size() < best.size()) best = std::move(next);
        }
        return best;
    }

    // Like cover(), but also with squares that are turned by 45 degrees. On slopes, one of them replaces a whole staircase.
    std::vector<Box> coverSlopes(std::vector<int> const& level, int width, int height, int own, bool thorough) {
        auto best = cover(level, width, height, own, thorough);
        if (best.size() < 3) return best;
        // Noise has no slopes, and looking for them would take long.
        if (best.size() > 150 && std::count(level.begin(), level.end(), own) < static_cast<int>(best.size()) * 3) return best;
        int x1 = width, y1 = height, x2 = -1, y2 = -1;
        for (int i = 0; i < width * height; i++) {
            if (level[i] == own) x1 = std::min(x1, i % width), x2 = std::max(x2, i % width), y1 = std::min(y1, i / width), y2 = std::max(y2, i / width);
        }
        int w = x2 - x1 + 1, h = y2 - y1 + 1, side = w + h - 1;
        // Turned picture: columns are x + y, rows are x - y. Every second place lies between pixels and may be covered freely.
        auto findTurned = [&](std::vector<int> const& now, int strategy) {
            std::vector<int> turned(static_cast<size_t>(side) * side, own - 1);
            for (int v = 0; v < side; v++) {
                for (int u = (v + h) % 2; u < side; u += 2) turned[v * side + u] = own + 1;
            }
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) turned[(x - y + h - 1) * side + x + y] = now[(y + y1) * width + x + x1];
            }
            auto boxes = coverOnce(turned, side, side, own, strategy);
            for (auto& b : boxes) {
                b.turned = true, b.y -= h - 1;
                // A single row can begin or end between pixels.
                if (b.h == 1 && (b.x + b.y) & 1) b.x++, b.w--;
                if (b.h == 1 && !(b.w & 1)) b.w--;
                if (b.w == 1 && (b.x + b.y) & 1) b.y++, b.h--;
                if (b.w == 1 && !(b.h & 1)) b.h--;
                b.x += x1 + y1, b.y += x1 - y1;
            }
            return boxes;
        };
        // Takes the boxes that bring at least `least` pixels, the best ones first, and marks what they cover as done.
        auto take = [&](std::vector<int>& now, std::vector<Box> const& boxes, int least, std::vector<Box>& out) {
            auto gainOf = [&](Box const& b) {
                int gain = 0;
                eachPixel(b, [&](int x, int y) { gain += now[y * width + x] == own; });
                return gain;
            };
            std::priority_queue<std::pair<int, int>> queue;
            for (int n = 0; n < static_cast<int>(boxes.size()); n++) queue.push({gainOf(boxes[n]), -n});
            while (!queue.empty() && queue.top().first >= least) {
                auto [before, minus] = queue.top();
                queue.pop();
                auto const& b = boxes[-minus];
                int gain = gainOf(b);
                if (gain < before) {
                    if (gain >= least) queue.push({gain, minus});
                    continue;
                }
                eachPixel(b, [&](int x, int y) {
                    if (now[y * width + x] == own) now[y * width + x] = own + 1;
                });
                out.push_back(b);
            }
        };
        std::vector<int> times(level.size());
        auto prune = [&](std::vector<Box>& boxes) {
            std::fill(times.begin(), times.end(), 0);
            for (auto const& b : boxes) eachPixel(b, [&](int x, int y) { times[y * width + x]++; });
            std::stable_sort(boxes.begin(), boxes.end(), [](Box const& a, Box const& b) { return a.w * a.h * (a.turned ? 1 : 2) < b.w * b.h * (b.turned ? 1 : 2); });
            std::erase_if(boxes, [&](Box const& b) {
                bool needed = false;
                eachPixel(b, [&](int x, int y) { needed |= level[y * width + x] == own && times[y * width + x] < 2; });
                if (!needed) eachPixel(b, [&](int x, int y) { times[y * width + x]--; });
                return !needed;
            });
        };
        auto const straight = best;
        std::vector<int> const limits = thorough ? std::vector<int>{7, 14, 28, 60} : std::vector<int>{12};  // smaller ones would only be ragged corners
        for (int strategy = 0; strategy < (thorough ? 2 : 1); strategy++) {
            auto const turned = findTurned(level, strategy);
            for (int limit : limits) {
                // Slopes first, then straight ones for the rest. And the other way around.
                std::vector<Box> some;
                auto now = level;
                take(now, turned, limit, some);
                if (!some.empty()) {
                    for (auto const& b : cover(now, width, height, own, false)) some.push_back(b);
                    prune(some);
                    if (some.size() < best.size()) best = some;
                }
                if (!thorough || limit == 14 || limit == 28) continue;
                some.clear(), now = level;
                take(now, straight, limit * 4, some);
                auto rest = findTurned(now, strategy);
                take(now, rest, 7, some);
                for (auto const& b : cover(now, width, height, own, false)) some.push_back(b);
                prune(some);
                if (some.size() < best.size()) best = std::move(some);
            }
        }
        return best;
    }

    using Mask = unsigned __int128;  // one bit per color
    static_assert(sizeof(Mask) * 8 >= kMostColors);
    constexpr int kFree = -2;    // a pixel that may be covered by anything

    // From the bottom up. Uses that a swap of two neighbors only changes those two layers.
    std::vector<int> findOrder(std::vector<int> const& pixels, int w, int h, int colors, bool thorough, std::vector<int> const& extra, bool slopes = false, Meter meter = {}) {
        std::vector<int> amount(colors), order;
        for (int p : pixels) {
            if (p >= 0) amount[p]++;
        }
        for (int c = 0; c < colors; c++) {
            if (amount[c]) order.push_back(c);
        }
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return amount[a] > amount[b]; });

        // The limit counts work instead of time, so results do not depend on how fast the PC is.
        size_t budget = slopes ? std::clamp<size_t>(2'000'000 / pixels.size(), 30, 300) : thorough ? std::clamp<size_t>(12'000'000 / pixels.size(), 200, 3000) : std::clamp<size_t>(1'500'000 / pixels.size(), 30, 300);
        std::map<std::pair<int, Mask>, int> known;
        std::vector<int> level(pixels.size());
        auto cost = [&](int color, Mask later) {
            auto [it, fresh] = known.try_emplace({color, later});
            if (fresh) {
                meter.set(known.size() / static_cast<double>(budget));
                for (size_t i = 0; i < pixels.size(); i++) {
                    int p = pixels[i];
                    level[i] = p < 0 ? -1 : p == color ? 0 : later >> p & 1 ? 1 : -1;
                    if (!extra.empty() && (extra[i] == color || extra[i] == kFree)) level[i] = 1;
                }
                it->second = static_cast<int>((slopes ? coverSlopes(level, w, h, 0, false) : coverOnce(level, w, h, 0, 0)).size());
            }
            return it->second;
        };
        auto total = [&](std::vector<int> const& some, size_t from, size_t to) {
            Mask later = 0;
            for (size_t i = from; i < some.size(); i++) later |= Mask{1} << some[i];
            int sum = 0;
            for (size_t i = from; i <= to; i++) {
                later &= ~(Mask{1} << some[i]);
                sum += cost(some[i], later);
            }
            return sum;
        };
        for (bool better = true; better && known.size() < budget;) {
            better = false;
            for (size_t i = 0; i + 1 < order.size() && known.size() < budget; i++) {
                auto next = order;
                std::swap(next[i], next[i + 1]);
                if (total(next, i, i + 1) < total(order, i, i + 1)) order = std::move(next), better = true;
            }
        }
        for (bool better = thorough; better && known.size() < budget;) {
            better = false;
            for (size_t i = 0; i < order.size(); i++) {
                for (size_t j = 0; j < order.size() && known.size() < budget; j++) {
                    if (i == j) continue;
                    auto next = order;
                    next.erase(next.begin() + i);
                    next.insert(next.begin() + j, order[i]);
                    if (total(next, std::min(i, j), std::max(i, j)) < total(order, std::min(i, j), std::max(i, j))) order = std::move(next), better = true;
                }
            }
        }
        return order;
    }

    // Every color gets a second place further up. Moves each small patch to where it saves the most.
    std::vector<int> movePatches(std::vector<int> const& pixels, std::vector<int> level, int w, int h, int colors) {
        std::vector<char> seen(pixels.size());
        std::vector<std::vector<int>> patches;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || pixels[start] < 0) continue;
            std::vector<int> patch{start};
            seen[start] = 1;
            for (size_t n = 0; n < patch.size(); n++) {
                int i = patch[n], x = i % w, y = i / w;
                auto visit = [&](int next) {
                    if (seen[next] || pixels[next] != pixels[start]) return;
                    seen[next] = 1;
                    patch.push_back(next);
                };
                if (x) visit(i - 1);
                if (x + 1 < w) visit(i + 1);
                if (y) visit(i - w);
                if (y + 1 < h) visit(i + w);
            }
            patches.push_back(std::move(patch));
        }
        std::vector<int> window;
        for (int pass = 0; pass < 2; pass++) {
            bool moved = false;
            for (auto const& patch : patches) {
                int x1 = w, y1 = h, x2 = 0, y2 = 0;
                for (int i : patch) x1 = std::min(x1, i % w), x2 = std::max(x2, i % w), y1 = std::min(y1, i / w), y2 = std::max(y2, i / w);
                x1 = std::max(0, x1 - 3), y1 = std::max(0, y1 - 3), x2 = std::min(w - 1, x2 + 3), y2 = std::min(h - 1, y2 + 3);
                int ww = x2 - x1 + 1, wh = y2 - y1 + 1;
                if (ww * wh > 1600) continue;
                int now = level[patch[0]], other = now < colors ? now + colors : now - colors;
                int low = std::min(now, other), high = std::max(now, other);
                auto count = [&] {
                    window.resize(static_cast<size_t>(ww) * wh);
                    Mask present[2] = {};
                    for (int y = 0; y < wh; y++) {
                        for (int x = 0; x < ww; x++) {
                            int l = window[y * ww + x] = level[(y + y1) * w + x + x1];
                            if (l >= low && l <= high) present[l >> 7] |= Mask{1} << (l & 127);
                        }
                    }
                    size_t sum = 0;
                    for (int l = low; l <= high; l++) {
                        if (present[l >> 7] >> (l & 127) & 1) sum += coverOnce(window, ww, wh, l, 0).size();
                    }
                    return sum;
                };
                size_t before = count();
                for (int i : patch) level[i] = other;
                if (count() < before) moved = true;
                else for (int i : patch) level[i] = now;
            }
            if (!moved) break;
        }
        return level;
    }

    // `extra` marks pixels that need nothing but may be covered by one color, or by all with kFree.
    // `base` holds the first free layer at each pixel and is updated.
    std::vector<Rect> layered(std::vector<int> const& pixels, int w, int h, int colors, bool thorough, bool slopes, bool slopedOrder = false, Meter meter = {}) {
        auto order = findOrder(pixels, w, h, colors, thorough, {}, slopedOrder, meter.part(0, .6));
        int count = static_cast<int>(order.size());
        std::vector<int> rank(colors), level(pixels.size(), -1);
        for (int i = 0; i < count; i++) rank[order[i]] = i;
        for (size_t i = 0; i < pixels.size(); i++) {
            if (pixels[i] >= 0) level[i] = rank[pixels[i]];
        }
        auto build = [&](std::vector<int> const& levels, Meter part) {
            std::vector<std::vector<Box>> parts(count * 2ull);
            auto one = [&](int l) { parts[l] = slopes ? coverSlopes(levels, w, h, l, thorough) : cover(levels, w, h, l, thorough); };
            if (thorough) parallel(count * 2, one, part);
            else for (int l = 0; l < count * 2; l++) one(l);
            std::vector<Rect> out;
            for (int l = 0; l < count * 2; l++) {
                for (auto const& b : parts[l]) out.push_back({b.x, b.y, b.w, b.h, order[l % count], l, 0, b.turned});
            }
            return out;
        };
        auto out = build(level, meter.part(.6, .75));
        if (!thorough) return out;
        if (auto next = build(movePatches(pixels, level, w, h, count), meter.part(.8, 1)); next.size() < out.size()) out = std::move(next);

        // Only what really overlaps needs an order, which keeps the game's Z order numbers small.
        std::vector<int> top(pixels.size());
        // Turned ones also touch the pixels next to them.
        auto touched = [&](Rect r, auto&& action) {
            if (r.turned) r.x--, r.y--, r.w += 2, r.h += 2;
            eachPixel(r, [&](int x, int y) {
                if (x >= 0 && y >= 0 && x < w && y < h) action(top[y * w + x]);
            });
        };
        for (size_t from = 0; from < out.size();) {
            size_t to = from;
            int layer = out[from].layer;
            while (to < out.size() && out[to].layer == layer) to++;
            for (size_t i = from; i < to; i++) {
                int most = 0;
                touched(out[i], [&](int& t) { most = std::max(most, t); });
                out[i].layer = most;
            }
            for (size_t i = from; i < to; i++) {
                touched(out[i], [&](int& t) { t = std::max(t, out[i].layer + 1); });
            }
            from = to;
        }
        std::stable_sort(out.begin(), out.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
        return out;
    }

    float apart(Lab const& a, Lab const& b) {
        return std::sqrt(distance(a, b));
    }

    // Edges in images are blurred. Pixels that are only a mix of the colors on both sides become one of the two.
    // Goes by the original color: with few colors, the nearest one to such a mix can be one that is not there at all.
    void sharpen(std::vector<int>& pixels, int w, int h, std::vector<Lab> const& tones, std::vector<Lab> const& original) {
        for (int round = 0; round < 2; round++) {
            auto const before = pixels;
            for (int i = 0; i < w * h; i++) {
                int x = i % w, y = i / w, own = before[i], best = own;
                if (own < 0) continue;
                float least = .12f;  // how much of a detour it is from one side over this color to the other
                for (auto [dx, dy] : {std::pair{1, 0}, {0, 1}, {1, 1}, {1, -1}}) {
                    for (auto [back, on] : {std::pair{1, 1}, {1, 2}, {2, 1}}) {
                        int xa = x - dx * back, ya = y - dy * back, xb = x + dx * on, yb = y + dy * on;
                        if (std::min({xa, ya, xb, yb}) < 0 || std::max(xa, xb) >= w || std::max(ya, yb) >= h) continue;
                        int a = before[ya * w + xa], b = before[yb * w + xb];
                        if (a < 0 || b < 0 || a == own || b == own) continue;
                        float whole = apart(tones[a], tones[b]), first = apart(tones[a], original[i]), second = apart(original[i], tones[b]);
                        if (whole < .3f) continue;
                        if (float detour = (first + second) / whole - 1; detour < least) least = detour, best = first < second ? a : b;
                    }
                }
                pixels[i] = best;
            }
        }
    }

    // Stems, wires and the like: thin, long and clearly different from what is around them. Each bit of one hardly shows,
    // but a line with holes looks broken, so what makes pictures simpler has to leave all of it alone.
    std::vector<char> linesIn(std::vector<int> const& pixels, int w, int h, std::vector<Lab> const& tones) {
        constexpr int kLongEnough = 9, kBetween = 5;  // the shorter one between leaves, for example
        constexpr float kClear = .1f;
        std::vector<char> thick(pixels.size()), seen(pixels.size()), out(pixels.size());
        for (int y = 0; y + 2 < h; y++) {
            for (int x = 0; x + 2 < w; x++) {
                int own = pixels[y * w + x];
                bool same = true;
                for (int n = 1; n < 9 && same; n++) same = pixels[(y + n / 3) * w + x + n % 3] == own;
                for (int n = 0; n < 9 && same; n++) thick[(y + n / 3) * w + x + n % 3] = 1;
            }
        }
        std::vector<int> line;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || thick[start] || pixels[start] < 0) continue;
            int const own = pixels[start];
            int x1 = w, x2 = 0, y1 = h, y2 = 0, borders = 0;
            float contrast = 0;
            bool goesOn = false;  // as something thicker
            line.assign(1, start);
            seen[start] = 1;
            for (size_t n = 0; n < line.size(); n++) {
                int x = line[n] % w, y = line[n] / w;
                x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
                for (int side = 0; side < 9; side++) {
                    int nx = x + side % 3 - 1, ny = y + side / 3 - 1;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    int next = ny * w + nx;
                    if (pixels[next] == own) {
                        goesOn |= thick[next] != 0;
                        if (!seen[next] && !thick[next]) seen[next] = 1, line.push_back(next);
                    }
                    else if (side % 2 && pixels[next] >= 0) contrast += apart(tones[own], tones[pixels[next]]), borders++;
                }
            }
            if (std::max(x2 - x1, y2 - y1) + 1 < (goesOn ? kBetween : kLongEnough) || contrast < kClear * borders) continue;
            for (int i : line) out[i] = 1;
        }
        return out;
    }

    std::vector<std::vector<char>> linesIn(std::vector<std::vector<int>> const& pictures, int w, int h, std::vector<Lab> const& tones) {
        std::vector<std::vector<char>> out(pictures.size());
        parallel(static_cast<int>(pictures.size()), [&](int f) { out[f] = linesIn(pictures[f], w, h, tones); });
        return out;
    }

    // Takes out rectangles that hardly change the picture. `least` is the visible difference one has to make:
    // the color distance to what would show instead, summed over its pixels. Never opens holes.
    bool dropWeak(Result& result, std::vector<int> const& target, std::vector<Lab> const& tones, float least, std::vector<char> const& lines = {}) {
        constexpr float kHole = 1000.f;
        int w = result.width;
        std::vector<std::vector<int>> stacks(result.pixels.size());
        for (int n = 0; n < static_cast<int>(result.rects.size()); n++) {
            auto const& r = result.rects[n];
            eachPixel(r, [&](int x, int y) { stacks[y * w + x].push_back(n); });
        }
        std::vector<char> gone(result.rects.size());
        bool any = false;
        for (float limit : {least / 4, least / 2, least}) {  // the least visible ones first
            for (int n = 0; n < static_cast<int>(result.rects.size()); n++) {
                if (gone[n]) continue;
                auto const& r = result.rects[n];
                float loss = 0;
                eachPixel(r, [&](int x, int y) {
                    auto const& stack = stacks[y * w + x];
                    if (loss >= limit + 50 || stack.back() != n) return;
                    if (stack.size() < 2) {
                        loss += kHole;
                        return;
                    }
                    if (int i = y * w + x; !lines.empty() && lines[i] && r.color == target[i] && result.rects[stack[stack.size() - 2]].color != r.color) loss += kHole;
                    auto const& want = tones[target[y * w + x]];
                    loss += apart(tones[result.rects[stack[stack.size() - 2]].color], want) - apart(tones[r.color], want);
                });
                if (loss >= limit) continue;
                gone[n] = 1;
                any = true;
                eachPixel(r, [&](int x, int y) { std::erase(stacks[y * w + x], n); });
            }
        }
        std::vector<Rect> kept;
        for (size_t n = 0; n < gone.size(); n++) {
            if (!gone[n]) kept.push_back(result.rects[n]);
        }
        result.rects = std::move(kept);
        return any;
    }

    // Lets pixels take a neighbor's color where that hardly shows. Every border between two colors costs `border`,
    // so ragged edges between similar shades become clean, while lines and spots with real contrast stay.
    // The frame before and after count as neighbors too, with `flicker` as the cost of a change.
    void smooth(std::vector<std::vector<int>>& frames, int w, int h, std::vector<Lab> const& tones, std::vector<std::vector<Lab>> const& originals, float border, float flicker, std::vector<std::vector<char>> const& lines = {}) {
        auto const targets = frames;
        int amount = static_cast<int>(frames.size());
        for (int round = 0; round < 8; round++) {
            bool changed = false;
            for (int f = 0; f < amount; f++) {
                auto& pixels = frames[f];
                auto const &before = frames[(f + amount - 1) % amount], &after = frames[(f + 1) % amount];
                for (int half = 0; half < 2; half++) {  // like a chessboard, so no direction is favored
                    for (int y = 0; y < h; y++) {
                        for (int x = (y + half) % 2; x < w; x += 2) {
                            int i = y * w + x, around[6], count = 0;
                            if (pixels[i] < 0 || (!lines.empty() && lines[f][i])) continue;
                            if (x) around[count++] = pixels[i - 1];
                            if (x + 1 < w) around[count++] = pixels[i + 1];
                            if (y) around[count++] = pixels[i - w];
                            if (y + 1 < h) around[count++] = pixels[i + w];
                            int beside = count;
                            if (amount > 1) around[count++] = before[i], around[count++] = after[i];
                            if (std::all_of(around, around + count, [&](int c) { return c == pixels[i]; })) continue;
                            auto cost = [&](int color) {
                                float sum = (apart(tones[color], originals[f][i]) + apart(tones[color], tones[targets[f][i]])) / 2;
                                for (int n = 0; n < count; n++) sum += around[n] != color ? n < beside ? border : flicker : 0;
                                return sum;
                            };
                            int best = pixels[i];
                            float least = cost(best) - 1e-5f;
                            for (int n = 0; n < count; n++) {
                                if (around[n] < 0 || around[n] == best) continue;
                                if (float c = cost(around[n]); c < least) least = c, best = around[n];
                            }
                            if (best != pixels[i]) pixels[i] = best, changed = true;
                        }
                    }
                }
            }
            if (!changed) break;
        }
    }

    // Brings all frames to the wanted size and one palette. Fills everything of the result but the rectangles.
    bool quantize(std::vector<Image> const& images, int detail, Options const& options, Result& out, std::vector<std::vector<Lab>>& originals) {
        int count = static_cast<int>(images.size()), width = images[0].width, height = images[0].height;
        double ratio = static_cast<double>(detail) / std::max(width, height);
        bool exact = ratio >= 1;
        out.width = exact ? width : std::max(1, static_cast<int>(std::lround(width * ratio)));
        out.height = exact ? height : std::max(1, static_cast<int>(std::lround(height * ratio)));
        // Choose colors at a higher resolution and let each pixel vote. Plain averaging would
        // invent muddy in-between colors along every edge, which look bad and cost objects.
        int const fineness = exact ? 1 : detail > 128 || count > 1 ? 2 : 4;
        std::vector<Image> fine(count), coarse(count);
        originals.resize(count);
        out.pictures.resize(count);
        parallel(count, [&](int f) {
            coarse[f] = resample(images[f], out.width, out.height);
            fine[f] = exact ? coarse[f] : resample(images[f], out.width * fineness, out.height * fineness);
            auto const& from = coarse[f].rgba;
            originals[f].reserve(from.size() / 4);
            for (size_t i = 0; i < from.size(); i += 4) originals[f].push_back(toLab({from[i], from[i + 1], from[i + 2]}));
        });
        // One palette for all frames, or colors would change from frame to frame.
        Image all;
        // Pixel art has few colors, and one that shows up only for a moment is as real as the others.
        if (options.pixelArt && exact && count > 1) all = everyColor(coarse, options.colors);
        auto palette = makePalette(!all.rgba.empty() ? all : count > 1 ? sampled(fine, 2) : fine[0], options.colors);
        if (palette.empty()) {
            out.error = "Nothing is left of the image. It is fully transparent.";
            return false;
        }
        parallel(count, [&](int f) {
            auto votes = assign(fine[f], palette);
            auto& pixels = out.pictures[f] = assign(coarse[f], palette);
            for (int y = 0; y < out.height; y++) {
                for (int x = 0; x < out.width; x++) {
                    int& pixel = pixels[y * out.width + x];
                    if (pixel < 0) continue;
                    std::array<int, kMostColors> amount{};
                    int best = -1, solid = 0;
                    for (int n = 0; n < fineness * fineness; n++) {
                        int v = votes[(y * fineness + n / fineness) * fine[f].width + x * fineness + n % fineness];
                        if (v < 0) continue;
                        solid++;
                        amount[v]++;
                        if (best < 0 || amount[v] > amount[best]) best = v;
                    }
                    if (best < 0) continue;
                    if (amount[best] * 2 < solid) {
                        // No clear winner: the one closest to the average, but never a color that is not there.
                        for (int v = 0; v < kMostColors; v++) {
                            if (amount[v] && distance(palette[v], palette[pixel]) < distance(palette[best], palette[pixel])) best = v;
                        }
                    }
                    pixel = best;
                }
            }
        });

        // Colors that become the same once rounded for the game count as one.
        std::vector<char> used(palette.size());
        for (auto const& picture : out.pictures) {
            for (int p : picture) {
                if (p >= 0) used[p] = 1;
            }
        }
        std::vector<int> merged(palette.size());
        for (size_t n = 0; n < palette.size(); n++) {
            if (!used[n]) continue;
            auto tone = toHsv(fromLab(palette[n]));
            auto shown = fromHsv(tone);
            auto same = std::find_if(out.palette.begin(), out.palette.end(), [&](Color const& c) { return c == shown; });  // std::find does not compile for this type with MSVC 14.52
            merged[n] = static_cast<int>(same - out.palette.begin());
            if (same != out.palette.end()) continue;
            out.palette.push_back(shown);
            out.tones.push_back(tone);
        }
        for (auto& picture : out.pictures) {
            for (int& p : picture) {
                if (p >= 0) p = merged[p];
            }
        }
        for (int p : out.pictures[0]) out.opaque += p >= 0;
        if (out.palette.empty()) {
            out.error = "Nothing is left of the image. It is almost fully transparent.";
            return false;
        }
        return true;
    }

    void finish(Result& out, Options const& options) {
        std::vector<char> seen(out.palette.size());
        for (auto const& picture : out.pictures) {
            for (int p : picture) {
                if (p >= 0) seen[p] = 1;
            }
        }
        out.shades = static_cast<int>(std::count(seen.begin(), seen.end(), char(1)));
        out.detail = std::max(out.width, out.height);
        out.colors = options.colors;
        out.simplify = options.simplify;
    }

    // Turned squares either cut or overlap the corners of the pixels along their edges. Takes what fits better for each:
    // no gaps, no colors from below that do not belong there, and nothing thin next to it gets lost.
    void fitSlopes(Result& out) {
        constexpr int kFine = 4;
        int w = out.width, h = out.height, fw = w * kFine, fh = h * kFine;
        auto pixelAt = [&](int x, int y) { return x < 0 || y < 0 || x >= w || y >= h ? -1 : out.pixels[y * w + x]; };
        std::vector<Lab> tones;
        for (auto const& c : out.palette) tones.push_back(toLab(c));
        // How much a wrong color at a fine place would stand out.
        auto wrong = [&](int x, int y, int color) {
            int px = x / kFine, py = y / kFine, dx = x % kFine, dy = y % kFine;
            int own = pixelAt(px, py);
            if (color == own) return 0.f;
            float loss = color < 0 || own < 0 ? 5.f : apart(tones[color], tones[own]);
            if ((dx == 1 || dx == 2) && (dy == 1 || dy == 2)) return loss;
            // A corner may only be cut by the color on both sides of it. That is what a slope looks like.
            return color != pixelAt(px + (dx < 2 ? -1 : 1), py) || color != pixelAt(px, py + (dy < 2 ? -1 : 1)) ? loss : 0.f;
        };
        // Calls action(index, x, y) for all fine places under a rectangle, or only those along one side that can be cut.
        auto each = [&](Rect const& r, int side, auto&& action) {
            if (!r.turned) {
                for (int y = r.y * kFine; y < (r.y + r.h) * kFine; y++) {
                    for (int x = r.x * kFine; x < (r.x + r.w) * kFine; x++) action(y * fw + x, x, y);
                }
                return;
            }
            int u1 = r.x, u2 = r.x + r.w - 1, v1 = r.y, v2 = r.y + r.h - 1;
            int left = std::max(0, (u1 + v1) / 2 - 2), right = std::min(w - 1, (u2 + v2) / 2 + 2), top = std::max(0, (u1 - v2) / 2 - 2), bottom = std::min(h - 1, (u2 - v1) / 2 + 2);
            for (int y = top * kFine; y < (bottom + 1) * kFine; y++) {
                for (int x = left * kFine; x < (right + 1) * kFine; x++) {
                    float px = (x + .5f) / kFine - .5f, py = (y + .5f) / kFine - .5f, u = px + py, v = px - py;
                    float past[] = {u1 - u, u - u2, v1 - v, v - v2};
                    bool in = side < 0 || past[side] > .5f;
                    for (int s = 0; s < 4; s++) in &= past[s] <= r.grow[s];
                    if (in) action(y * fw + x, x, y);
                }
            }
        };
        if (std::none_of(out.rects.begin(), out.rects.end(), [](Rect const& r) { return r.turned; })) return;
        std::vector<std::vector<int>> stacks(static_cast<size_t>(fw) * fh);
        for (int n = 0; n < static_cast<int>(out.rects.size()); n++) each(out.rects[n], -1, [&](int i, int, int) { stacks[i].push_back(n); });
        for (int n = static_cast<int>(out.rects.size()) - 1; n >= 0; n--) {
            auto& r = out.rects[n];
            if (!r.turned) continue;
            for (int side = 0; side < 4; side++) {
                float grown = 0, cut = 0;
                each(r, side, [&](int i, int x, int y) {
                    auto const& stack = stacks[i];
                    if (stack.back() != n) return;
                    grown += wrong(x, y, r.color);
                    cut += wrong(x, y, stack.size() > 1 ? out.rects[stack[stack.size() - 2]].color : -1);
                });
                if (cut > grown) continue;
                each(r, side, [&](int i, int, int) { std::erase(stacks[i], n); });
                r.grow[side] = .5f;
            }
        }
    }

    Result attempt(Image const& image, int detail, Options const& wanted, bool thorough, Meter meter = {}) {
        auto options = wanted;
        // With small pixels the steps do not show, and looking for slopes would take long.
        options.slopes = options.slopes && detail <= 256;
        Result out;
        std::vector<std::vector<Lab>> originals;
        if (!quantize({image}, detail, options, out, originals)) return out;
        out.pixels = out.pictures[0];
        int colors = static_cast<int>(out.palette.size());
        if (options.simplify > 0) {
            std::vector<Lab> tones;
            for (auto const& c : out.palette) tones.push_back(toLab(c));
            if (options.slopes && (options.autoLevel > kManual ? options.autoLevel < 4 : options.simplify >= 7)) sharpen(out.pixels, out.width, out.height, tones, originals[0]), out.pictures = {out.pixels};
            auto const target = out.pixels;
            std::vector<std::vector<char>> lines(1);
            if (options.pixelArt) lines[0] = linesIn(target, out.width, out.height, tones);
            smooth(out.pictures, out.width, out.height, tones, originals, options.simplify * 0.006f, 0, options.pixelArt ? lines : std::vector<std::vector<char>>{});
            out.pixels = out.pictures[0];
            // Fewer details also make the rest easier to pack, which reveals more to drop.
            for (int round = 0; round < (thorough ? 3 : 1); round++) {
                out.rects = layered(out.pixels, out.width, out.height, colors, false, options.slopes, false, meter.part(round * .1, round * .1 + .1));
                if (!dropWeak(out, target, tones, options.simplify * 0.04f, lines[0])) break;
                out.pixels = draw(out);
            }
        }
        meter = meter.part(.3, 1);
        if (!thorough || !options.slopes) out.rects = layered(out.pixels, out.width, out.height, colors, thorough, options.slopes, false, meter);
        else {
            std::array<std::vector<Rect>, 2> rects;
            parallel(2, [&](int n) { rects[n] = layered(out.pixels, out.width, out.height, colors, true, true, n == 1, n == 1 ? meter : Meter{}); });
            if (rects[1].size() < rects[0].size()) std::swap(rects[0], rects[1]);
            out.rects = std::move(rects[0]);
            fitSlopes(out);
        }
        out.pictures = {out.pixels};
        out.delays = {0};
        finish(out, options);
        return out;
    }

    // The original at a fixed size, to compare results of any resolution with.
    struct Reference {
        int width = 0, height = 0;
        bool sharp = false;  // large enough to judge small text
        bool movie = false;
        std::vector<Lab> colors;
        std::vector<char> solid;

        explicit Reference(Image const& image, int size = 400) {
            double ratio = std::min(1.0, static_cast<double>(size) / std::max(image.width, image.height));
            auto view = resample(image, std::max(1, static_cast<int>(image.width * ratio)), std::max(1, static_cast<int>(image.height * ratio)));
            width = view.width, height = view.height, sharp = size > 400;
            for (size_t i = 0; i < view.rgba.size(); i += 4) {
                colors.push_back(toLab({view.rgba[i], view.rgba[i + 1], view.rgba[i + 2]}));
                solid.push_back(view.rgba[i + 3] >= 128);
            }
        }

        // Color distance, where a few large mistakes such as lost outlines count more than many tiny ones. 0 is identical.
        float error(Result const& result) const { return error(result, result.pixels); }
        float error(Result const& result, std::vector<int> const& picture) const {
            std::vector<Lab> tones;
            for (auto const& c : result.palette) tones.push_back(toLab(c));
            double sum = 0;
            int count = 0;
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    int p = picture[(2 * y + 1) * result.height / (2 * height) * result.width + (2 * x + 1) * result.width / (2 * width)];
                    bool there = solid[y * width + x];
                    if (!there && p < 0) continue;
                    count++;
                    sum += there && p >= 0 ? distance(tones[p], colors[y * width + x]) : 0.25f;
                }
            }
            // A small character in a movie with nothing around it is not worth more than one with a background.
            if (movie && count) count = std::max(count, width * height / 2);
            return count ? static_cast<float>(std::sqrt(sum / count)) : 0.f;
        }

        // The share of the picture whose color has nothing close to it in the palette. The error alone hardly
        // notices when a whole shade is gone, such as the shadows on skin.
        float lost(Result const& result) const {
            std::vector<Lab> tones;
            for (auto const& c : result.palette) tones.push_back(toLab(c));
            size_t count = 0, gone = 0;
            for (size_t i = 0; i < colors.size(); i += 3) {
                if (!solid[i]) continue;
                count++;
                gone += std::none_of(tones.begin(), tones.end(), [&](Lab const& c) { return distance(c, colors[i]) < .06f * .06f; });
            }
            return count ? static_cast<float>(gone) / count : 0.f;
        }
    };

    // Tries sizes, color counts and how much to simplify, and takes the best trade between likeness and objects.
    // The level says how many objects a certain gain in likeness is worth.
    // `spread` is how many objects of the whole movie stand behind one object of this frame.
    void choose(Image const& image, Options& options, Reference const& reference, double spread, Meter meter) {
        int longest = std::max(image.width, image.height);
        double worth = 400 * std::pow(1.6, std::clamp(options.autoLevel, -3.f, 10.f) - 1) / spread;
        bool rough = options.autoLevel < 4, sharp = reference.sharp;
        int const most = std::min(longest, sharp ? kMostPixels : 256);
        struct Try {
            int detail, colors, simplify;
            double score = 0;
        };
        auto run = [&](std::vector<Try>& tries, Meter part) {
            parallel(static_cast<int>(tries.size()), [&](int i) {
                tries[i].score = 1e9;
                if (part.stopped()) return;
                auto setup = options;
                setup.colors = tries[i].colors, setup.simplify = tries[i].simplify;
                auto result = attempt(image, tries[i].detail, setup, false);
                double objects = static_cast<double>(result.rects.size());
                double const missing = !rough || !result.error.empty() ? 0 : 2 * std::max(0.f, reference.lost(result) - .08f);  // blurred edges are a few percent
                tries[i].score = result.error.empty() ? reference.error(result) / 0.05 * (rough && options.slopes ? std::max(1.f, reference.error(result) / 0.07f) : 1.f) + missing + objects / worth + (objects > options.maxObjects * 1.1 ? 1e6 + objects : 0) : 1e9;
            }, part);
            return *std::min_element(tries.begin(), tries.end(), [](Try const& a, Try const& b) { return a.score < b.score; });
        };
        std::vector<Try> tries;
        for (int detail : {256, 320, 400, 512, 640, 800, 1024}) {
            if (sharp && detail < longest) tries.push_back({detail, options.colors, 3});
        }
        if (sharp && longest <= most) tries.push_back({longest, options.colors, 3});
        for (int detail : {16, 24, 32, 40, 48, 64, 80, 96, 112, 128, 144, 160, 200, 256}) {
            if (sharp || detail >= longest) continue;
            for (int simplify : {4, 7}) tries.push_back({detail, 16, simplify});
            if (rough) tries.push_back({detail, 5, 10});
        }
        if (!sharp && longest <= 256) tries.push_back({longest, 16, 5}), tries.push_back({longest, 5, 7});
        auto best = run(tries, meter.part(0, .3));
        std::vector<Try> closer{best};
        for (int colors : sharp ? std::vector<int>{} : std::vector<int>{3, 4, 6, 8, 12, 16, 20, 24, 32}) closer.push_back({best.detail, colors, best.simplify});
        if (!sharp) best = run(closer, meter.part(.3, .5));
        closer = {best};
        for (int simplify : rough ? std::vector<int>{4, 7, 10, 14, 20} : sharp ? std::vector<int>{1, 2, 4} : std::vector<int>{2, 4, 6, 7}) {
            for (double step : {0.88, 1.0, 1.13}) {
                if (sharp && step != 1 && simplify != 2) continue;
                int detail = std::clamp(static_cast<int>(std::lround(best.detail * step)), std::min(4, most), most);
                closer.push_back({detail, best.colors, simplify});
                if (rough && step == 1) {
                    for (int colors : {12, 24}) {
                        if (colors > best.colors) closer.push_back({detail, colors, simplify});
                    }
                }
            }
        }
        best = run(closer, meter.part(.5, 1));
        options.detail = best.detail;
        options.colors = best.colors;
        options.simplify = best.simplify;
    }

    // What frames from a to b have in common: the color most of them show, if it is never transparent.
    std::vector<int> common(std::vector<std::vector<int>> const& pictures, int a, int b) {
        if (b - a == 1) return pictures[a];
        std::vector<int> out(pictures[a].size());
        for (size_t i = 0; i < out.size(); i++) {
            int best = -1, lead = 0, count = 0;
            bool solid = true;
            for (int f = a; f < b; f++) {
                int p = pictures[f][i];
                solid &= p >= 0;
                if (!lead) best = p;
                lead += p == best ? 1 : -1;
            }
            for (int f = a; f < b; f++) count += pictures[f][i] == best;
            out[i] = !solid ? -1 : count * 2 > b - a ? best : kFree;
        }
        return out;
    }

    // Changes from the shared picture that hardly show are not worth an object in every frame.
    void ignoreSmallChanges(std::vector<int>& picture, std::vector<int> const& shared, int w, int h, std::vector<Lab> const& tones, float least, std::vector<char> const& lines) {
        std::vector<char> seen(picture.size());
        std::vector<int> patch;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || picture[start] == shared[start]) continue;
            patch.assign(1, start);
            seen[start] = 1;
            float change = 0;
            for (size_t n = 0; n < patch.size(); n++) {
                int i = patch[n], x = i % w, y = i / w;
                if (!lines.empty() && lines[i]) change += 1000.f;
                change += picture[i] >= 0 && shared[i] >= 0 ? apart(tones[picture[i]], tones[shared[i]]) : 1000.f;
                auto visit = [&](int next) {
                    if (seen[next] || picture[next] == shared[next]) return;
                    seen[next] = 1;
                    patch.push_back(next);
                };
                if (x) visit(i - 1);
                if (x + 1 < w) visit(i + 1);
                if (y) visit(i - w);
                if (y + 1 < h) visit(i + w);
            }
            if (change >= least) continue;
            for (int i : patch) picture[i] = shared[i];
        }
    }

    // A rectangle that stays for some frames in a row. Frames run in a circle, so `to` can be past the last one.
    struct Span {
        Box box;
        int level;
        int from, to;     // when it may be there
        int first, last;  // when it has to be there
        // Instead of the four above for objects that may come and go more than once: one bit for each frame.
        uint64_t may = 0, must = 0;
        bool always(int frames) const { return may ? std::popcount(may) >= frames : to - from + 1 >= frames; }
    };
    constexpr int kMostScattered = 64;

    // Like cover(), but over all frames at once: takes the rectangle that covers the most in space and time first.
    std::vector<Span> coverOverTime(std::vector<std::vector<int>> const& levels, int width, int own, bool thorough, bool scattered, Tally& tally, double weight) {
        int frames = static_cast<int>(levels.size()), height = static_cast<int>(levels[0].size()) / width;
        int x1 = width, y1 = height, x2 = -1, y2 = -1;
        for (auto const& level : levels) {
            for (int i = 0; i < width * height; i++) {
                if (level[i] != own) continue;
                int x = i % width, y = i / width;
                x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
            }
        }
        std::vector<Span> out;
        if (x2 < 0 || tally.meter.stopped()) return out;
        int w = x2 - x1 + 1, h = y2 - y1 + 1;
        size_t const area = static_cast<size_t>(w) * h;
        std::vector<std::vector<char>> usable(frames), open(frames);
        std::vector<std::vector<int>> blocked(frames), prefix(frames);
        auto recount = [&](int f, int y) {
            int* row = &prefix[f][static_cast<size_t>(y) * (w + 1)];
            for (int x = 0; x < w; x++) row[x + 1] = row[x] + open[f][y * w + x];
        };
        size_t left = 0;
        for (int f = 0; f < frames; f++) {
            usable[f].resize(area), open[f].resize(area);
            blocked[f].resize(static_cast<size_t>(w + 1) * (h + 1)), prefix[f].resize(static_cast<size_t>(w + 1) * h);
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    int l = levels[f][(y + y1) * width + x + x1];
                    usable[f][y * w + x] = l >= own;
                    open[f][y * w + x] = l == own;
                    left += l == own;
                    auto* sums = &blocked[f][(y + 1) * (w + 1) + x + 1];
                    *sums = sums[-1] + sums[-(w + 1)] - sums[-(w + 1) - 1] + (l < own);
                }
                recount(f, y);
            }
        }
        auto fits = [&](int f, Box const& b) {
            auto const& s = blocked[f];
            int a = b.y * (w + 1), c = (b.y + b.h) * (w + 1);
            return s[c + b.x + b.w] - s[c + b.x] - s[a + b.x + b.w] + s[a + b.x] == 0;
        };

        // Candidates: what covers single frames well, and what fits into longer and longer stretches.
        std::set<std::array<int, 6>> known;
        std::vector<int> lengths;
        for (int length = 1; length < frames; length = std::max(length + 1, length * 3 / 2)) lengths.push_back(length);
        lengths.push_back(frames);
        std::vector<int> together(area);
        double steps = 0;
        for (int length : lengths) steps += length == frames ? 1 : (frames - 1) / std::max(1, length / 2) + 1;
        for (int length : lengths) {
            int step = std::max(1, length / 2);
            for (int start = 0; start < (length == frames ? 1 : frames); start += step) {
                tally.add(weight * .7 / steps);
                if (tally.meter.stopped()) return out;
                std::fill(together.begin(), together.end(), 1);
                for (int n = start; n < start + length; n++) {
                    auto const &can = usable[n % frames], &must = open[n % frames];
                    for (size_t i = 0; i < area; i++) {
                        if (!can[i]) together[i] = -1;
                        else if (must[i] && together[i] > 0) together[i] = 0;
                    }
                }
                for (int strategy = 0; strategy < (thorough && (length <= 3 || area * frames < 300000) ? 4 : 1); strategy++) {
                    for (auto const& b : coverOnce(together, w, h, 0, strategy)) {
                        int from = start, to = start + length - 1;
                        if (scattered) {
                            known.insert({b.x, b.y, b.w, b.h, 0, 0});
                            continue;
                        }
                        while (to - from + 1 < frames && fits((from + frames - 1) % frames, b)) {
                            if (--from < 0) from += frames, to += frames;
                        }
                        while (to - from + 1 < frames && fits((to + 1) % frames, b)) to++;
                        if (to - from + 1 == frames) from = 0, to = frames - 1;
                        known.insert({b.x, b.y, b.w, b.h, from, to});
                    }
                }
            }
        }
        std::vector<std::array<int, 6>> pool(known.begin(), known.end());
        // When a scattered one fits at all.
        std::vector<uint64_t> times64(scattered ? pool.size() : 0);
        for (size_t n = 0; n < times64.size(); n++) {
            for (int f = 0; f < frames; f++) times64[n] |= static_cast<uint64_t>(fits(f, {pool[n][0], pool[n][1], pool[n][2], pool[n][3]})) << f;
        }
        auto eachFrame = [&](int which, auto&& action) {
            if (scattered) {
                for (uint64_t bits = times64[which]; bits; bits &= bits - 1) action(std::countr_zero(bits));
            }
            else for (int n = pool[which][4]; n <= pool[which][5]; n++) action(n % frames);
        };
        auto gainOf = [&](int which) {
            auto const& c = pool[which];
            int gain = 0;
            eachFrame(which, [&](int f) {
                auto const& sums = prefix[f];
                for (int y = c[1]; y < c[1] + c[3]; y++) gain += sums[static_cast<size_t>(y) * (w + 1) + c[0] + c[2]] - sums[static_cast<size_t>(y) * (w + 1) + c[0]];
            });
            return gain;
        };
        std::priority_queue<std::pair<int, int>> queue;
        for (int n = 0; n < static_cast<int>(pool.size()); n++) queue.push({gainOf(n), -n});
        double const all = static_cast<double>(left);
        while (left && !queue.empty() && !tally.meter.stopped()) {
            auto [before, minus] = queue.top();
            queue.pop();
            auto const& c = pool[-minus];
            int gain = gainOf(-minus);  // others may have covered some of it by now
            if (!gain) continue;
            if (gain < before && !queue.empty() && gain < queue.top().first) {
                queue.push({gain, minus});
                continue;
            }
            eachFrame(-minus, [&](int f) {
                for (int y = c[1]; y < c[1] + c[3]; y++) {
                    std::fill_n(open[f].begin() + static_cast<size_t>(y) * w + c[0], c[2], char(0));
                    recount(f, y);
                }
            });
            left -= gain;
            tally.add(weight * .3 * gain / all);
            out.push_back({{c[0], c[1], c[2], c[3]}, own, c[4], c[5], c[4], c[5], scattered ? times64[-minus] : 0, scattered ? times64[-minus] : 0});
        }

        // Later ones can make earlier ones unnecessary, or needed for a shorter time.
        std::vector<std::vector<int>> times(frames, std::vector<int>(area));
        auto each = [&](Span const& s, int n, auto&& action) {
            for (int y = s.box.y; y < s.box.y + s.box.h; y++) {
                for (int x = s.box.x; x < s.box.x + s.box.w; x++) {
                    if (levels[n % frames][(y + y1) * width + x + x1] == own) action(times[n % frames][y * w + x]);
                }
            }
        };
        for (auto const& s : out) {
            for (uint64_t bits = s.may; bits; bits &= bits - 1) each(s, std::countr_zero(bits), [](int& t) { t++; });
            for (int n = s.from; !s.may && n <= s.to; n++) each(s, n, [](int& t) { t++; });
        }
        auto volume = [](Span const& s) { return static_cast<int64_t>(s.box.w) * s.box.h * (s.may ? std::popcount(s.may) : s.to - s.from + 1); };
        std::stable_sort(out.begin(), out.end(), [&](Span const& a, Span const& b) { return volume(a) < volume(b); });
        std::erase_if(out, [&](Span& s) {
            if (s.may) {
                uint64_t needed = 0;
                for (uint64_t bits = s.may; bits; bits &= bits - 1) {
                    bool here = false;
                    each(s, std::countr_zero(bits), [&](int& t) { here |= t < 2; });
                    if (here) needed |= bits & (~bits + 1);
                }
                if (needed && s.always(frames)) return false;  // costs no group
                for (uint64_t bits = s.may & ~needed; bits; bits &= bits - 1) each(s, std::countr_zero(bits), [](int& t) { t--; });
                s.must = needed;
                return !needed;
            }
            int first = -1, last = -1;
            for (int n = s.from; n <= s.to; n++) {
                bool needed = false;
                each(s, n, [&](int& t) { needed |= t < 2; });
                if (needed) first = first < 0 ? n : first, last = n;
            }
            bool all = first >= 0 && s.always(frames);
            for (int n = s.from; n <= s.to && !all; n++) {
                if (first < 0 || n < first || n > last) each(s, n, [](int& t) { t--; });
            }
            if (!all) s.first = first, s.last = last;
            return first < 0;
        });
        for (auto& s : out) s.box.x += x1, s.box.y += y1;
        return out;
    }

    // Every set of objects that comes and goes together costs a group and two triggers, so objects share few stretches of time.
    void shareTimes(Result& out, std::vector<Span> const& spans, std::vector<int> const& colorOf) {
        int frames = static_cast<int>(out.pictures.size());
        out.sets = {std::vector<char>(frames, 1)};
        out.rects.clear();
        auto place = [&](Span const& s, int set) { out.rects.push_back({s.box.x, s.box.y, s.box.w, s.box.h, colorOf[s.level], s.level, set}); };
        std::vector<Span const*> open;
        for (auto const& s : spans) {
            if (s.always(frames)) place(s, 0);
            else open.push_back(&s);
        }
        // counts[a, b]: how many objects could be there exactly from a to b. For one object, these form a rectangle.
        int rows = frames + 1, columns = frames * 2 + 1;
        std::vector<int> changes(static_cast<size_t>(rows) * columns);
        auto mark = [&](Span const& s, int by) {
            for (int shift : {0, frames}) {
                int a1 = std::max(0, s.from - shift), a2 = std::min(frames - 1, s.first - shift), b1 = s.last - shift, b2 = s.to - shift;
                if (a1 > a2 || b1 < 0) continue;
                changes[a1 * columns + b1] += by, changes[a1 * columns + b2 + 1] -= by;
                changes[(a2 + 1) * columns + b1] -= by, changes[(a2 + 1) * columns + b2 + 1] += by;
            }
        };
        // Whether [a, b] suits an object, turned once around the circle if needed. Returns the shift, or -1.
        auto inside = [&](Span const& s, int a, int b) {
            for (int shift : {0, frames}) {
                if (a + shift >= s.from && b + shift <= s.to) return shift;
            }
            return -1;
        };
        for (auto s : open) mark(*s, 1);
        std::vector<std::pair<int, int>> chosen;
        std::vector<int> counts(changes.size());
        while (!open.empty()) {
            int most = 0, a = 0, b = 0;
            for (int y = 0; y < frames; y++) {
                for (int x = 0, row = 0; x < columns; x++) {
                    row += changes[y * columns + x];
                    int here = counts[y * columns + x] = row + (y ? counts[(y - 1) * columns + x] : 0);
                    if (here > most) most = here, a = y, b = x;
                }
            }
            if (most < 2) break;
            chosen.push_back({a, b});
            std::erase_if(open, [&](Span const* s) {
                int shift = inside(*s, a, b);
                if (shift < 0 || a + shift > s->first || b + shift < s->last) return false;
                place(*s, static_cast<int>(chosen.size()));
                mark(*s, -1);
                return true;
            });
        }
        for (auto s : open) {
            // Two objects at times that exist already are cheaper than one object and two triggers.
            int one = -1, reach = -1, two = -1;
            for (int n = 0; n < static_cast<int>(chosen.size()); n++) {
                int shift = inside(*s, chosen[n].first, chosen[n].second);
                if (shift >= 0 && chosen[n].first + shift <= s->first && chosen[n].second + shift > reach) one = n, reach = chosen[n].second + shift;
            }
            for (int n = 0; one >= 0 && n < static_cast<int>(chosen.size()); n++) {
                int shift = inside(*s, chosen[n].first, chosen[n].second);
                if (shift >= 0 && chosen[n].first + shift <= reach + 1 && chosen[n].second + shift >= s->last) two = n;
            }
            if (two >= 0) place(*s, one + 1), place(*s, two + 1);
            else {
                chosen.push_back({s->first, s->last});
                place(*s, static_cast<int>(chosen.size()));
            }
        }
        for (auto [a, b] : chosen) {
            std::vector<char> visible(frames);
            for (int n = a; n <= b; n++) visible[n % frames] = 1;
            out.sets.push_back(std::move(visible));
        }
        std::stable_sort(out.rects.begin(), out.rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // What toggling a set costs. `timeline` says which of the different frames is shown at each step.
    int togglesOf(uint64_t visible, std::vector<int> const& timeline) {
        int out = !(visible >> timeline[0] & 1);
        for (size_t f = 0; f < timeline.size(); f++) out += (visible >> timeline[f] & 1) != (visible >> timeline[(f + 1) % timeline.size()] & 1);
        return out;
    }

    // Like shareTimes(), for objects that may be there in any frames.
    void shareScattered(Result& out, std::vector<Span> const& spans, std::vector<int> const& colorOf, std::vector<int> const& timeline) {
        int const frames = static_cast<int>(out.pictures.size());
        uint64_t const whole = frames == 64 ? ~uint64_t(0) : (uint64_t(1) << frames) - 1;
        out.rects.clear();
        std::vector<uint64_t> chosen{whole};
        auto place = [&](Span const& s, size_t set) { out.rects.push_back({s.box.x, s.box.y, s.box.w, s.box.h, colorOf[s.level], s.level, static_cast<int>(set)}); };
        // Many objects have the same needs.
        std::map<std::pair<uint64_t, uint64_t>, std::vector<Span const*>> kinds;
        for (auto const& s : spans) {
            if (s.always(frames)) place(s, 0);
            else kinds[{s.must, s.may}].push_back(&s);
        }
        std::set<uint64_t> wanted;
        for (auto const& [times, list] : kinds) wanted.insert(times.first), wanted.insert(times.second);
        for (int a = 0; a < frames; a++) {
            uint64_t bits = 0;
            for (int n = 0; n + 1 < frames; n++) wanted.insert(bits |= uint64_t(1) << (a + n) % frames);
        }
        auto suits = [](uint64_t set, std::pair<uint64_t, uint64_t> const& times) { return !(times.first & ~set) && !(set & ~times.second); };
        auto worth = [&](uint64_t set) {
            int count = 0;
            for (auto const& [times, list] : kinds) count += suits(set, times) ? static_cast<int>(list.size()) : 0;
            return count * 2 - togglesOf(set, timeline);
        };
        std::priority_queue<std::pair<int, uint64_t>> queue;
        for (uint64_t set : wanted) {
            if (int value = worth(set); value > 0) queue.push({value, set});
        }
        while (!queue.empty() && !kinds.empty()) {
            auto [before, set] = queue.top();
            queue.pop();
            int value = worth(set);  // only gets less
            if (value <= 0) continue;
            if (value < before && !queue.empty() && value < queue.top().first) {
                queue.push({value, set});
                continue;
            }
            for (auto it = kinds.begin(); it != kinds.end();) {
                if (!suits(set, it->first)) {
                    ++it;
                    continue;
                }
                for (auto s : it->second) place(*s, chosen.size());
                it = kinds.erase(it);
            }
            chosen.push_back(set);
        }
        // The rest: several objects at times that exist already, or times of their own.
        for (auto const& [times, list] : kinds) {
            std::vector<size_t> parts;
            uint64_t left = times.first;
            while (left) {
                size_t best = 0;
                int most = 0;
                for (size_t n = 1; n < chosen.size(); n++) {
                    if (chosen[n] & ~times.second) continue;
                    if (int count = std::popcount(chosen[n] & left); count > most) most = count, best = n;
                }
                if (!most) break;
                left &= ~chosen[best];
                parts.push_back(best);
            }
            if (left || (parts.size() - 1) * list.size() > static_cast<size_t>(togglesOf(times.first, timeline))) parts = {chosen.size()}, chosen.push_back(times.first);
            for (auto s : list) {
                for (size_t part : parts) place(*s, part);
            }
        }
        out.sets.clear();
        for (uint64_t set : chosen) {
            out.sets.emplace_back(frames);
            for (int f = 0; f < frames; f++) out.sets.back()[f] = set >> f & 1;
        }
        std::stable_sort(out.rects.begin(), out.rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // One trigger starts everything, one starts the loop, and each frame has one that toggles what changes.
    void countTriggers(Result& out, std::vector<int> const& timeline) {
        size_t const steps = timeline.size();
        out.triggers = static_cast<int>(steps) + 2;
        for (auto const& visible : out.sets) {
            out.triggers += !visible[timeline[0]];
            for (size_t f = 0; f < steps; f++) out.triggers += visible[timeline[f]] != visible[timeline[(f + 1) % steps]];
        }
    }

    // Splits a movie into objects that each stay for as many frames as they fit.
    // The order of the colors is the same in all frames, which is what lets objects stay.
    // How objects may be there: in one stretch of time, or whenever they fit. Which one is cheaper depends on the movie.
    enum class Reuse { Unknown, Stretch, Scattered };

    void composeDifferent(Result& out, std::vector<int> const& timeline, std::vector<int> const& order, bool thorough, Reuse& reuse, Meter meter) {
        int frames = static_cast<int>(out.pictures.size()), w = out.width, h = out.height, count = static_cast<int>(order.size());
        std::vector<int> rank(out.palette.size()), colorOf(count * 2ull);
        for (int n = 0; n < count; n++) rank[order[n]] = n, colorOf[n] = colorOf[n + count] = order[n];
        auto build = [&](std::vector<std::vector<int>> const& levels, bool scattered, Meter part) {
            std::vector<std::vector<Span>> parts(count * 2ull);
            // The work for a color grows with the area it is spread over.
            std::vector<std::array<int, 4>> bounds(count * 2ull, {w, h, -1, -1});
            for (auto const& level : levels) {
                for (int i = 0; i < w * h; i++) {
                    if (level[i] < 0) continue;
                    auto& b = bounds[level[i]];
                    b = {std::min(b[0], i % w), std::min(b[1], i / w), std::max(b[2], i % w), std::max(b[3], i / w)};
                }
            }
            auto weight = [&](int l) { return bounds[l][2] < 0 ? 0. : (bounds[l][2] - bounds[l][0] + 1.) * (bounds[l][3] - bounds[l][1] + 1.); };
            Tally tally{part, 1e-9};
            for (int l = 0; l < count * 2; l++) tally.total += weight(l);
            parallel(count * 2, [&](int l) { parts[l] = coverOverTime(levels, w, l, thorough, scattered, tally, weight(l)); });
            std::vector<Span> spans;
            for (auto const& part : parts) spans.insert(spans.end(), part.begin(), part.end());
            scattered ? shareScattered(out, spans, colorOf, timeline) : shareTimes(out, spans, colorOf);
            countTriggers(out, timeline);
        };
        std::vector<std::vector<int>> levels(frames);
        for (int f = 0; f < frames; f++) {
            for (int p : out.pictures[f]) levels[f].push_back(p < 0 ? -1 : rank[p]);
        }
        // Objects that can come back later need fewer of them. In long movies hardly anything does.
        if (frames > kMostScattered) reuse = Reuse::Stretch;
        auto const first = thorough ? meter.part(0, .4) : meter;
        if (reuse == Reuse::Unknown) {
            build(levels, false, first.part(0, .5));
            auto other = out;
            build(levels, true, first.part(.5, 1));
            reuse = out.rects.size() + out.triggers <= other.rects.size() + other.triggers ? Reuse::Scattered : Reuse::Stretch;
            if (reuse == Reuse::Stretch) out = std::move(other);
        }
        else build(levels, reuse == Reuse::Scattered, first);
        bool const scattered = reuse == Reuse::Scattered;
        if (thorough) {
            auto plain = out;
            parallel(frames, [&](int f) { if (!meter.stopped()) levels[f] = movePatches(out.pictures[f], levels[f], w, h, count); }, meter.part(.4, .5));
            build(levels, scattered, meter.part(.5, 1));
            if (plain.rects.size() + plain.triggers <= out.rects.size() + out.triggers) out = std::move(plain);
        }

        // Only what really overlaps needs an order, which keeps the game's Z order numbers small.
        std::vector<std::vector<int>> top(frames, std::vector<int>(static_cast<size_t>(w) * h));
        auto each = [&](Rect const& r, auto&& action) {
            for (int f = 0; f < frames; f++) {
                if (!out.sets[r.set][f]) continue;
                for (int y = r.y; y < r.y + r.h; y++) {
                    for (int x = r.x; x < r.x + r.w; x++) action(top[f][y * w + x]);
                }
            }
        };
        for (size_t from = 0, to = 0; from < out.rects.size(); from = to) {
            int layer = out.rects[from].layer;
            while (to < out.rects.size() && out.rects[to].layer == layer) to++;
            for (size_t i = from; i < to; i++) {
                int most = 0;
                each(out.rects[i], [&](int& t) { most = std::max(most, t); });
                out.rects[i].layer = most;
            }
            for (size_t i = from; i < to; i++) each(out.rects[i], [&](int& t) { t = std::max(t, out.rects[i].layer + 1); });
        }
        std::stable_sort(out.rects.begin(), out.rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // Many loops go back and forth or rest: a frame that comes again needs no new objects.
    void composeOverTime(Result& out, std::vector<int> const& order, bool thorough, Reuse& reuse, Meter meter) {
        std::vector<int> timeline;
        Result different;
        std::map<std::vector<int>, int> known;
        for (auto const& picture : out.pictures) {
            auto [it, fresh] = known.try_emplace(picture, static_cast<int>(different.pictures.size()));
            if (fresh) different.pictures.push_back(picture);
            timeline.push_back(it->second);
        }
        different.width = out.width, different.height = out.height, different.palette = out.palette;
        composeDifferent(different, timeline, order, thorough, reuse, meter);
        out.rects = std::move(different.rects), out.triggers = different.triggers;
        out.sets.clear();
        for (auto const& set : different.sets) {
            out.sets.emplace_back();
            for (int f : timeline) out.sets.back().push_back(set[f]);
        }
    }

    // One order for all frames, found on a few of them.
    std::vector<int> orderOf(Result const& out, bool thorough) {
        int frames = static_cast<int>(out.pictures.size()), samples = std::min(frames, thorough ? 6 : 3);
        std::vector<int> tall;
        for (int n = 0; n < samples; n++) {
            auto const& picture = out.pictures[n * frames / samples];
            tall.insert(tall.end(), picture.begin(), picture.end());
            tall.insert(tall.end(), out.width, -1);  // nothing may reach from one frame into the next
        }
        int colors = static_cast<int>(out.palette.size());
        auto order = findOrder(tall, out.width, (out.height + 1) * samples, colors, thorough, {});
        for (int c = 0; c < colors; c++) {
            if (std::find(order.begin(), order.end(), c) == order.end()) order.push_back(c);
        }
        return order;
    }

    // Like dropWeak(): takes out what hardly shows and redraws the frames. What is there for longer may cost a little more in total.
    bool dropWeakOverTime(Result& out, std::vector<std::vector<int>> const& targets, std::vector<Lab> const& tones, float least, std::vector<std::vector<char>> const& lines) {
        int frames = static_cast<int>(out.pictures.size()), w = out.width;
        size_t const area = static_cast<size_t>(w) * out.height;
        std::vector<std::vector<int>> top(frames), under(frames);
        std::vector<std::vector<float>> losses(frames);
        parallel(frames, [&](int f) {
            top[f].assign(area, -1), under[f].assign(area, -1), losses[f].resize(out.rects.size());
            for (int n = 0; n < static_cast<int>(out.rects.size()); n++) {
                auto const& r = out.rects[n];
                if (!out.sets[r.set][f]) continue;
                for (int y = r.y; y < r.y + r.h; y++) {
                    for (int i = y * w + r.x; i < y * w + r.x + r.w; i++) under[f][i] = top[f][i], top[f][i] = n;
                }
            }
            for (size_t i = 0; i < area; i++) {
                int n = top[f][i];
                if (n < 0) continue;
                if (under[f][i] < 0) losses[f][n] += 1000.f;
                else if (int next = out.rects[under[f][i]].color, own = out.rects[n].color; next != own) {
                    if (!lines.empty() && lines[f][i] && own == targets[f][i]) losses[f][n] += 1000.f;
                    losses[f][n] += apart(tones[next], tones[targets[f][i]]) - apart(tones[own], tones[targets[f][i]]);
                }
            }
        });
        std::vector<std::pair<float, int>> weak;
        for (int n = 0; n < static_cast<int>(out.rects.size()); n++) {
            float loss = 0, stay = 0;
            for (int f = 0; f < frames; f++) loss += losses[f][n], stay += out.sets[out.rects[n].set][f];
            loss /= (1 + stay) / 2;
            if (loss < least) weak.push_back({loss, n});
        }
        std::sort(weak.begin(), weak.end());
        std::vector<char> gone(out.rects.size()), kept(out.rects.size());
        for (auto [loss, n] : weak) {
            if (kept[n]) continue;
            gone[n] = 1;
            auto const& r = out.rects[n];
            for (int f = 0; f < frames; f++) {
                if (!out.sets[r.set][f]) continue;
                for (int y = r.y; y < r.y + r.h; y++) {
                    for (int i = y * w + r.x; i < y * w + r.x + r.w; i++) {
                        // What it covered shows now, and what covered it would show something unknown.
                        if (top[f][i] == n) { if (under[f][i] >= 0) kept[under[f][i]] = 1; }
                        else if (under[f][i] == n) kept[top[f][i]] = 1;
                    }
                }
            }
        }
        if (weak.empty()) return false;
        std::vector<Rect> rest;
        for (size_t n = 0; n < gone.size(); n++) {
            if (!gone[n]) rest.push_back(out.rects[n]);
        }
        out.rects = std::move(rest);
        parallel(frames, [&](int f) { out.pictures[f] = draw(out, f); });
        return true;
    }

    // Frames that are the same become one longer frame.
    void joinFrames(Result& out, std::vector<std::vector<int>>& targets, std::vector<std::vector<char>>& lines) {
        for (size_t f = 1; f < out.pictures.size();) {
            if (out.pictures[f] != out.pictures[f - 1]) {
                f++;
                continue;
            }
            out.delays[f - 1] += out.delays[f];
            out.pictures.erase(out.pictures.begin() + f);
            out.delays.erase(out.delays.begin() + f);
            targets.erase(targets.begin() + f);
            if (!lines.empty()) lines.erase(lines.begin() + f);
        }
    }

    Result attemptMovie(std::vector<Image> const& images, std::vector<int> const& delays, int detail, Options const& options, bool thorough, Meter meter) {
        Result out;
        std::vector<std::vector<Lab>> originals;
        if (!quantize(images, detail, options, out, originals)) return out;
        meter.set(.05);
        out.delays = delays;
        std::vector<Lab> tones;
        for (auto const& c : out.palette) tones.push_back(toLab(c));
        // Even at 0 a little smoothing over time is needed, or the noise of GIF colors moves in every frame.
        auto targets = out.pictures;
        std::vector<std::vector<char>> lines;
        if (options.pixelArt && options.simplify > 0) lines = linesIn(targets, out.width, out.height, tones);
        if (!options.pixelArt || options.simplify > 0) smooth(out.pictures, out.width, out.height, tones, originals, options.simplify * 0.006f, 0.01f + options.simplify * 0.012f, lines);
        if (options.simplify > 0) {
            auto shared = common(out.pictures, 0, static_cast<int>(out.pictures.size()));
            for (size_t f = 0; f < out.pictures.size(); f++) ignoreSmallChanges(out.pictures[f], shared, out.width, out.height, tones, options.simplify * 0.04f, lines.empty() ? std::vector<char>{} : lines[f]);
        }
        joinFrames(out, targets, lines);
        meter.set(.1);
        auto stop = [&] {
            if (meter.stopped()) out.error = "Stopped.";
            return meter.stopped();
        };
        if (stop()) return out;
        auto order = orderOf(out, thorough);
        // With every pixel exact, whatever comes back is the very same again.
        auto reuse = options.pixelArt && options.simplify == 0 ? Reuse::Scattered : Reuse::Unknown;
        meter.set(.2);
        // Fewer details also make the rest easier to pack, which reveals more to drop.
        for (int round = 0; options.simplify > 0 && round < (thorough ? 3 : 1); round++) {
            composeOverTime(out, order, false, reuse, thorough ? meter.part(.2 + round * .1, .3 + round * .1) : meter.part(.2, .6));
            if (stop()) return out;
            if (!dropWeakOverTime(out, targets, tones, options.simplify * 0.04f, lines)) break;
            joinFrames(out, targets, lines);
        }
        composeOverTime(out, order, thorough, reuse, meter.part(thorough ? .5 : .6, 1));
        if (stop()) return out;
        out.pixels = out.pictures[0];
        finish(out, options);
        return out;
    }

    // Many GIFs are cut a little wrong: everything moves at a steady pace, but a frame or two is there twice, so the motion
    // gets stuck once in every loop. Takes out these copies. Anything that also rests elsewhere pauses on purpose.
    void smoothLoop(std::vector<Image>& frames, std::vector<int>& delays) {
        int const count = static_cast<int>(frames.size());
        if (count < 8 || std::any_of(delays.begin(), delays.end(), [&](int d) { return d != delays[0]; })) return;
        for (auto const& image : frames) {
            if (image.rgba.size() != frames[0].rgba.size()) return;
        }
        std::vector<float> change(count);  // to the next frame, the last one goes on with the first
        parallel(count, [&](int f) {
            auto const &a = frames[f].rgba, &b = frames[(f + 1) % count].rgba;
            double sum = 0;
            for (size_t i = 0; i < a.size(); i++) sum += std::abs(a[i] - b[i]);
            change[f] = static_cast<float>(sum / a.size());
        });
        auto sorted = change;
        std::sort(sorted.begin(), sorted.end());
        float const usual = sorted[count / 2];
        std::vector<int> copies;
        for (int f = 0; f < count; f++) {
            if (change[f] < usual * .02f) copies.push_back((f + 1) % count);
            else if (change[f] < usual * .25f) return;
        }
        if (copies.empty() || copies.size() > 2) return;
        if (copies.size() == 2 && (copies[0] + 1) % count != copies[1] && (copies[1] + 1) % count != copies[0]) return;
        // The first frame stays, it is the one to see in the editor.
        for (int& f : copies) {
            if (f == 0) f = count - 1;
        }
        std::sort(copies.rbegin(), copies.rend());
        if (copies.size() == 2 && copies[0] == copies[1]) copies[1]--;
        for (int f : copies) frames.erase(frames.begin() + f), delays.erase(delays.begin() + f);
    }

    // Which frames to show, and for how long, when `most` of them are spread evenly over the length of the movie.
    std::vector<std::pair<int, int>> spread(std::vector<int> const& delays, int most) {
        int total = std::accumulate(delays.begin(), delays.end(), 0);
        std::vector<std::pair<int, int>> out;
        size_t f = 0;
        int end = delays[0];
        for (int n = 0; n < most; n++) {
            int from = static_cast<int>(static_cast<int64_t>(total) * n / most), to = static_cast<int>(static_cast<int64_t>(total) * (n + 1) / most);
            while (end <= from && f + 1 < delays.size()) end += delays[++f];
            if (!out.empty() && out.back().first == static_cast<int>(f)) out.back().second += to - from;
            else out.push_back({static_cast<int>(f), to - from});
        }
        return out;
    }

    // How many frames are enough for pixel art below the best quality. All of them if little moves, and never less than five a second.
    int framesFor(std::vector<Image> const& frames, std::vector<int> const& delays, float quality) {
        constexpr size_t kMuch = 30000;  // changed pixels in one loop
        constexpr int kSlowest = 200;
        int const count = static_cast<int>(frames.size());
        int const every = quality >= 7.5f ? 1 : quality >= 2.5f ? 2 : 3;
        if (count < 6 || every == 1) return count;
        std::atomic<size_t> changed = 0;
        parallel(count, [&](int f) {
            auto const &a = frames[f], &b = frames[(f + 1) % count];
            size_t sum = 0;
            for (size_t i = 0; i < std::min(a.rgba.size(), b.rgba.size()); i += 4) sum += !std::equal(&a.rgba[i], &a.rgba[i] + 4, &b.rgba[i]);
            changed += sum;
        });
        if (changed < kMuch) return count;
        std::vector<int> same(count);  // the first one that looks like it
        for (int f = 0; f < count; f++) {
            while (same[f] < f && frames[same[f]].rgba != frames[f].rgba) same[f]++;
        }
        // Around that number, one that meets the same pictures again when the movie repeats itself needs fewer objects.
        int const total = std::accumulate(delays.begin(), delays.end(), 0);
        int const wanted = std::max((count + every - 1) / every, (total + kSlowest - 1) / kSlowest);
        if (wanted >= count) return count;
        int best = wanted;
        double least = 1e9;
        for (int most = wanted; most <= std::min(count - 1, wanted + std::max(1, wanted / 5)); most++) {
            auto shown = spread(delays, most);
            std::set<int> different;
            int shortest = total, longest = 0;
            for (auto [f, time] : shown) different.insert(same[f]);
            for (size_t n = 0; n < shown.size(); n++) {
                int step = (shown[(n + 1) % shown.size()].first - shown[n].first + count) % count;
                shortest = std::min(shortest, step), longest = std::max(longest, step);
            }
            double cost = static_cast<double>(different.size()) + (longest > shortest ? 2 : 0);  // uneven steps stutter
            if (cost < least) least = cost, best = most;
        }
        return best;
    }

    // Keeps the length of the movie and spreads the frames evenly over it.
    void limitFrames(std::vector<Image>& frames, std::vector<int>& delays, int most) {
        for (size_t f = 1; f < frames.size();) {
            if (frames[f].rgba != frames[f - 1].rgba) {
                f++;
                continue;
            }
            delays[f - 1] += delays[f];
            frames.erase(frames.begin() + f);
            delays.erase(delays.begin() + f);
        }
        if (static_cast<int>(frames.size()) <= most) return;
        std::vector<Image> kept;
        std::vector<int> times;
        for (auto [f, time] : spread(delays, most)) kept.push_back(frames[f]), times.push_back(time);
        frames = std::move(kept);
        delays = std::move(times);
    }

    void cut(std::vector<Image>& frames, Area area) {
        for (auto& image : frames) {
            int x = std::clamp(area.x, 0, image.width - 1), y = std::clamp(area.y, 0, image.height - 1);
            Image part{std::clamp(area.x + area.w - x, 1, image.width - x), std::clamp(area.y + area.h - y, 1, image.height - y), {}};
            for (int n = 0; n < part.height; n++) {
                auto row = image.rgba.begin() + (static_cast<ptrdiff_t>(y + n) * image.width + x) * 4;
                part.rgba.insert(part.rgba.end(), row, row + static_cast<ptrdiff_t>(part.width) * 4);
            }
            image = std::move(part);
        }
    }

    // Cuts away what is transparent in all frames, so no detail is wasted on it.
    void crop(std::vector<Image>& frames) {
        int w = frames[0].width, h = frames[0].height, x1 = w, y1 = h, x2 = -1, y2 = -1;
        for (auto const& image : frames) {
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    if (image.rgba[(static_cast<size_t>(y) * w + x) * 4 + 3] < 128) continue;
                    x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
                }
            }
        }
        if (x2 < 0 || (!x1 && !y1 && x2 == w - 1 && y2 == h - 1)) return;
        for (auto& image : frames) {
            Image part{x2 - x1 + 1, y2 - y1 + 1, {}};
            for (int y = y1; y <= y2; y++) {
                auto row = image.rgba.begin() + (static_cast<size_t>(y) * w + x1) * 4;
                part.rgba.insert(part.rgba.end(), row, row + part.width * 4);
            }
            image = std::move(part);
        }
    }

    Image enlargedBack(Image const& image, int scale) {
        Image native{image.width / scale, image.height / scale, {}};
        for (int y = 0; y < native.height; y++) {
            for (int x = 0; x < native.width; x++) {
                auto p = &image.rgba[(static_cast<size_t>(y) * scale * image.width + x * scale) * 4];
                native.rgba.insert(native.rgba.end(), p, p + 4);
            }
        }
        return native;
    }
}

Image shrink(Image const& image, int longest) {
    double ratio = static_cast<double>(longest) / std::max(image.width, image.height);
    if (ratio >= 1) return image;
    return resample(image, std::max(1, static_cast<int>(image.width * ratio)), std::max(1, static_cast<int>(image.height * ratio)));
}

Result convert(Animation const& source, Options const& wanted, std::atomic<float>* progress) {
    Meter bar{progress};
    bar.set(0);
    Result failed;
    if (source.frames.empty() || source.frames[0].empty()) {
        failed.error = "The image is empty.";
        return failed;
    }
    auto options = wanted;
    options.detail = std::clamp(options.detail, 4, source.frames.size() > 1 ? kMostMoviePixels : kMostPixels);
    options.colors = std::clamp(options.colors, 1, kMostColors);
    if (options.maxObjects < 1) options.maxObjects = std::numeric_limits<int>::max();
    if (options.maxFrames < 1) options.maxFrames = std::numeric_limits<int>::max();

    std::vector<Image> images;
    float pixelSize = 0;
    if (options.pixelArt) {
        // The part alone tells best. If there is too little in it, the whole picture helps.
        auto grid = findGrid(source, options.part, options.pixelSize);
        if (grid.size <= 0 && !options.part.empty()) grid = findGrid(source);
        // Whoever turns this on for a small picture without a visible grid most likely has art where every pixel is one.
        if (auto const& size = source.frames[0]; grid.size <= 0 && options.pixelSize <= 0 && std::max(size.width, size.height) <= 256) grid.size = 1;
        if (grid.size <= 0) {
            failed.error = "No pixel grid found. Set the pixel size in Advanced.";
            return failed;
        }
        auto const area = options.part.empty() ? Area{0, 0, source.frames[0].width, source.frames[0].height} : options.part;
        if (std::max(area.w, area.h) / grid.size > (source.frames.size() > 1 ? kMostMovieArt : kMostPixels)) {
            failed.error = "Too many pixels. Select a smaller part.";
            return failed;
        }
        images = readCells(source, options.part, grid);
        pixelSize = grid.size;
        float const lower = 10 - std::clamp(options.quality, 0.f, 10.f);
        options.simplify = static_cast<int>(std::ceil(lower * 1.2f - .01f));
        options.detail = kMostPixels, options.colors = kMostColors, options.autoLevel = kManual, options.slopes = false;
    }
    else {
        images = source.frames;
        if (!options.part.empty()) cut(images, options.part);
    }
    auto delays = source.delays;
    delays.resize(images.size(), 100);
    smoothLoop(images, delays);
    limitFrames(images, delays, options.maxFrames);
    int scale = 0;
    for (auto const& image : images) scale = options.pixelArt ? 1 : std::gcd(scale, pixelArtScale(image));
    if (scale > 1) {
        for (auto& image : images) image = enlargedBack(image, scale);
    }
    if (options.pixelArt) {
        if (options.removeBackground) clearCells(images, source, options.clearGaps);
        if (options.quality < 10) joinColors(images, (10 - std::max(options.quality, 0.f)) * .011f);
    }
    else if (options.removeBackground) cutFrames(images), removeBackground(images, options.clearGaps, scale <= 1);
    crop(images);
    // Decisions are made on the busiest of a few frames. The first one may be empty or fading in.
    int busiest = 0;
    size_t most = 0;
    for (size_t n = 0; n < std::min<size_t>(images.size(), 6); n++) {
        auto f = n * images.size() / std::min<size_t>(images.size(), 6);
        auto const& p = images[f].rgba;
        size_t edges = 0;
        for (size_t i = 4; i < p.size(); i += 4) edges += p[i + 3] >= 128 && std::abs(p[i] - p[i - 4]) + std::abs(p[i + 1] - p[i - 3]) + std::abs(p[i + 2] - p[i - 2]) > 48;
        if (edges > most) most = edges, busiest = static_cast<int>(f);
    }
    // The high levels are for clarity: more pixels are allowed, small text counts, and all edges stay exact.
    bool still = images.size() == 1, sharp = still && options.autoLevel > 6.5f;
    if (still && options.autoLevel >= 8) options.slopes = false;
    Reference reference(images[busiest], sharp ? kMostPixels : 400);
    reference.movie = !still;
    // A staircase is what pixel art should look like. In animations, objects that stay are worth more than slopes.
    options.slopes = options.slopes && images.size() == 1 && scale <= 1 && std::max(images[0].width, images[0].height) > 64;
    // Every object has its own hue, saturation and brightness, so more colors only cost the extra objects.
    auto enoughColors = [&](int least) {
        float level = options.autoLevel;
        int cap = still ? level >= 8 ? 128 : level > 6.5f ? 96 : 32 : level >= 8 ? 96 : level > 6.5f ? 64 : 32;
        return colorsNeeded(images, least, cap, level >= 8 ? .02f : level > 6.5f ? .03f : .055f);
    };
    if (options.autoLevel > kManual) {
        if (sharp) options.colors = enoughColors(16);
        auto single = options;
        single.maxObjects = std::max(20, static_cast<int>(options.maxObjects / (1 + 0.15 * (images.size() - 1))));
        choose(images[busiest], single, reference, std::sqrt(static_cast<double>(images.size())), images.size() > 1 ? bar.part(.04, .3) : bar.part(.02, options.slopes ? .55 : .9));
        options.detail = single.detail, options.colors = single.colors, options.simplify = single.simplify;
        if (bar.stopped()) {
            failed.error = "Stopped.";
            return failed;
        }
    }

    if (!sharp && options.autoLevel >= 4) options.colors = enoughColors(options.colors);

    // How often it takes to meet a limit is not known before, so every try then gets a part of what is left of the bar.
    Meter stage;
    auto next = [&](double share) {
        float now = progress ? progress->load() : 0;
        stage = {progress, now, now + (1 - now) * static_cast<float>(share)};
    };
    auto make = [&](int detail, bool thorough) {
        return images.size() > 1 ? attemptMovie(images, delays, detail, options, thorough, stage) : attempt(images[0], detail, options, thorough, stage);
    };
    auto fits = [&](Result const& r, double slack) { return static_cast<double>(r.rects.size() + r.triggers) <= options.maxObjects * slack; };
    int full = std::min(options.detail, std::max(images[0].width, images[0].height)), detail = full;
    // Fewer frames are only worth it if the whole animation turns out heavy.
    if (options.pixelArt && wanted.maxFrames < 1 && !still) {
        constexpr size_t kHeavy = 10000;
        if (int enough = framesFor(images, delays, options.quality); enough < static_cast<int>(images.size())) {
            next(.35);
            auto all = make(detail, false);
            if (all.error.empty() && all.rects.size() + all.triggers > kHeavy) limitFrames(images, delays, enough);
        }
    }
    // Pixel art without a limit has only one possible size, so there is nothing to try first.
    bool const settled = images.size() == 1 || (options.pixelArt && options.maxObjects == std::numeric_limits<int>::max());
    next(!settled || options.maxObjects < std::numeric_limits<int>::max() ? .3 : 1);
    auto result = make(detail, settled);
    // The size was chosen by looking at one frame. If the whole movie turns out far more expensive, a smaller one is the better deal.
    double const fair = 1000 * std::pow(1.6, std::clamp(options.autoLevel, -3.f, 10.f) - 1);
    while (!still && options.autoLevel > kManual && result.error.empty() && detail > 80 && result.rects.size() > fair) {
        detail = full = std::max(80, static_cast<int>(detail * std::clamp(std::sqrt(fair / result.rects.size()), .6, .9)));
        next(.3);
        result = make(detail, false);
    }
    if (result.error.empty() && fits(result, 1.06) && !settled) next(1), result = make(detail, true);
    while (result.error.empty() && !fits(result, 1)) {
        // Find the most detail that fits with quick tries, then do that one properly.
        // Quick tries need a few percent more objects than the proper one.
        int low = 1, high = full;
        detail = std::clamp(static_cast<int>(full * std::sqrt(static_cast<double>(options.maxObjects) / (result.rects.size() + result.triggers))), 1, std::max(1, full - 1));
        for (int tries = 0; tries < (images.size() > 1 ? 5 : 7) && high - low > std::max(1, high / 30); tries++) {
            next(.15);
            (fits(make(detail, false), 1.06) ? low : high) = detail;
            detail = (low + high) / 2;
        }
        detail = low;
        // A blurry smudge at full speed is worse than a clear picture with fewer frames.
        if (images.size() > 8 && detail < std::min(full, 40)) {
            limitFrames(images, delays, std::max(8, static_cast<int>(images.size() * 2 / 3)));
            next(.15);
            result = make(full, false);
            detail = full;
            if (fits(result, 1)) next(.9), result = make(full, true);
            continue;
        }
        next(.7);
        result = make(detail, true);
        while (result.error.empty() && !fits(result, 1) && detail > 1) {
            detail = std::max(1, std::min(detail - 1, static_cast<int>(detail * 0.98)));
            next(.5);
            result = make(detail, true);
        }
        break;
    }
    bar.set(1);
    result.reduced = detail < full;
    result.pixelSize = pixelSize;
    if (result.error.empty()) {
        result.difference = 0;
        int total = std::max(1, std::accumulate(delays.begin(), delays.end(), 0)), samples = images.size() > 1 ? 6 : 1;
        auto at = [](std::vector<int> const& times, int time) {
            size_t f = 0;
            for (; f + 1 < times.size() && time >= times[f]; f++) time -= times[f];
            return f;
        };
        for (int n = 0; n < samples; n++) {
            int time = static_cast<int>((n + 0.5) * total / samples);
            result.difference += Reference(images[at(delays, time)], sharp ? kMostPixels : 400).error(result, result.pictures[at(result.delays, time)]) / samples;
        }
        // A tenth of a block for each pixel, within reason.
        result.blocks = std::clamp(static_cast<int>(std::lround(result.detail / 10.0)), 3, 30);
    }
    return result;
}

bool gapsInside(Animation const& source) {
    if (source.frames.size() != 1) return true;
    // Logos are a few flat colors. Drawings and photos have shades.
    auto const& p = source.frames[0].rgba;
    std::map<int, size_t> bins;
    size_t all = 0;
    for (size_t i = 0; i < p.size(); i += 4 * 7) {
        if (p[i + 3] >= 128) bins[(p[i] >> 3) << 10 | (p[i + 1] >> 3) << 5 | p[i + 2] >> 3]++, all++;
    }
    std::vector<size_t> counts;
    for (auto const& [key, n] : bins) counts.push_back(n);
    std::sort(counts.rbegin(), counts.rend());
    size_t flat = 0;
    for (size_t n = 0; n < std::min<size_t>(6, counts.size()); n++) flat += counts[n];
    return flat < all * .85;
}

bool flatBackground(Animation const& source) {
    size_t frames = source.frames.size(), samples = std::min<size_t>(frames, 5);
    std::vector<Lab> border;
    size_t clear = 0;
    for (size_t n = 0; n < samples; n++) {
        auto const& image = source.frames[n * frames / samples];
        auto add = [&](int x, int y) {
            auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
            if (p[3] < 128) clear++;
            else border.push_back(toLab({p[0], p[1], p[2]}));
        };
        for (int x = 0; x < image.width; x++) add(x, 0), add(x, image.height - 1);
        for (int y = 0; y < image.height; y++) add(0, y), add(image.width - 1, y);
    }
    if (border.size() < clear * 4 || border.empty()) return false;  // transparent already
    // The color most of the border is close to, looked for among a few of its pixels.
    size_t best = 0;
    Lab plain;
    for (size_t n = 0; n < 24; n++) {
        auto const& color = border[n * border.size() / 24];
        size_t count = std::count_if(border.begin(), border.end(), [&](Lab const& other) { return distance(color, other) < kBackground * kBackground; });
        if (count > best) best = count, plain = color;
    }
    if (best < border.size() * 0.8) return false;
    // Something has to be left in the end.
    size_t other = 0, all = 0;
    for (size_t n = 0; n < samples; n++) {
        auto const& p = source.frames[n * frames / samples].rgba;
        for (size_t i = 0; i < p.size(); i += 4, all++) other += p[i + 3] >= 128 && distance(toLab({p[i], p[i + 1], p[i + 2]}), plain) > kFringe * kFringe;
    }
    return other * 200 > all;
}

std::vector<int> draw(Result const& result, int frame) {
    std::vector<int> out(static_cast<size_t>(result.width) * result.height, -1);
    auto rects = result.rects;
    std::stable_sort(rects.begin(), rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    for (auto const& r : rects) {
        if (!result.sets.empty() && !result.sets[r.set][frame]) continue;
        eachPixel(r, [&](int x, int y) { out[static_cast<size_t>(y) * result.width + x] = r.color; });
    }
    return out;
}
}
