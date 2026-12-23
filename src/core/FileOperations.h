#pragma once

#include <QImage>
#include <QString>

namespace iris {

class FileOperations {
public:
    static bool moveToTrash(const QString& filePath, QString* errorOut = nullptr);
    static bool renameFile(const QString& oldPath,
                           const QString& newFileName,
                           QString* newPathOut = nullptr,
                           QString* errorOut = nullptr);
    static bool revealInExplorer(const QString& filePath);
    static void copyImageToClipboard(const QImage& image);
    static void copyTextToClipboard(const QString& text);
};

} // namespace iris
