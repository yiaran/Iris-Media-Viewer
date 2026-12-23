#include "image/ImageMetadata.h"

#include <QFileInfo>
#include <QImageReader>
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
struct ScopedCom {
    bool initialized = false;
    ScopedCom() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            initialized = true;
        }
    }
    ~ScopedCom() {
        if (initialized) {
            CoUninitialize();
        }
    }
};

bool queryVariant(IWICMetadataQueryReader* reader, const wchar_t* query, PROPVARIANT& out) {
    PropVariantInit(&out);
    if (!reader) {
        return false;
    }
    const HRESULT hr = reader->GetMetadataByName(query, &out);
    if (FAILED(hr)) {
        PropVariantClear(&out);
        return false;
    }
    return true;
}

QString readStringFromQueries(IWICMetadataQueryReader* reader, const std::initializer_list<const wchar_t*>& queries) {
    for (const wchar_t* q : queries) {
        PROPVARIANT var;
        if (!queryVariant(reader, q, var)) {
            continue;
        }
        QString result;
        if (var.vt == VT_LPSTR && var.pszVal) {
            result = QString::fromLocal8Bit(var.pszVal).trimmed();
        } else if (var.vt == VT_LPWSTR && var.pwszVal) {
            result = QString::fromWCharArray(var.pwszVal).trimmed();
        }
        PropVariantClear(&var);
        if (!result.isEmpty()) {
            return result;
        }
    }
    return {};
}

bool readRationalFromQueries(IWICMetadataQueryReader* reader,
                             const std::initializer_list<const wchar_t*>& queries,
                             quint32& numOut,
                             quint32& denOut) {
    for (const wchar_t* q : queries) {
        PROPVARIANT var;
        if (!queryVariant(reader, q, var)) {
            continue;
        }
        bool ok = false;
        if (var.vt == VT_UI8) {
            numOut = static_cast<quint32>(var.uhVal.LowPart);
            denOut = static_cast<quint32>(var.uhVal.HighPart);
            ok = (denOut != 0);
        } else if (var.vt == VT_I8) {
            numOut = static_cast<quint32>(std::abs(static_cast<qint32>(var.hVal.LowPart)));
            denOut = static_cast<quint32>(std::abs(static_cast<qint32>(var.hVal.HighPart)));
            ok = (denOut != 0);
        }
        PropVariantClear(&var);
        if (ok) {
            return true;
        }
    }
    return false;
}

bool readUIntFromQueries(IWICMetadataQueryReader* reader,
                         const std::initializer_list<const wchar_t*>& queries,
                         quint32& outVal) {
    for (const wchar_t* q : queries) {
        PROPVARIANT var;
        if (!queryVariant(reader, q, var)) {
            continue;
        }
        bool ok = false;
        if (var.vt == VT_UI2) {
            outVal = var.uiVal;
            ok = true;
        } else if (var.vt == VT_UI4) {
            outVal = var.ulVal;
            ok = true;
        } else if (var.vt == VT_I2 && var.iVal >= 0) {
            outVal = static_cast<quint32>(var.iVal);
            ok = true;
        } else if (var.vt == VT_I4 && var.lVal >= 0) {
            outVal = static_cast<quint32>(var.lVal);
            ok = true;
        }
        PropVariantClear(&var);
        if (ok) {
            return true;
        }
    }
    return false;
}

QString formatExposure(quint32 num, quint32 den) {
    if (den == 0 || num == 0) {
        return {};
    }
    const double val = static_cast<double>(num) / static_cast<double>(den);
    if (val >= 1.0) {
        return QStringLiteral("%1 s").arg(val, 0, 'f', val == std::floor(val) ? 0 : 1);
    }
    const int inv = static_cast<int>(std::lround(1.0 / val));
    if (inv > 1) {
        return QStringLiteral("1/%1 s").arg(inv);
    }
    return QStringLiteral("%1 s").arg(val, 0, 'f', 3);
}
#endif

} // namespace

ImageMetadata ImageMetadataReader::read(const QString& filePath,
                                        const QSize& knownDimensions,
                                        int knownFrameCount,
                                        const QString& knownFormat) {
    ImageMetadata meta;
    QFileInfo fi(filePath);
    meta.filePath = fi.absoluteFilePath();
    meta.fileName = fi.fileName();
    meta.fileSize = fi.size();
    meta.lastModified = fi.lastModified();
    meta.dimensions = knownDimensions;
    meta.frameCount = qMax(1, knownFrameCount);
    meta.isAnimated = (meta.frameCount > 1);
    meta.formatName = !knownFormat.isEmpty() ? knownFormat.toUpper() : fi.suffix().toUpper();

    // Quick Qt probe if dimensions not supplied
    if (!meta.dimensions.isValid()) {
        QImageReader reader(filePath);
        if (reader.canRead()) {
            meta.dimensions = reader.size();
            if (meta.formatName.isEmpty()) {
                meta.formatName = QString::fromLatin1(reader.format()).toUpper();
            }
            if (reader.imageCount() > 1) {
                meta.frameCount = reader.imageCount();
                meta.isAnimated = true;
            }
        }
    }

#ifdef Q_OS_WIN
    ScopedCom com;
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr) && factory) {
        ComPtr<IWICBitmapDecoder> decoder;
        const std::wstring wPath = fi.absoluteFilePath().toStdWString();
        hr = factory->CreateDecoderFromFilename(
            wPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
        if (SUCCEEDED(hr) && decoder) {
            UINT count = 0;
            if (SUCCEEDED(decoder->GetFrameCount(&count)) && count > 0) {
                if (meta.frameCount <= 1) {
                    meta.frameCount = static_cast<int>(count);
                    meta.isAnimated = (count > 1);
                }
            }
            ComPtr<IWICBitmapFrameDecode> frame;
            if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
                if (!meta.dimensions.isValid()) {
                    UINT w = 0, h = 0;
                    if (SUCCEEDED(frame->GetSize(&w, &h))) {
                        meta.dimensions = QSize(static_cast<int>(w), static_cast<int>(h));
                    }
                }

                // Pixel bit depth
                WICPixelFormatGUID pf{};
                if (SUCCEEDED(frame->GetPixelFormat(&pf))) {
                    ComPtr<IWICComponentInfo> compInfo;
                    if (SUCCEEDED(factory->CreateComponentInfo(pf, &compInfo))) {
                        ComPtr<IWICPixelFormatInfo> pfInfo;
                        if (SUCCEEDED(compInfo.As(&pfInfo))) {
                            UINT bpp = 0;
                            if (SUCCEEDED(pfInfo->GetBitsPerPixel(&bpp))) {
                                meta.bitDepth = static_cast<int>(bpp);
                            }
                        }
                    }
                }

                // EXIF / XMP query reader
                ComPtr<IWICMetadataQueryReader> qReader;
                if (SUCCEEDED(frame->GetMetadataQueryReader(&qReader)) && qReader) {
                    meta.cameraMake = readStringFromQueries(qReader.Get(), {
                        L"/app1/ifd/{ushort=271}",
                        L"/ifd/{ushort=271}",
                        L"/xmp/tiff:Make"
                    });
                    meta.cameraModel = readStringFromQueries(qReader.Get(), {
                        L"/app1/ifd/{ushort=272}",
                        L"/ifd/{ushort=272}",
                        L"/xmp/tiff:Model"
                    });
                    meta.lensModel = readStringFromQueries(qReader.Get(), {
                        L"/app1/ifd/exif/{ushort=42036}",
                        L"/ifd/exif/{ushort=42036}",
                        L"/xmp/aux:Lens"
                    });
                    meta.dateTaken = readStringFromQueries(qReader.Get(), {
                        L"/app1/ifd/exif/{ushort=36867}",
                        L"/ifd/exif/{ushort=36867}",
                        L"/app1/ifd/{ushort=306}",
                        L"/ifd/{ushort=306}"
                    });
                    meta.software = readStringFromQueries(qReader.Get(), {
                        L"/app1/ifd/{ushort=305}",
                        L"/ifd/{ushort=305}"
                    });

                    quint32 num = 0, den = 0;
                    if (readRationalFromQueries(qReader.Get(), {
                            L"/app1/ifd/exif/{ushort=33434}",
                            L"/ifd/exif/{ushort=33434}"
                        }, num, den)) {
                        meta.exposureTime = formatExposure(num, den);
                    }
                    if (readRationalFromQueries(qReader.Get(), {
                            L"/app1/ifd/exif/{ushort=33437}",
                            L"/ifd/exif/{ushort=33437}"
                        }, num, den)) {
                        const double f = static_cast<double>(num) / static_cast<double>(den);
                        meta.fNumber = QStringLiteral("f/%1").arg(f, 0, 'f', 1);
                    }
                    if (readRationalFromQueries(qReader.Get(), {
                            L"/app1/ifd/exif/{ushort=37386}",
                            L"/ifd/exif/{ushort=37386}"
                        }, num, den)) {
                        const double fl = static_cast<double>(num) / static_cast<double>(den);
                        meta.focalLength = QStringLiteral("%1 mm").arg(fl, 0, 'f', fl == std::floor(fl) ? 0 : 1);
                    }

                    quint32 uval = 0;
                    if (readUIntFromQueries(qReader.Get(), {
                            L"/app1/ifd/exif/{ushort=34855}",
                            L"/ifd/exif/{ushort=34855}"
                        }, uval)) {
                        meta.iso = QStringLiteral("ISO %1").arg(uval);
                    }
                    if (readUIntFromQueries(qReader.Get(), {
                            L"/app1/ifd/{ushort=274}",
                            L"/ifd/{ushort=274}"
                        }, uval)) {
                        meta.orientation = static_cast<int>(uval);
                    }
                    if (readUIntFromQueries(qReader.Get(), {
                            L"/app1/ifd/exif/{ushort=40961}",
                            L"/ifd/exif/{ushort=40961}"
                        }, uval)) {
                        if (uval == 1) {
                            meta.colorSpace = QStringLiteral("sRGB");
                        } else if (uval == 2) {
                            meta.colorSpace = QStringLiteral("Adobe RGB");
                        } else {
                            meta.colorSpace = QStringLiteral("未校准 (%1)").arg(uval);
                        }
                    }
                }
            }
        }
    }
#endif

    if (meta.colorSpace.isEmpty()) {
        meta.colorSpace = QStringLiteral("sRGB (默认)");
    }
    if (meta.bitDepth <= 0) {
        meta.bitDepth = 32;
    }

    return meta;
}

} // namespace iris
