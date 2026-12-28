#pragma once

#include <QString>

namespace iris {

// Identity of the bytes used for a decode. Windows file times retain sub-millisecond precision.
struct FileStamp {
    qint64 bytes = -1;
    quint64 modified = 0;
    quint64 created = 0;

    bool valid() const { return bytes >= 0; }
    bool operator==(const FileStamp&) const = default;
    static FileStamp read(const QString& path);
};

} // namespace iris
