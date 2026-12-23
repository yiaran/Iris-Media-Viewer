#include "core/FileOperations.h"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QProcess>

namespace iris {

bool FileOperations::moveToTrash(const QString& filePath, QString* errorOut) {
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        if (errorOut) {
            *errorOut = QStringLiteral("文件不存在。");
        }
        return false;
    }
    QString trashPath;
    if (!QFile::moveToTrash(filePath, &trashPath)) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法将文件移动到回收站，请检查文件是否被其他程序占用。");
        }
        return false;
    }
    return true;
}

bool FileOperations::renameFile(const QString& oldPath,
                                const QString& newFileName,
                                QString* newPathOut,
                                QString* errorOut) {
    const QString trimmed = newFileName.trimmed();
    auto hasIllegalChars = [](const QString& name) {
        static const QString kIllegal = QStringLiteral("/\\:*?\"<>|");
        for (const QChar ch : name) {
            if (ch.unicode() < 32 || kIllegal.contains(ch)) {
                return true;
            }
        }
        return name == QStringLiteral(".") || name == QStringLiteral("..") ||
               name.endsWith(QLatin1Char('.'));
    };
    if (trimmed.isEmpty() || hasIllegalChars(trimmed)) {
        if (errorOut) {
            *errorOut = QStringLiteral("新文件名包含非法字符（不能包含 / \\ : * ? \" < > |）。");
        }
        return false;
    }
    QFileInfo fi(oldPath);
    if (!fi.exists()) {
        if (errorOut) {
            *errorOut = QStringLiteral("原文件不存在。");
        }
        return false;
    }

    const QString oldAbs = QDir::cleanPath(fi.absoluteFilePath());
    const QString targetPath = QDir::cleanPath(fi.absolutePath() + QLatin1Char('/') + trimmed);
    if (oldAbs == targetPath) {
        if (newPathOut) {
            *newPathOut = targetPath;
        }
        return true;
    }

    const bool caseOnlyRename = (QString::compare(oldAbs, targetPath, Qt::CaseInsensitive) == 0);
    if (!caseOnlyRename && QFileInfo::exists(targetPath)) {
        if (errorOut) {
            *errorOut = QStringLiteral("目标文件名已存在。");
        }
        return false;
    }

    bool ok = QFile::rename(oldAbs, targetPath);
    if (!ok && caseOnlyRename) {
        // Two-step fallback for filesystems that reject direct case-only renames
        const QString intermediate = oldAbs + QStringLiteral(".iris_case_tmp");
        if (!QFileInfo::exists(intermediate) && QFile::rename(oldAbs, intermediate)) {
            if (QFile::rename(intermediate, targetPath)) {
                ok = true;
            } else {
                QFile::rename(intermediate, oldAbs);
            }
        }
    }

    if (!ok) {
        if (errorOut) {
            *errorOut = QStringLiteral("重命名失败，文件可能正被占用或无写入权限。");
        }
        return false;
    }
    if (newPathOut) {
        *newPathOut = targetPath;
    }
    return true;
}

bool FileOperations::revealInExplorer(const QString& filePath) {
    const QString nativePath = QDir::toNativeSeparators(QFileInfo(filePath).absoluteFilePath());
    if (nativePath.isEmpty()) {
        return false;
    }
#ifdef Q_OS_WIN
    return QProcess::startDetached(
        QStringLiteral("explorer.exe"),
        QStringList{QStringLiteral("/select,") + nativePath});
#else
    return false;
#endif
}

void FileOperations::copyImageToClipboard(const QImage& image) {
    if (image.isNull()) {
        return;
    }
    if (auto* cb = QGuiApplication::clipboard()) {
        cb->setImage(image);
    }
}

void FileOperations::copyTextToClipboard(const QString& text) {
    if (auto* cb = QGuiApplication::clipboard()) {
        cb->setText(text);
    }
}

} // namespace iris
