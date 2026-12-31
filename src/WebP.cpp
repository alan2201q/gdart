#include "WebP.hpp"
#include "Video.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

// Still WebP images. Lossy ones are a single VP8 frame, which the WebM decoder reads. The lossless kind (VP8L) is read here.
namespace pix {
namespace {
    using Pixels = std::vector<uint32_t>;  // alpha, red, green, blue from the top byte down

    // Past the end it only gives zeros and says so.
    struct Bits {
        uint8_t const* data;
        size_t size, at = 0;  // in bits
        bool broken = false;

        uint32_t read(int count) {
            uint32_t out = 0;
            for (int n = 0; n < count; n++, at++) {
                if (at / 8 >= size) return broken = true, 0;
                out |= static_cast<uint32_t>(data[at / 8] >> (at % 8) & 1) << n;
            }
            return out;
        }
    };

    struct Code {
        std::array<int, 16> count{};
        std::vector<int> symbols;  // shortest code first
        int only = -1;             // a single symbol takes no bits at all

        bool build(std::vector<int> const& lengths) {
            int used = 0, left = 1;
            for (size_t n = 0; n < lengths.size(); n++) {
                if (lengths[n]) count[lengths[n]]++, used++, only = static_cast<int>(n);
            }
            if (used <= 1) return only = std::max(only, 0), true;
            only = -1;
            for (int length = 1; length < 16; length++) {
                left = left * 2 - count[length];
                if (left < 0) return false;
                for (size_t n = 0; n < lengths.size(); n++) {
                    if (lengths[n] == length) symbols.push_back(static_cast<int>(n));
                }
            }
            return left == 0;
        }
        int read(Bits& bits) const {
            if (only >= 0) return only;
            int code = 0, first = 0, index = 0;
            for (int length = 1; length < 16; length++) {
                code |= static_cast<int>(bits.read(1));
                if (code - first < count[length]) return symbols[index + code - first];
                index += count[length], first = (first + count[length]) << 1, code <<= 1;
            }
            bits.broken = true;
            return 0;
        }
    };

    bool readCode(Bits& bits, int alphabet, Code& code) {
        std::vector<int> lengths(alphabet);
        if (bits.read(1)) {
            int two = bits.read(1), wide = bits.read(1), first = bits.read(wide ? 8 : 1), second = two ? bits.read(8) : first;
            if (first >= alphabet || second >= alphabet) return false;
            lengths[first] = lengths[second] = 1;
            return code.build(lengths);
        }
        constexpr int order[] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        std::vector<int> codeLengths(19);
        int const given = bits.read(4) + 4;
        for (int n = 0; n < given; n++) codeLengths[order[n]] = bits.read(3);
        Code inner;
        if (!inner.build(codeLengths)) return false;
        int most = alphabet;
        if (bits.read(1)) {
            int width = 2 + 2 * bits.read(3);
            most = 2 + bits.read(width);
        }
        int before = 8;
        for (int n = 0; n < alphabet && most-- > 0 && !bits.broken;) {
            int symbol = inner.read(bits), value = 0, times = 1;
            if (symbol < 16) {
                value = symbol;
                if (value) before = value;
            }
            else if (symbol == 16) value = before, times = 3 + bits.read(2);
            else times = symbol == 17 ? 3 + bits.read(3) : 11 + bits.read(7);
            if (n + times > alphabet) return false;
            while (times--) lengths[n++] = value;
        }
        return !bits.broken && code.build(lengths);
    }

    // Lengths and distances: a class and then the exact bits.
    int64_t readAmount(Bits& bits, int symbol) {
        if (symbol < 4) return symbol + 1;
        int extra = (symbol - 2) >> 1;
        return (static_cast<int64_t>(2 + (symbol & 1)) << extra) + bits.read(extra) + 1;
    }

    // The first 120 distances mean pixels close by, row in the high half and 8 - column in the low half.
    constexpr uint8_t kNear[120] = {
        0x18, 0x07, 0x17, 0x19, 0x28, 0x06, 0x27, 0x29, 0x16, 0x1a, 0x26, 0x2a, 0x38, 0x05, 0x37, 0x39, 0x15, 0x1b, 0x36, 0x3a, 0x25, 0x2b, 0x48, 0x04,
        0x47, 0x49, 0x14, 0x1c, 0x35, 0x3b, 0x46, 0x4a, 0x24, 0x2c, 0x58, 0x45, 0x4b, 0x34, 0x3c, 0x03, 0x57, 0x59, 0x13, 0x1d, 0x56, 0x5a, 0x23, 0x2d,
        0x44, 0x4c, 0x55, 0x5b, 0x33, 0x3d, 0x68, 0x02, 0x67, 0x69, 0x12, 0x1e, 0x66, 0x6a, 0x22, 0x2e, 0x54, 0x5c, 0x43, 0x4d, 0x65, 0x6b, 0x32, 0x3e,
        0x78, 0x01, 0x77, 0x79, 0x53, 0x5d, 0x11, 0x1f, 0x64, 0x6c, 0x42, 0x4e, 0x76, 0x7a, 0x21, 0x2f, 0x75, 0x7b, 0x31, 0x3f, 0x63, 0x6d, 0x52, 0x5e,
        0x00, 0x74, 0x7c, 0x41, 0x4f, 0x10, 0x20, 0x62, 0x6e, 0x30, 0x73, 0x7d, 0x51, 0x5f, 0x40, 0x72, 0x7e, 0x61, 0x6f, 0x50, 0x71, 0x7f, 0x60, 0x70,
    };

    int part(int size, int bits) { return (size + (1 << bits) - 1) >> bits; }

    uint32_t add(uint32_t a, uint32_t b) {
        return (((a & 0xff00ff00) + (b & 0xff00ff00)) & 0xff00ff00) | (((a & 0x00ff00ff) + (b & 0x00ff00ff)) & 0x00ff00ff);
    }

    // The packed colors, before any transform is undone. `whole`: the picture itself may use different codes in different places.
    bool readPixels(Bits& bits, int width, int height, bool whole, Pixels& out) {
        int cacheBits = bits.read(1) ? bits.read(4) : 0;
        if (cacheBits > 11) return false;
        Pixels cache(cacheBits ? size_t(1) << cacheBits : 0), places;
        int placeBits = 0, groups = 1;
        if (whole && bits.read(1)) {
            placeBits = bits.read(3) + 2;
            if (!readPixels(bits, part(width, placeBits), part(height, placeBits), false, places)) return false;
            for (auto& p : places) p = p >> 8 & 0xffff, groups = std::max(groups, static_cast<int>(p) + 1);
        }
        std::vector<std::array<Code, 5>> codes;
        for (int g = 0; g < groups; g++) {
            codes.emplace_back();
            int const alphabets[] = {256 + 24 + static_cast<int>(cache.size()), 256, 256, 256, 40};
            for (int n = 0; n < 5; n++) {
                if (bits.broken || !readCode(bits, alphabets[n], codes.back()[n])) return false;
            }
        }
        size_t const total = static_cast<size_t>(width) * height;
        out.clear();
        out.reserve(total);
        auto put = [&](uint32_t color) {
            out.push_back(color);
            if (cacheBits) cache[(0x1e35a7bdu * color) >> (32 - cacheBits)] = color;
        };
        while (out.size() < total) {
            if (bits.broken) return false;
            int x = static_cast<int>(out.size() % width), y = static_cast<int>(out.size() / width);
            auto const& code = codes[places.empty() ? 0 : places[static_cast<size_t>(y >> placeBits) * part(width, placeBits) + (x >> placeBits)]];
            int symbol = code[0].read(bits);
            if (symbol < 256) {
                uint32_t red = code[1].read(bits), blue = code[2].read(bits), alpha = code[3].read(bits);
                put(alpha << 24 | red << 16 | static_cast<uint32_t>(symbol) << 8 | blue);
            }
            else if (symbol < 256 + 24) {
                int64_t length = readAmount(bits, symbol - 256), back = readAmount(bits, code[4].read(bits));
                if (back > 120) back -= 120;
                else back = std::max<int64_t>(1, static_cast<int64_t>(kNear[back - 1] >> 4) * width + 8 - (kNear[back - 1] & 15));
                if (back > static_cast<int64_t>(out.size()) || length > static_cast<int64_t>(total - out.size())) return false;
                while (length--) put(out[out.size() - static_cast<size_t>(back)]);
            }
            else put(cache[symbol - 256 - 24]);
        }
        return true;
    }

    uint32_t predict(int mode, uint32_t left, uint32_t top, uint32_t topRight, uint32_t topLeft) {
        auto average = [](uint32_t a, uint32_t b) { return (((a ^ b) & 0xfefefefe) >> 1) + (a & b); };
        auto each = [](auto&& action) {
            uint32_t out = 0;
            for (int s = 0; s < 32; s += 8) out |= static_cast<uint32_t>(std::clamp(action(s), 0, 255)) << s;
            return out;
        };
        auto at = [](uint32_t c, int s) { return static_cast<int>(c >> s & 255); };
        switch (mode) {
            case 1: return left;
            case 2: return top;
            case 3: return topRight;
            case 4: return topLeft;
            case 5: return average(average(left, topRight), top);
            case 6: return average(left, topLeft);
            case 7: return average(left, top);
            case 8: return average(topLeft, top);
            case 9: return average(top, topRight);
            case 10: return average(average(left, topLeft), average(top, topRight));
            case 11: {
                int toLeft = 0, toTop = 0;
                for (int s = 0; s < 32; s += 8) toLeft += std::abs(at(top, s) - at(topLeft, s)), toTop += std::abs(at(left, s) - at(topLeft, s));
                return toLeft < toTop ? left : top;
            }
            case 12: return each([&](int s) { return at(left, s) + at(top, s) - at(topLeft, s); });
            case 13: {
                auto middle = average(left, top);
                return each([&](int s) { return at(middle, s) + (at(middle, s) - at(topLeft, s)) / 2; });
            }
        }
        return 0xff000000;
    }

    bool readLossless(Bits& bits, int width, int height, Pixels& out) {
        struct Step {
            int type, bits, width;
            Pixels data;
        };
        std::vector<Step> steps;
        int packed = width;  // several pixels can share one while there are few colors
        while (bits.read(1)) {
            Step step{static_cast<int>(bits.read(2)), 0, packed, {}};
            for (auto const& other : steps) {
                if (other.type == step.type) return false;
            }
            if (step.type < 2) {
                step.bits = bits.read(3) + 2;
                if (!readPixels(bits, part(packed, step.bits), part(height, step.bits), false, step.data)) return false;
            }
            else if (step.type == 3) {
                int colors = bits.read(8) + 1;
                if (!readPixels(bits, colors, 1, false, step.data)) return false;
                for (int n = 1; n < colors; n++) step.data[n] = add(step.data[n], step.data[n - 1]);
                step.bits = colors <= 2 ? 3 : colors <= 4 ? 2 : colors <= 16 ? 1 : 0;
                packed = part(packed, step.bits);
            }
            steps.push_back(std::move(step));
        }
        if (!readPixels(bits, packed, height, true, out)) return false;
        for (; !steps.empty(); steps.pop_back()) {
            auto const& step = steps.back();
            int const w = step.width;
            if (step.type == 3) {
                Pixels full(static_cast<size_t>(w) * height);
                int const each = 8 >> step.bits, across = part(w, step.bits);
                for (int y = 0; y < height; y++) {
                    for (int x = 0; x < w; x++) {
                        uint32_t green = out[static_cast<size_t>(y) * across + (x >> step.bits)] >> 8 & 255;
                        uint32_t index = green >> ((x & ((1 << step.bits) - 1)) * each) & ((1u << each) - 1);
                        full[static_cast<size_t>(y) * w + x] = index < step.data.size() ? step.data[index] : 0;
                    }
                }
                out = std::move(full);
                continue;
            }
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < w; x++) {
                    size_t i = static_cast<size_t>(y) * w + x;
                    auto& c = out[i];
                    if (step.type == 2) {
                        uint32_t green = c >> 8 & 255;
                        c = add(c, green << 16 | green);
                        continue;
                    }
                    uint32_t how = step.data[static_cast<size_t>(y >> step.bits) * part(w, step.bits) + (x >> step.bits)];
                    if (step.type == 0) {
                        uint32_t guess = !i ? 0xff000000 : !y ? out[i - 1] : !x ? out[i - w] : predict(how >> 8 & 15, out[i - 1], out[i - w], out[i - w + 1], out[i - w - 1]);
                        c = add(c, guess);
                        continue;
                    }
                    auto turn = [](uint32_t a, uint32_t b) { return static_cast<int8_t>(a) * static_cast<int8_t>(b) >> 5; };
                    uint32_t green = c >> 8, red = (c >> 16) + turn(how, green), blue = c + turn(how >> 8, green);
                    blue += turn(how >> 16, red);
                    c = (c & 0xff00ff00) | (red & 255) << 16 | (blue & 255);
                }
            }
        }
        return true;
    }

    // Transparency of a lossy picture.
    bool readAlpha(uint8_t const* data, size_t size, Image& image) {
        if (size < 1) return false;
        int const w = image.width, h = image.height, filter = data[0] >> 2 & 3;
        std::vector<uint8_t> alpha(static_cast<size_t>(w) * h);
        if ((data[0] & 3) == 0) {
            if (size - 1 < alpha.size()) return false;
            std::copy_n(data + 1, alpha.size(), alpha.begin());
        }
        else {
            Bits bits{data + 1, size - 1};
            Pixels pixels;
            if (!readLossless(bits, w, h, pixels)) return false;
            for (size_t i = 0; i < alpha.size(); i++) alpha[i] = static_cast<uint8_t>(pixels[i] >> 8);
        }
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                size_t i = static_cast<size_t>(y) * w + x;
                int left = x ? alpha[i - 1] : 0, top = y ? alpha[i - w] : 0, guess = 0;
                if (filter && !y) guess = left;
                else if (filter && !x) guess = top;
                else if (filter) guess = filter == 1 ? left : filter == 2 ? top : std::clamp(left + top - alpha[i - w - 1], 0, 255);
                alpha[i] = static_cast<uint8_t>(alpha[i] + guess);
                image.rgba[i * 4 + 3] = alpha[i];
            }
        }
        return true;
    }
}

bool isWebP(std::vector<uint8_t> const& file) {
    return file.size() > 12 && !std::memcmp(file.data(), "RIFF", 4) && !std::memcmp(&file[8], "WEBP", 4);
}

Image readWebP(std::vector<uint8_t> const& file, std::string& error) {
    Image image;
    uint8_t const* alpha = nullptr;
    size_t alphaSize = 0;
    error = "This WebP could not be read.";
    for (size_t at = 12; at + 8 <= file.size();) {
        auto data = &file[at] + 8;
        size_t size = file[at + 4] | file[at + 5] << 8 | file[at + 6] << 16 | static_cast<size_t>(file[at + 7]) << 24;
        size = std::min(size, file.size() - at - 8);
        auto is = [&](char const* name) { return !std::memcmp(&file[at], name, 4); };
        if (is("ANIM") || is("ANMF")) {
            error = "Moving WebP is not supported. Save it as GIF first.";
            return {};
        }
        if (is("ALPH")) alpha = data, alphaSize = size;
        if (is("VP8 ")) {
            image = decodeVp8(data, size);
            if (image.empty() || (alpha && !readAlpha(alpha, alphaSize, image))) return {};
            error.clear();
            return image;
        }
        if (is("VP8L")) {
            Bits bits{data, size};
            if (bits.read(8) != 0x2f) return {};
            int width = bits.read(14) + 1, height = bits.read(14) + 1;
            bool seeThrough = bits.read(1);
            Pixels pixels;
            if (bits.read(3) || !readLossless(bits, width, height, pixels)) return {};
            image = {width, height, std::vector<uint8_t>(pixels.size() * 4)};
            for (size_t i = 0; i < pixels.size(); i++) {
                auto to = &image.rgba[i * 4];
                to[0] = static_cast<uint8_t>(pixels[i] >> 16), to[1] = static_cast<uint8_t>(pixels[i] >> 8), to[2] = static_cast<uint8_t>(pixels[i]);
                to[3] = seeThrough ? static_cast<uint8_t>(pixels[i] >> 24) : 255;
            }
            error.clear();
            return image;
        }
        at += 8 + size + (size & 1);
    }
    return {};
}
}
