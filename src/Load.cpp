#include "Converter.hpp"
#include "Video.hpp"
#include "WebP.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

using Microsoft::WRL::ComPtr;

namespace pix {
namespace {
    // A number from a GIF's metadata, or -1.
    int number(IWICMetadataQueryReader* reader, wchar_t const* name) {
        if (!reader) return -1;
        PROPVARIANT value;
        PropVariantInit(&value);
        int out = -1;
        if (SUCCEEDED(reader->GetMetadataByName(name, &value))) {
            if (value.vt == VT_UI1) out = value.bVal;
            else if (value.vt == VT_UI2) out = value.uiVal;
        }
        PropVariantClear(&value);
        return out;
    }

    bool read(IWICImagingFactory* factory, IWICBitmapSource* source, Image& image) {
        UINT width = 0, height = 0;
        source->GetSize(&width, &height);
        image = {static_cast<int>(width), static_cast<int>(height), std::vector<uint8_t>(static_cast<size_t>(width) * height * 4)};
        ComPtr<IWICFormatConverter> converter;
        return SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data()));
    }

    // Each frame of a GIF is only a patch on what the frames before it left behind.
    Animation readGif(IWICImagingFactory* factory, IWICBitmapDecoder* decoder, UINT count, std::string& error, std::atomic<float>* progress) {
        Animation out;
        ComPtr<IWICMetadataQueryReader> all;
        decoder->GetMetadataQueryReader(&all);
        int width = number(all.Get(), L"/logscrdesc/Width"), height = number(all.Get(), L"/logscrdesc/Height");
        if (width < 1 || height < 1 || width > 5000 || height > 5000) {
            error = "This GIF has no usable size.";
            return out;
        }
        Image canvas{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height * 4)};
        count = std::min(count, 600u);
        int longest = std::min(640, static_cast<int>(std::sqrt(256e6 / 4 / count)));  // at most 256 MB for all frames
        for (UINT n = 0; n < count; n++) {
            if (progress) *progress = static_cast<float>(n) / count;
            ComPtr<IWICBitmapFrameDecode> frame;
            Image patch;
            if (FAILED(decoder->GetFrame(n, &frame)) || !read(factory, frame.Get(), patch)) break;  // keep what a damaged file still has
            ComPtr<IWICMetadataQueryReader> info;
            frame->GetMetadataQueryReader(&info);
            int left = std::max(0, number(info.Get(), L"/imgdesc/Left")), top = std::max(0, number(info.Get(), L"/imgdesc/Top"));
            int delay = number(info.Get(), L"/grctlext/Delay") * 10, disposal = number(info.Get(), L"/grctlext/Disposal");
            auto before = disposal == 3 ? canvas.rgba : std::vector<uint8_t>();
            int right = std::min(width, left + patch.width), bottom = std::min(height, top + patch.height);
            for (int y = top; y < bottom; y++) {
                for (int x = left; x < right; x++) {
                    auto from = &patch.rgba[(static_cast<size_t>(y - top) * patch.width + x - left) * 4];
                    if (from[3] >= 128) std::copy_n(from, 4, &canvas.rgba[(static_cast<size_t>(y) * width + x) * 4]);
                }
            }
            out.frames.push_back(shrink(canvas, longest));
            out.delays.push_back(delay < 20 ? 100 : delay);  // browsers do the same with missing or tiny delays
            if (disposal == 3) canvas.rgba = std::move(before);
            else if (disposal == 2) {
                for (int y = top; y < bottom && right > left; y++) {
                    std::fill_n(&canvas.rgba[(static_cast<size_t>(y) * width + left) * 4], static_cast<size_t>(right - left) * 4, uint8_t(0));
                }
            }
        }
        if (out.frames.empty()) error = "This GIF could not be read.";
        return out;
    }
}

    // Windows' own decoder: PNG, JPG, BMP, GIF and whatever else is installed.
    Animation load(std::wstring const& path, std::string& error, std::atomic<float>* progress) {
        struct Com {
            HRESULT started = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ~Com() {
                if (SUCCEEDED(started)) CoUninitialize();
            }
        } com;
        if (isVideo(path)) return loadVideo(path, error, progress);
        constexpr UINT kMost = 2048;  // far more than any result needs
        {
            std::ifstream stream(std::filesystem::path(path), std::ios::binary);
            std::vector<uint8_t> file(16);
            stream.read(reinterpret_cast<char*>(file.data()), 16);
            if (stream && isWebP(file)) {
                file.resize(static_cast<size_t>(std::filesystem::file_size(path)));
                stream.seekg(0);
                stream.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
                auto image = readWebP(file, error);
                if (!error.empty()) return {};
                return {{shrink(image, kMost)}, {0}};
            }
        }
        ComPtr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
            error = "Windows image support did not start.";
            return {};
        }
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame))) {
            error = "This file could not be read as an image.";
            return {};
        }
        GUID kind{};
        UINT count = 1;
        decoder->GetContainerFormat(&kind);
        decoder->GetFrameCount(&count);
        if (kind == GUID_ContainerFormatGif && count > 1) return readGif(factory.Get(), decoder.Get(), count, error, progress);

        UINT width = 0, height = 0;
        frame->GetSize(&width, &height);
        if (!width || !height || width > 20000 || height > 20000) {
            error = "The image is too large.";
            return {};
        }
        ComPtr<IWICBitmapSource> source = frame;
        if (std::max(width, height) > kMost) {
            double ratio = static_cast<double>(kMost) / std::max(width, height);
            ComPtr<IWICBitmapScaler> scaler;
            if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
                FAILED(scaler->Initialize(source.Get(), std::max(1u, static_cast<UINT>(width * ratio)), std::max(1u, static_cast<UINT>(height * ratio)), WICBitmapInterpolationModeFant))) {
                error = "The image could not be scaled down.";
                return {};
            }
            source = scaler;
        }
        Image image;
        if (!read(factory.Get(), source.Get(), image)) {
            error = "The image's pixels could not be read.";
            return {};
        }
        return {{std::move(image)}, {0}};
    }
}
