#include "home_icon_codec.h"

#include <Windows.h>
#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <map>

#pragma comment(lib, "Windowscodecs.lib")

namespace voicestick {

namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kHomeIconSize = 112;
constexpr UINT kHomeIconStride = kHomeIconSize * 4;
constexpr std::size_t kHomeIconPixelBytes =
    static_cast<std::size_t>(kHomeIconStride) * kHomeIconSize;
constexpr std::uint8_t kDefaultBgR = 0xD8;
constexpr std::uint8_t kDefaultBgG = 0xE6;
constexpr std::uint8_t kDefaultBgB = 0xF0;

static_assert(16 + kHomeIconPixelBytes == kHomeIconBlobSize,
              "home icon blob size mismatch");

IWICImagingFactory* SharedWicFactory() {
    static ComPtr<IWICImagingFactory> factory = [] {
        ComPtr<IWICImagingFactory> created;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(&created));
        return created;
    }();
    return factory.Get();
}

void SetError(std::string* error, std::string message) {
    if (error) *error = std::move(message);
}

void AppendLe16(ByteVector& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

void AppendLe32(ByteVector& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
}

void SampleBorderBackground(const ByteVector& bgra, std::uint8_t* r,
                            std::uint8_t* g, std::uint8_t* b) {
    std::map<std::uint32_t, std::uint32_t> counts;
    const auto add_pixel = [&](UINT x, UINT y) {
        const std::size_t offset =
            (static_cast<std::size_t>(y) * kHomeIconSize + x) * 4;
        const std::uint8_t blue = bgra[offset + 0];
        const std::uint8_t green = bgra[offset + 1];
        const std::uint8_t red = bgra[offset + 2];
        const std::uint8_t alpha = bgra[offset + 3];
        if (alpha < 16) return;
        const std::uint32_t key = (static_cast<std::uint32_t>(red) << 16) |
                                  (static_cast<std::uint32_t>(green) << 8) |
                                  static_cast<std::uint32_t>(blue);
        ++counts[key];
    };

    for (UINT x = 0; x < kHomeIconSize; ++x) {
        add_pixel(x, 0);
        add_pixel(x, kHomeIconSize - 1);
    }
    for (UINT y = 1; y + 1 < kHomeIconSize; ++y) {
        add_pixel(0, y);
        add_pixel(kHomeIconSize - 1, y);
    }

    std::uint32_t best_key = 0;
    std::uint32_t best_count = 0;
    for (const auto& [key, count] : counts) {
        if (count > best_count) {
            best_key = key;
            best_count = count;
        }
    }
    if (best_count == 0) {
        *r = kDefaultBgR;
        *g = kDefaultBgG;
        *b = kDefaultBgB;
        return;
    }
    *r = static_cast<std::uint8_t>((best_key >> 16) & 0xFFu);
    *g = static_cast<std::uint8_t>((best_key >> 8) & 0xFFu);
    *b = static_cast<std::uint8_t>(best_key & 0xFFu);
}

std::optional<ByteVector> DecodeIcoToBlob(const std::wstring& path,
                                          std::string* error) {
    IWICImagingFactory* factory = SharedWicFactory();
    if (!factory) {
        SetError(error, "无法初始化 WIC 图像组件");
        return std::nullopt;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = factory->CreateDecoderFromFilename(
        path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
        &decoder);
    if (FAILED(hr) || !decoder) {
        SetError(error, "无法打开图标文件（请选择有效的 .ico 文件）");
        return std::nullopt;
    }

    UINT frame_count = 0;
    hr = decoder->GetFrameCount(&frame_count);
    if (FAILED(hr) || frame_count == 0) {
        SetError(error, "图标文件不包含可用图像");
        return std::nullopt;
    }

    ComPtr<IWICBitmapFrameDecode> best_frame;
    std::uint64_t best_area = 0;
    for (UINT i = 0; i < frame_count; ++i) {
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(i, &frame)) || !frame) continue;
        UINT width = 0;
        UINT height = 0;
        if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0) {
            continue;
        }
        const std::uint64_t area =
            static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
        if (!best_frame || area > best_area) {
            best_frame = frame;
            best_area = area;
        }
    }
    if (!best_frame) {
        SetError(error, "无法读取图标图像帧");
        return std::nullopt;
    }

    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        SetError(error, "无法创建图像格式转换器");
        return std::nullopt;
    }
    hr = converter->Initialize(best_frame.Get(), GUID_WICPixelFormat32bppBGRA,
                               WICBitmapDitherTypeNone, nullptr, 0.0,
                               WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        SetError(error, "图标格式转换失败");
        return std::nullopt;
    }

    ComPtr<IWICBitmapScaler> scaler;
    hr = factory->CreateBitmapScaler(&scaler);
    if (FAILED(hr) || !scaler) {
        SetError(error, "无法创建图像缩放器");
        return std::nullopt;
    }
    hr = scaler->Initialize(converter.Get(), kHomeIconSize, kHomeIconSize,
                            WICBitmapInterpolationModeFant);
    if (FAILED(hr)) {
        SetError(error, "图标缩放失败");
        return std::nullopt;
    }

    ByteVector pixels(kHomeIconPixelBytes, 0);
    hr = scaler->CopyPixels(nullptr, kHomeIconStride,
                            static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr)) {
        SetError(error, "无法读取缩放后的图标像素");
        return std::nullopt;
    }

    std::uint8_t bg_r = kDefaultBgR;
    std::uint8_t bg_g = kDefaultBgG;
    std::uint8_t bg_b = kDefaultBgB;
    SampleBorderBackground(pixels, &bg_r, &bg_g, &bg_b);

    ByteVector blob;
    blob.reserve(kHomeIconBlobSize);
    blob.insert(blob.end(), {'V', 'S', 'I', '1'});
    blob.push_back(1);
    blob.push_back(bg_r);
    blob.push_back(bg_g);
    blob.push_back(bg_b);
    AppendLe16(blob, static_cast<std::uint16_t>(kHomeIconSize));
    AppendLe16(blob, static_cast<std::uint16_t>(kHomeIconSize));
    AppendLe32(blob, static_cast<std::uint32_t>(kHomeIconPixelBytes));
    blob.insert(blob.end(), pixels.begin(), pixels.end());
    if (blob.size() != kHomeIconBlobSize) {
        SetError(error, "生成的图标数据大小异常");
        return std::nullopt;
    }
    return blob;
}

}  // namespace

std::uint32_t HomeIconCrc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xFFFFFFFFu;
    if (data) {
        for (std::size_t i = 0; i < size; ++i) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
            }
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

std::optional<ByteVector> BuildHomeIconBlobFromIco(const std::wstring& path,
                                                   std::string* error) {
    if (error) error->clear();
    if (path.empty()) {
        SetError(error, "图标文件路径为空");
        return std::nullopt;
    }
    try {
        return DecodeIcoToBlob(path, error);
    } catch (const std::exception& exception) {
        SetError(error, std::string("图标解析失败：") + exception.what());
        return std::nullopt;
    } catch (...) {
        SetError(error, "图标解析失败：未知错误");
        return std::nullopt;
    }
}

}  // namespace voicestick
