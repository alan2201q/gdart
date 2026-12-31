#include "Video.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace pix {
namespace {
    constexpr double kMostFps = 25;     // faster videos skip evenly: 30 becomes 15, 60 becomes 20
    constexpr int kMostFrames = 300;    // longer videos get fewer frames a second instead
    constexpr double kLongest = 60;     // seconds, what comes later is left out
    constexpr int kSize = 400;          // pixels on the longest side, more than any result has

    // One decoded picture, still in the video's own format.
    struct Planes {
        uint8_t const *y = nullptr, *u = nullptr, *v = nullptr, *alpha = nullptr;
        int yStride = 0, uvStride = 0, alphaStride = 0;
        int uvStep = 1;              // 2 if u and v take turns in one plane
        int shiftX = 1, shiftY = 1;  // how much smaller u and v are
        int width = 0, height = 0;
        bool hd = false, full = false, rgb = false;  // which colors the numbers stand for
    };

    // Shrinks to exactly this size by averaging and turns the result into RGBA.
    Image toImage(Planes const& in, int width, int height) {
        Image out{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height * 4)};
        auto range = [](int n, int from, int to) {
            int a = static_cast<int>(static_cast<int64_t>(n) * from / to);
            return std::pair{a, std::max(a + 1, static_cast<int>(static_cast<int64_t>(n + 1) * from / to))};
        };
        float kr = in.hd ? .2126f : .299f, kb = in.hd ? .0722f : .114f, kg = 1 - kr - kb;
        float scaleY = in.full ? 1.f : 255.f / 219, scaleC = in.full ? 1.f : 255.f / 224, black = in.full ? 0.f : 16.f;
        int uvWidth = (in.width + (1 << in.shiftX) - 1) >> in.shiftX, uvHeight = (in.height + (1 << in.shiftY) - 1) >> in.shiftY;
        auto byte = [](float c) { return static_cast<uint8_t>(std::clamp(c + .5f, 0.f, 255.f)); };
        for (int y = 0; y < height; y++) {
            auto [y1, y2] = range(y, in.height, height);
            auto [v1, v2] = range(y, uvHeight, height);
            for (int x = 0; x < width; x++) {
                auto [x1, x2] = range(x, in.width, width);
                auto [u1, u2] = range(x, uvWidth, width);
                // What is see-through does not count, or its hidden color would bleed into the edges.
                int64_t light = 0, weight = 0, solid = 0;
                for (int j = y1; j < y2; j++) {
                    auto row = in.y + static_cast<ptrdiff_t>(j) * in.yStride;
                    if (!in.alpha) {
                        for (int i = x1; i < x2; i++) light += row[i];
                        continue;
                    }
                    auto a = in.alpha + static_cast<ptrdiff_t>(j) * in.alphaStride;
                    for (int i = x1; i < x2; i++) light += row[i] * a[i], weight += a[i];
                }
                int area = (x2 - x1) * (y2 - y1);
                if (in.alpha) solid = weight / area;
                else weight = area, solid = 255;
                if (!weight) continue;
                int64_t sumU = 0, sumV = 0, uvWeight = 0;
                for (int j = v1; j < v2; j++) {
                    auto rowU = in.u + static_cast<ptrdiff_t>(j) * in.uvStride, rowV = in.v + static_cast<ptrdiff_t>(j) * in.uvStride;
                    for (int i = u1; i < u2; i++) {
                        int w = in.alpha ? 1 + in.alpha[static_cast<ptrdiff_t>(std::min(j << in.shiftY, in.height - 1)) * in.alphaStride + std::min(i << in.shiftX, in.width - 1)] : 1;
                        sumU += rowU[i * in.uvStep] * w, sumV += rowV[i * in.uvStep] * w, uvWeight += w;
                    }
                }
                float l = static_cast<float>(light) / weight, u = static_cast<float>(sumU) / uvWeight, v = static_cast<float>(sumV) / uvWeight;
                auto to = &out.rgba[(static_cast<size_t>(y) * width + x) * 4];
                if (in.rgb) to[0] = byte(v), to[1] = byte(l), to[2] = byte(u);
                else {
                    l = (l - black) * scaleY, u = (u - 128) * scaleC, v = (v - 128) * scaleC;
                    float r = l + 2 * (1 - kr) * v, b = l + 2 * (1 - kb) * u;
                    to[0] = byte(r), to[1] = byte((l - kr * r - kb * b) / kg), to[2] = byte(b);
                }
                to[3] = static_cast<uint8_t>(solid);
            }
        }
        return out;
    }

    void turn(Image& image, int degrees) {
        if (degrees != 90 && degrees != 180 && degrees != 270) return;
        int w = image.width, h = image.height;
        Image out{degrees == 180 ? w : h, degrees == 180 ? h : w, std::vector<uint8_t>(image.rgba.size())};
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int tx = degrees == 90 ? h - 1 - y : degrees == 180 ? w - 1 - x : y;
                int ty = degrees == 90 ? x : degrees == 180 ? h - 1 - y : w - 1 - x;
                std::copy_n(&image.rgba[(static_cast<size_t>(y) * w + x) * 4], 4, &out.rgba[(static_cast<size_t>(ty) * out.width + tx) * 4]);
            }
        }
        image = std::move(out);
    }

    // Videos never repeat a picture exactly. This tells the noise of compression from something that moved:
    // noise is spread thin, while a real change stands out in at least one small tile.
    bool sameToTheEye(Image const& a, Image const& b) {
        constexpr int kTile = 8;
        if (a.width != b.width || a.height != b.height) return false;
        for (int top = 0; top < a.height; top += kTile) {
            for (int left = 0; left < a.width; left += kTile) {
                int right = std::min(a.width, left + kTile), bottom = std::min(a.height, top + kTile), sum = 0;
                for (int y = top; y < bottom; y++) {
                    size_t i = (static_cast<size_t>(y) * a.width + left) * 4, end = i + (right - left) * 4;
                    for (; i < end; i++) sum += std::abs(a.rgba[i] - b.rgba[i]);
                }
                if (sum > (right - left) * (bottom - top) * 3 * 3) return false;  // 3 of 255 on average
            }
        }
        return true;
    }

    // Picks the frames that are worth keeping. Times are in milliseconds.
    class Collector {
    public:
        Collector(double seconds, double fps, std::atomic<float>* progress) : m_progress(progress) {
            if (!(fps > 0.5 && fps < 1000)) fps = 30;
            m_seconds = seconds > 0 ? seconds : 0;
            double used = std::min(m_seconds > 0 ? m_seconds : kLongest, kLongest);
            int step = std::max(1, static_cast<int>(std::ceil(std::max(fps / kMostFps, used * fps / kMostFrames) - 0.02)));
            m_every = step * 1000 / fps;
            m_slack = 500 / fps;
        }

        // Whether to go on reading. `picture` is only asked for frames that are needed.
        template <class Picture>
        bool add(double time, Picture&& picture) {
            if (!m_started) m_started = true, m_first = m_due = time;
            if (time - m_first >= kLongest * 1000) {
                m_cut = true;
                return false;
            }
            m_last = std::max(m_last, time - m_first);
            if (m_progress && *m_progress >= kStop) return false;
            if (m_progress && m_seconds > 0) *m_progress = std::max(m_progress->load(), std::min(1.f, static_cast<float>(m_last / 1000 / std::min(m_seconds, kLongest))));
            if (time + m_slack < m_due) return true;
            m_due = std::max(m_due + m_every, time + m_every - m_slack);
            Image image = picture();
            if (image.empty() || (!m_frames.empty() && sameToTheEye(m_frames.back(), image))) return true;
            m_frames.push_back(std::move(image));
            m_times.push_back(time - m_first);
            return m_frames.size() < kMostFrames + 50;  // in case the file lied about its length
        }

        Animation finish() {
            Animation out;
            if (m_frames.empty()) return out;
            double end = std::max(m_last + m_slack * 2, m_cut ? kLongest * 1000 : std::min(m_seconds, kLongest) * 1000 - m_first);
            for (size_t f = 0; f < m_frames.size(); f++) {
                // Rounding the times and not the lengths keeps the speed exact.
                double next = f + 1 < m_frames.size() ? m_times[f + 1] : end;
                out.delays.push_back(std::max(1, static_cast<int>(std::lround(next) - std::lround(m_times[f]))));
            }
            out.frames = std::move(m_frames);
            if (m_cut) out.note = "Long video: only the first 60 seconds are used.";
            return out;
        }

    private:
        std::atomic<float>* m_progress;
        double m_seconds, m_every, m_slack, m_first = 0, m_due = 0, m_last = 0;
        bool m_started = false, m_cut = false;
        std::vector<Image> m_frames;
        std::vector<double> m_times;
    };

    // The size to shrink to, given the size it should be shown at.
    std::pair<int, int> fit(double width, double height) {
        double ratio = std::min(1.0, kSize / std::max(width, height));
        return {std::max(1, static_cast<int>(std::lround(width * ratio))), std::max(1, static_cast<int>(std::lround(height * ratio)))};
    }

    // --- WebM ---

    struct Block {
        double time;
        uint8_t const* data;
        size_t size;
        uint8_t const* alpha = nullptr;
        size_t alphaSize = 0;
    };

    struct Track {
        uint64_t number = 0, type = 0, width = 0, height = 0, shownWidth = 0, shownHeight = 0, matrix = 2, range = 0, frameTime = 0;
        std::string codec;
        bool packed = false;
        std::vector<Block> blocks;
    };

    struct WebM {
        std::vector<Track> tracks;
        double seconds = 0;

        // Reads everything as one flat list: containers are entered by only skipping their header.
        // That also works for recordings that never wrote down how long their parts are.
        explicit WebM(std::vector<uint8_t> const& file) {
            uint8_t const *at = file.data(), *end = at + file.size();
            double unit = 1e6, length = 0;  // nanoseconds
            uint64_t cluster = 0;
            Block* last = nullptr;
            Track* lastTrack = nullptr;
            auto number = [&](int most, bool keepMark) -> std::optional<uint64_t> {
                if (at >= end || !*at) return {};
                int size = 1;
                while (!(*at & (0x80 >> (size - 1)))) size++;
                if (size > most || end - at < size) return {};
                uint64_t value = keepMark ? *at : *at & (0x7f >> (size - 1));
                bool ones = !keepMark && value == (0x7fu >> (size - 1));
                for (int n = 1; n < size; n++) value = value << 8 | at[n], ones = ones && at[n] == 0xff;
                at += size;
                return ones ? ~uint64_t(0) : value;  // all ones: length unknown
            };
            while (at < end) {
                auto id = number(4, true);
                auto size = id ? number(8, false) : std::nullopt;
                if (!size) break;  // damaged or cut off: keep what is there
                switch (*id) {
                    case 0xAE: tracks.emplace_back(); [[fallthrough]];
                    case 0x18538067: case 0x1549A966: case 0x1654AE6B: case 0xE0: case 0x55B0: case 0xA0: case 0x75A1: case 0xA6: case 0x1F43B675:
                        continue;
                }
                if (*size > static_cast<uint64_t>(end - at)) break;
                auto data = at;
                auto count = static_cast<size_t>(*size);
                at += count;
                auto whole = [&] {
                    uint64_t value = 0;
                    for (size_t n = 0; n < std::min<size_t>(count, 8); n++) value = value << 8 | data[n];
                    return value;
                };
                auto track = tracks.empty() ? nullptr : &tracks.back();
                switch (*id) {
                    case 0x2AD7B1: unit = static_cast<double>(whole()); break;
                    case 0x4489: {
                        uint64_t bits = whole();
                        length = count == 4 ? std::bit_cast<float>(static_cast<uint32_t>(bits)) : count == 8 ? std::bit_cast<double>(bits) : 0;
                        break;
                    }
                    case 0xE7: cluster = whole(); break;
                    case 0xD7: if (track) track->number = whole(); break;
                    case 0x83: if (track) track->type = whole(); break;
                    case 0x86: if (track) track->codec.assign(reinterpret_cast<char const*>(data), count); break;
                    case 0x23E383: if (track) track->frameTime = whole(); break;
                    case 0x6D80: if (track) track->packed = true; break;
                    case 0xB0: if (track) track->width = whole(); break;
                    case 0xBA: if (track) track->height = whole(); break;
                    case 0x54B0: if (track) track->shownWidth = whole(); break;
                    case 0x54BA: if (track) track->shownHeight = whole(); break;
                    case 0x55B1: if (track) track->matrix = whole(); break;
                    case 0x55B9: if (track) track->range = whole(); break;
                    case 0xA3: case 0xA1: {
                        last = nullptr;
                        auto after = at;
                        at = data;
                        auto which = number(8, false);
                        auto body = at;
                        at = after;
                        if (!which || body + 3 > after || body[2] & 6) break;  // several frames in one block: not used for video
                        for (auto& t : tracks) {
                            if (t.number != *which || t.type != 1) continue;
                            auto offset = static_cast<int16_t>(body[0] << 8 | body[1]);
                            t.blocks.push_back({(static_cast<double>(cluster) + offset) * unit / 1e6, body + 3, static_cast<size_t>(after - body - 3)});
                            last = &t.blocks.back(), lastTrack = &t;
                            break;
                        }
                        break;
                    }
                    case 0xA5: if (last && lastTrack) last->alpha = data, last->alphaSize = count; break;
                }
            }
            seconds = length * unit / 1e9;
        }
    };

    struct Decoder {
        vpx_codec_ctx_t context{};
        bool ready = false;

        explicit Decoder(bool vp9) {
            vpx_codec_dec_cfg_t setup{};
            setup.threads = std::clamp<unsigned>(std::thread::hardware_concurrency() / 2, 1, 8);
            ready = vpx_codec_dec_init(&context, vp9 ? vpx_codec_vp9_dx() : vpx_codec_vp8_dx(), &setup, 0) == VPX_CODEC_OK;
            if (ready && vp9) vpx_codec_control(&context, VP9D_SET_ROW_MT, 1);
        }
        ~Decoder() {
            if (ready) vpx_codec_destroy(&context);
        }
        Decoder(Decoder const&) = delete;

        vpx_image_t* decode(uint8_t const* data, size_t size) {
            if (!ready || vpx_codec_decode(&context, data, static_cast<unsigned>(size), nullptr, 0) != VPX_CODEC_OK) return nullptr;
            vpx_codec_iter_t place = nullptr;
            return vpx_codec_get_frame(&context, &place);
        }
    };

    Animation readWebM(Track const& track, double seconds, std::string& error, std::atomic<float>* progress) {
        bool vp9 = track.codec == "V_VP9";
        Decoder color(vp9), alpha(vp9);
        auto const& blocks = track.blocks;
        if (track.packed || blocks.empty() || !color.ready || !alpha.ready) {
            error = "This WebM could not be read.";
            return {};
        }
        double fps = 0;
        if (track.frameTime) fps = 1e9 / track.frameTime;
        else if (blocks.size() > 1 && blocks.back().time > blocks.front().time) fps = (blocks.size() - 1) * 1000.0 / (blocks.back().time - blocks.front().time);
        Collector collector(seconds > 0 ? seconds : blocks.back().time / 1000, fps, progress);
        for (auto const& block : blocks) {
            auto image = color.decode(block.data, block.size);
            auto mask = block.alpha ? alpha.decode(block.alpha, block.alphaSize) : nullptr;
            if (!image || image->fmt & VPX_IMG_FMT_HIGHBITDEPTH) continue;  // hidden or damaged
            bool more = collector.add(block.time, [&] {
                Planes in;
                in.y = image->planes[VPX_PLANE_Y], in.u = image->planes[VPX_PLANE_U], in.v = image->planes[VPX_PLANE_V];
                in.yStride = image->stride[VPX_PLANE_Y], in.uvStride = image->stride[VPX_PLANE_U];
                in.shiftX = image->x_chroma_shift, in.shiftY = image->y_chroma_shift;
                in.width = image->d_w, in.height = image->d_h;
                if (mask && mask->d_w == image->d_w && mask->d_h == image->d_h) in.alpha = mask->planes[VPX_PLANE_Y], in.alphaStride = mask->stride[VPX_PLANE_Y];
                in.rgb = image->cs == VPX_CS_SRGB;
                in.hd = image->cs == VPX_CS_BT_709 || (image->cs == VPX_CS_UNKNOWN && (track.matrix == 1 || (track.matrix == 2 && vp9 && image->d_h >= 720)));
                in.full = image->range == VPX_CR_FULL_RANGE || track.range == 2;
                double shape = track.shownWidth && track.shownHeight ? static_cast<double>(track.shownWidth) / track.shownHeight : static_cast<double>(in.width) / in.height;
                auto [w, h] = fit(std::clamp(in.height * shape, 1.0, 8.0 * in.width), in.height);
                return toImage(in, w, h);
            });
            if (!more) break;
        }
        auto out = collector.finish();
        if (out.frames.empty()) error = "This WebM could not be decoded.";
        return out;
    }

    // --- Everything Windows can play ---

    Animation readWindows(std::wstring const& path, std::string& error, std::atomic<float>* progress) {
        // Missing in the N editions of Windows. The mod still has to load there, so these are only bound when used.
        if (!LoadLibraryW(L"mfplat.dll") || !LoadLibraryW(L"mfreadwrite.dll")) {
            error = "This Windows has no video support (Media Feature Pack).";
            return {};
        }
        struct Media {
            bool on = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
            ~Media() {
                if (on) MFShutdown();
            }
        } media;
        constexpr DWORD kVideo = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        ComPtr<IMFAttributes> setup;
        ComPtr<IMFSourceReader> reader;
        ComPtr<IMFMediaType> native, wanted;
        if (!media.on || FAILED(MFCreateAttributes(&setup, 1)) || FAILED(setup->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE)) ||
            FAILED(MFCreateSourceReaderFromURL(path.c_str(), setup.Get(), &reader))) {
            error = "This video could not be opened.";
            return {};
        }
        if (FAILED(reader->GetNativeMediaType(kVideo, 0, &native))) {
            error = "This file has no video in it.";
            return {};
        }
        UINT32 top = 0, bottom = 1, rotation = 0;
        MFGetAttributeRatio(native.Get(), MF_MT_FRAME_RATE, &top, &bottom);
        native->GetUINT32(MF_MT_VIDEO_ROTATION, &rotation);
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(kVideo, TRUE);
        if (FAILED(MFCreateMediaType(&wanted)) || FAILED(wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(wanted->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) || FAILED(reader->SetCurrentMediaType(kVideo, nullptr, wanted.Get()))) {
            error = "This PC cannot decode this kind of video. Save it as a normal (H.264) MP4 first.";
            return {};
        }
        PROPVARIANT length;
        PropVariantInit(&length);
        double seconds = SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &length)) ? length.uhVal.QuadPart / 1e7 : 0;
        PropVariantClear(&length);

        Planes in;
        int coded = 0, stride = 0;
        double shape = 1;
        auto readType = [&] {
            ComPtr<IMFMediaType> type;
            UINT32 w = 0, h = 0, across = 1, down = 1, value = 0;
            if (FAILED(reader->GetCurrentMediaType(kVideo, &type)) || FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)) || !w || !h) return false;
            if (FAILED(MFGetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, &across, &down)) || !across || !down) across = down = 1;
            in.width = w, in.height = coded = h, in.uvStep = 2;
            stride = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &value)) ? static_cast<int>(value) : static_cast<int>(w);
            // Decoders round the size up to whole blocks. This is the part that is meant to be seen.
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) && area.Area.cx > 0 && area.Area.cy > 0) {
                in.width = std::min<int>(w, area.Area.cx), in.height = std::min<int>(h, area.Area.cy);
            }
            in.hd = SUCCEEDED(type->GetUINT32(MF_MT_YUV_MATRIX, &value)) && value ? value != MFVideoTransferMatrix_BT601 : in.height >= 720;
            in.full = SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &value)) && value == MFNominalRange_0_255;
            shape = static_cast<double>(across) / down;
            return true;
        };
        if (!readType()) {
            error = "This video has no usable size.";
            return {};
        }
        Collector collector(seconds, bottom ? static_cast<double>(top) / bottom : 0, progress);
        for (bool more = true; more;) {
            DWORD flags = 0;
            LONGLONG time = 0;
            ComPtr<IMFSample> sample;
            if (FAILED(reader->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample)) || flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) break;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED && !readType()) break;
            if (!sample) continue;
            more = collector.add(time / 1e4, [&]() -> Image {
                ComPtr<IMFMediaBuffer> buffer;
                ComPtr<IMF2DBuffer> flat;
                if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return {};
                BYTE* data = nullptr;
                LONG pitch = stride;
                DWORD size = 0;
                bool is2D = SUCCEEDED(buffer.As(&flat)) && SUCCEEDED(flat->Lock2D(&data, &pitch));
                if (!is2D && FAILED(buffer->Lock(&data, nullptr, &size))) return {};
                Image image;
                if (pitch >= in.width && (is2D || size >= static_cast<uint64_t>(pitch) * (coded + (coded + 1) / 2))) {
                    in.y = data, in.u = data + static_cast<ptrdiff_t>(pitch) * coded, in.v = in.u + 1;
                    in.yStride = in.uvStride = pitch;
                    auto [w, h] = fit(in.width * shape, in.height);
                    image = toImage(in, w, h);
                    turn(image, rotation);
                }
                is2D ? flat->Unlock2D() : buffer->Unlock();
                return image;
            });
        }
        auto out = collector.finish();
        if (out.frames.empty()) error = "This video could not be decoded.";
        return out;
    }
}

Image decodeVp8(uint8_t const* data, size_t size) {
    Decoder decoder(false);
    auto image = decoder.decode(data, size);
    if (!image) return {};
    Planes in;
    in.y = image->planes[VPX_PLANE_Y], in.u = image->planes[VPX_PLANE_U], in.v = image->planes[VPX_PLANE_V];
    in.yStride = image->stride[VPX_PLANE_Y], in.uvStride = image->stride[VPX_PLANE_U];
    in.width = image->d_w, in.height = image->d_h;
    return toImage(in, in.width, in.height);
}

bool isVideo(std::wstring const& path) {
    auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    for (auto kind : {L".mp4", L".m4v", L".mov", L".webm", L".mkv"}) {
        if (_wcsicmp(path.c_str() + dot, kind) == 0) return true;
    }
    return false;
}

Animation loadVideo(std::wstring const& path, std::string& error, std::atomic<float>* progress) {
    std::ifstream stream(std::filesystem::path(path), std::ios::binary | std::ios::ate);
    if (!stream) {
        error = "This file could not be opened.";
        return {};
    }
    auto size = static_cast<uint64_t>(stream.tellg());
    uint8_t start[4]{};
    stream.seekg(0);
    stream.read(reinterpret_cast<char*>(start), 4);
    if (start[0] == 0x1A && start[1] == 0x45 && start[2] == 0xDF && start[3] == 0xA3) {
        if (size > 500'000'000) {
            error = "This video is too large. Cut it shorter first.";
            return {};
        }
        std::vector<uint8_t> file(static_cast<size_t>(size));
        stream.seekg(0);
        stream.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(size));
        WebM content(file);
        for (auto const& track : content.tracks) {
            if (track.type != 1) continue;
            if (track.codec == "V_VP8" || track.codec == "V_VP9") return readWebM(track, content.seconds, error, progress);
            if (track.codec == "V_AV1") {
                error = "This video uses AV1, which is not supported. Save it as MP4 (H.264) first.";
                return {};
            }
            break;
        }
    }
    stream.close();
    return readWindows(path, error, progress);
}
}
