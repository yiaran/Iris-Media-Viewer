#include "core/FileStamp.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace iris {

FileStamp FileStamp::read(const QString& path) {
#ifdef Q_OS_WIN
    WIN32_FILE_ATTRIBUTE_DATA info{};
    const QString native = QDir::toNativeSeparators(path);
    if (GetFileAttributesExW(reinterpret_cast<LPCWSTR>(native.utf16()), GetFileExInfoStandard, &info)) {
        if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return {};
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            auto ticks = [](const FILETIME& t) {
                return (quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime;
            };
            return {qint64((quint64(info.nFileSizeHigh) << 32) | info.nFileSizeLow),
                    ticks(info.ftLastWriteTime), ticks(info.ftCreationTime)};
        }
    }
#endif
    const QFileInfo fi(path);
    if (!fi.isFile()) return {};
    return {fi.size(), quint64(fi.lastModified().toMSecsSinceEpoch()), quint64(fi.birthTime().toMSecsSinceEpoch())};
}

} // namespace iris
