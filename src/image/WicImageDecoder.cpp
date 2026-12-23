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
    if (maxExtent > 0 && (static_cast<int>(w) > maxExtent || static_cast<int>(h) > maxExtent)) {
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
                                        bool decodeAllFrames,
                                        const std::atomic<bool>* cancelFlag) {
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
    result.totalFrameCount = static_cast<int>(frameCount);

    ComPtr<IWICBitmapFrameDecode> firstFrame;
    if (FAILED(decoder->GetFrame(0, &firstFrame)) || !firstFrame) {
        result.errorMessage = QStringLiteral("无法读取图像首帧。");
        return result;
    }

    UINT origW = 0, origH = 0;
    firstFrame->GetSize(&origW, &origH);
    result.originalSize = QSize(static_cast<int>(origW), static_cast<int>(origH));

    const int orient = readExifOrientation(firstFrame.Get());
    QImage firstImg = convertSourceToQImage(factory.Get(), firstFrame.Get(), maxExtent);
    if (firstImg.isNull()) {
        result.errorMessage = QStringLiteral("图像像素转换失败。");
        return result;
    }
    firstImg = applyExifOrientation(firstImg, orient);
    if (orient >= 5 && orient <= 8) {
        result.originalSize.transpose();
    }

    result.image = firstImg;
    result.ok = true;

    if (decodeAllFrames && frameCount > 1 && maxExtent == 0) {
        // Cap extreme animation frames to prevent runaway memory usage
        const UINT cappedCount = std::min<UINT>(frameCount, 600);
        result.frames.reserve(static_cast<int>(cappedCount));
        result.delaysMs.reserve(static_cast<int>(cappedCount));

        QImage canvas(firstImg.size(), QImage::Format_ARGB32_Premultiplied);
        canvas.fill(Qt::transparent);
        {
            QPainter p(&canvas);
            p.drawImage(0, 0, firstImg);
        }
        result.frames.append(canvas.copy());
        result.delaysMs.append(readFrameDelayMs(firstFrame.Get()));

        for (UINT i = 1; i < cappedCount; ++i) {
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                break;
            }
            ComPtr<IWICBitmapFrameDecode> frame;
            if (FAILED(decoder->GetFrame(i, &frame)) || !frame) {
                continue;
            }
            QImage fImg = convertSourceToQImage(factory.Get(), frame.Get(), 0);
            if (fImg.isNull()) {
                continue;
            }
            const QPoint offset = readFrameOffset(frame.Get());
            if (fImg.size() == canvas.size() && offset.isNull()) {
                canvas = fImg;
            } else {
                QPainter p(&canvas);
                p.drawImage(offset, fImg);
            }
            result.frames.append(canvas.copy());
            result.delaysMs.append(readFrameDelayMs(frame.Get()));
        }
    }
#else
    Q_UNUSED(filePath);
    Q_UNUSED(maxExtent);
    Q_UNUSED(decodeAllFrames);
    Q_UNUSED(cancelFlag);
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
        return false;
    }

    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    const UINT w = static_cast<UINT>(argb.width());
    const UINT h = static_cast<UINT>(argb.height());
    frameEncode->SetSize(w, h);

    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    frameEncode->SetPixelFormat(&pf);

    const UINT stride = static_cast<UINT>(argb.bytesPerLine());
    const UINT bufSize = stride * h;
    if (FAILED(frameEncode->WritePixels(h, stride, bufSize, const_cast<BYTE*>(argb.constBits())))) {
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
