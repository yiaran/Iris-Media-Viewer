#include "image/WicImageDecoder.h"

#include <QFileInfo>
#include <QPainter>
#include <QTransform>
#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
#endif

namespace iris {

namespace {

#ifdef Q_OS_WIN
struct ScopedComInit {
    bool shouldUninit = false;
    ScopedComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            shouldUninit = true;
        }
    }
    ~ScopedComInit() {
        if (shouldUninit) {
            CoUninitialize();
        }
    }
};

QImage applyExifOrientation(const QImage& img, int orientation) {
    if (img.isNull() || orientation <= 1 || orientation > 8) {
        return img;
    }
    switch (orientation) {
    case 2:
        return img.flipped(Qt::Horizontal);
    case 3:
        return img.transformed(QTransform().rotate(180));
    case 4:
        return img.flipped(Qt::Vertical);
    case 5:
        return img.transformed(QTransform().rotate(90)).flipped(Qt::Horizontal);
    case 6:
        return img.transformed(QTransform().rotate(90));
    case 7:
        return img.transformed(QTransform().rotate(270)).flipped(Qt::Horizontal);
    case 8:
        return img.transformed(QTransform().rotate(270));
    default:
        return img;
    }
}

int readExifOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) {
        return 1;
    }
    const wchar_t* queries[] = { L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}" };
    for (const wchar_t* q : queries) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(reader->GetMetadataByName(q, &var))) {
            int orient = 1;
            if (var.vt == VT_UI2) {
                orient = static_cast<int>(var.uiVal);
            } else if (var.vt == VT_UI4) {
                orient = static_cast<int>(var.ulVal);
            }
            PropVariantClear(&var);
            if (orient >= 1 && orient <= 8) {
                return orient;
            }
        } else {
            PropVariantClear(&var);
        }
    }
    return 1;
}

int readFrameDelayMs(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) {
        return 100;
    }
    // GIF delay is in centiseconds (1/100 s)
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetMetadataByName(L"/grctlext/Delay", &var))) {
        int delayCs = 10;
        if (var.vt == VT_UI2) {
            delayCs = static_cast<int>(var.uiVal);
        } else if (var.vt == VT_UI4) {
            delayCs = static_cast<int>(var.ulVal);
        }
        PropVariantClear(&var);
        return qMax(20, delayCs * 10);
    }
    PropVariantClear(&var);

    // WebP ANMF duration is typically in milliseconds
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetMetadataByName(L"/ANMF/Duration", &var))) {
        int ms = 100;
        if (var.vt == VT_UI4) {
            ms = static_cast<int>(var.ulVal);
        } else if (var.vt == VT_UI2) {
            ms = static_cast<int>(var.uiVal);
        }
        PropVariantClear(&var);
        return qMax(20, ms);
    }
    PropVariantClear(&var);
    return 100;
}

QPoint readFrameOffset(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) {
        return QPoint(0, 0);
    }
    int left = 0;
    int top = 0;
    auto queryInt = [&](const wchar_t* name, int& outVal) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(reader->GetMetadataByName(name, &var))) {
            if (var.vt == VT_UI2) outVal = static_cast<int>(var.uiVal);
            else if (var.vt == VT_UI4) outVal = static_cast<int>(var.ulVal);
        }
        PropVariantClear(&var);
    };
    queryInt(L"/imgdesc/Left", left);
    queryInt(L"/imgdesc/Top", top);
    return QPoint(left, top);
}

QImage convertSourceToQImage(IWICImagingFactory* factory,
                             IWICBitmapSource* source,
                             int maxExtent) {
    UINT w = 0, h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0) {
        return {};
    }

    ComPtr<IWICBitmapSource> current = source;
    if (maxExtent > 0 && (w > UINT(maxExtent) || h > UINT(maxExtent))) {
        const double scale = static_cast<double>(maxExtent) / static_cast<double>(std::max(w, h));
        const UINT dstW = std::max<UINT>(1, static_cast<UINT>(std::lround(w * scale)));
        const UINT dstH = std::max<UINT>(1, static_cast<UINT>(std::lround(h * scale)));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(current.Get(), dstW, dstH, WICBitmapInterpolationModeFant))) {
            current = scaler;
            w = dstW;
            h = dstH;
        }
    }

    // Do not let a failed scaler turn a thumbnail into an unbounded allocation.
    if ((maxExtent > 0 && std::max(w, h) > UINT(maxExtent)) ||
        quint64(w) * h > 256ULL * 1024 * 1024) return {};
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter))) {
        return {};
    }
    if (FAILED(converter->Initialize(
            current.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom))) {
        return {};
    }

    QImage img(static_cast<int>(w), static_cast<int>(h), QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) {
        return {};
    }
    const UINT stride = static_cast<UINT>(img.bytesPerLine());
    const UINT bufSize = stride * h;
    if (FAILED(converter->CopyPixels(nullptr, stride, bufSize, img.bits()))) {
        return {};
    }
    return img;
}
#endif

} // namespace

WicDecodeResult WicImageDecoder::decode(const QString& filePath,
                                        int maxExtent,
                                        int frameIndex) {
    WicDecodeResult result;
#ifdef Q_OS_WIN
    ScopedComInit com;
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        result.errorMessage = QStringLiteral("无法初始化 Windows WIC 图像组件。");
        return result;
    }

    const QFileInfo fi(filePath);
    const std::wstring wPath = fi.absoluteFilePath().toStdWString();
    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(
        wPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder) {
        const QString ext = fi.suffix().toLower();
        if (ext == QStringLiteral("heic") || ext == QStringLiteral("heif") || ext == QStringLiteral("hif")) {
            result.errorMessage = QStringLiteral(
                "解码 HEIC/HEIF 失败：当前 Windows 尚未安装系统「HEIF 图像扩展」(Microsoft Store 免费组件)。");
        } else if (ext == QStringLiteral("avif")) {
            result.errorMessage = QStringLiteral(
                "解码 AVIF 失败：当前 Windows 尚未安装系统「AV1 视频扩展」(Microsoft Store 免费组件)。");
        } else if (ext == QStringLiteral("webp")) {
            result.errorMessage = QStringLiteral(
                "解码 WebP 失败：请确认系统已启用 WebP 图像扩展或文件未损坏。");
        } else {
            result.errorMessage = QStringLiteral("Windows WIC 无法解码此图像文件（错误码 0x%1）。")
                .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
        }
        return result;
    }

    UINT frameCount = 0;
    if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) {
        result.errorMessage = QStringLiteral("图像不包含有效帧。");
        return result;
    }
    if (frameIndex < 0 || UINT(frameIndex) >= frameCount || frameCount > INT_MAX) {
        result.errorMessage = QStringLiteral("图像帧索引无效。");
        return result;
    }
    result.totalFrameCount = int(frameCount);
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(UINT(frameIndex), &frame)) || !frame) {
        result.errorMessage = QStringLiteral("无法读取图像帧。");
        return result;
    }
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w > INT_MAX || h > INT_MAX) return result;
    result.originalSize = QSize(int(w), int(h));
    const int orient = readExifOrientation(frame.Get());
    QImage pixels = convertSourceToQImage(factory.Get(), frame.Get(), maxExtent);
    if (pixels.isNull()) {
        result.errorMessage = QStringLiteral("图像像素转换失败或图片过大。");
        return result;
    }
    result.image = applyExifOrientation(pixels, orient);
    if (orient >= 5 && orient <= 8) result.originalSize.transpose();
    if (frameCount > 1) {
        result.delayMs = readFrameDelayMs(frame.Get());
        result.offset = readFrameOffset(frame.Get());
    }
    result.ok = !result.image.isNull();
#else
    Q_UNUSED(filePath);
    Q_UNUSED(maxExtent);
    Q_UNUSED(frameIndex);
    result.errorMessage = QStringLiteral("WIC 仅在 Windows 平台可用。");
#endif
    return result;
}

bool WicImageDecoder::encode(const QImage& image,
                             const QString& filePath,
                             const QString& formatExt,
                             int quality,
                             QString* errorOut) {
#ifdef Q_OS_WIN
    if (image.isNull()) {
        if (errorOut) *errorOut = QStringLiteral("空图像无法保存。");
        return false;
    }

    GUID containerGuid = GUID_ContainerFormatPng;
    const QString ext = formatExt.toLower();
    if (ext == QStringLiteral("jpg") || ext == QStringLiteral("jpeg")) {
        containerGuid = GUID_ContainerFormatJpeg;
    } else if (ext == QStringLiteral("png")) {
        containerGuid = GUID_ContainerFormatPng;
    } else if (ext == QStringLiteral("bmp")) {
        containerGuid = GUID_ContainerFormatBmp;
    } else if (ext == QStringLiteral("tif") || ext == QStringLiteral("tiff")) {
        containerGuid = GUID_ContainerFormatTiff;
    } else {
        if (errorOut) *errorOut = QStringLiteral("WIC 编码器不支持格式：%1").arg(ext);
        return false;
    }

    ScopedComInit com;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        if (errorOut) *errorOut = QStringLiteral("无法初始化 Windows WIC 编码组件。");
        return false;
    }

    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) {
        if (errorOut) *errorOut = QStringLiteral("创建图像写入流失败。");
        return false;
    }
    const std::wstring wPath = QFileInfo(filePath).absoluteFilePath().toStdWString();
    if (FAILED(stream->InitializeFromFilename(wPath.c_str(), GENERIC_WRITE))) {
        if (errorOut) *errorOut = QStringLiteral("无法打开目标文件进行写入：%1").arg(filePath);
        return false;
    }

    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(containerGuid, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        if (errorOut) *errorOut = QStringLiteral("初始化图像编码器失败。");
        return false;
    }

    ComPtr<IWICBitmapFrameEncode> frameEncode;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frameEncode, &props))) {
        if (errorOut) *errorOut = QStringLiteral("创建图像编码帧失败。");
        return false;
    }

    if (containerGuid == GUID_ContainerFormatJpeg && props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT var;
        VariantInit(&var);
        var.vt = VT_R4;
        var.fltVal = std::clamp(static_cast<float>(quality) / 100.0f, 0.05f, 1.0f);
        props->Write(1, &opt, &var);
    }

    if (FAILED(frameEncode->Initialize(props.Get()))) {
        if (errorOut) *errorOut = QStringLiteral("初始化图像编码帧失败。");
        return false;
    }

    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    if (argb.isNull() || argb.sizeInBytes() > UINT_MAX) {
        if (errorOut) *errorOut = QStringLiteral("图像过大或无法分配编码缓冲区。");
        return false;
    }
    const UINT w = static_cast<UINT>(argb.width());
    const UINT h = static_cast<UINT>(argb.height());
    const UINT stride = static_cast<UINT>(argb.bytesPerLine());
    const UINT bufSize = static_cast<UINT>(argb.sizeInBytes());
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frameEncode->SetSize(w, h)) || FAILED(frameEncode->SetPixelFormat(&pf))) {
        if (errorOut) *errorOut = QStringLiteral("编码器不支持图像尺寸或像素格式。");
        return false;
    }

    // SetPixelFormat is a negotiation. Never feed BGRA bytes to a 24-bit encoder.
    HRESULT write;
    if (pf == GUID_WICPixelFormat32bppBGRA) {
        write = frameEncode->WritePixels(h, stride, bufSize, const_cast<BYTE*>(argb.constBits()));
    } else {
        ComPtr<IWICBitmap> bitmap;
        ComPtr<IWICBitmapSource> converted;
        write = factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, stride, bufSize,
                                                const_cast<BYTE*>(argb.constBits()), &bitmap);
        if (SUCCEEDED(write)) write = WICConvertBitmapSource(pf, bitmap.Get(), &converted);
        if (SUCCEEDED(write)) write = frameEncode->WriteSource(converted.Get(), nullptr);
    }
    if (FAILED(write)) {
        if (errorOut) *errorOut = QStringLiteral("写入像素数据失败。");
        return false;
    }

    if (FAILED(frameEncode->Commit()) || FAILED(encoder->Commit())) {
        if (errorOut) *errorOut = QStringLiteral("提交编码文件失败。");
        return false;
    }
    return true;
#else
    Q_UNUSED(image);
    Q_UNUSED(filePath);
    Q_UNUSED(formatExt);
    Q_UNUSED(quality);
    if (errorOut) *errorOut = QStringLiteral("WIC 仅在 Windows 平台可用。");
    return false;
#endif
}

} // namespace iris
