#include "core/FolderScanner.h"

#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QThreadPool>
#include <algorithm>

namespace iris {

FolderScanner::FolderScanner(QObject* parent)
    : QObject(parent) {
    qRegisterMetaType<QVector<iris::MediaEntry>>("QVector<iris::MediaEntry>");
}

FolderScanner::~FolderScanner() {
    m_alive->store(false, std::memory_order_release);
    m_generation->fetch_add(1, std::memory_order_relaxed);
}

MediaEntry FolderScanner::makeEntry(const QString& filePath) {
    QFileInfo fi(filePath);
    MediaEntry entry;
    entry.filePath = QDir::cleanPath(fi.absoluteFilePath());
    entry.fileName = fi.fileName();
    entry.kind = MediaTypes::detectKind(entry.filePath, false);
    entry.fileSize = fi.size();
    entry.lastModified = fi.lastModified();
    return entry;
}

QVector<MediaEntry> FolderScanner::scanDirectorySync(const QString& dirPath) {
    QVector<MediaEntry> results;
    QDir dir(dirPath);
    if (!dir.exists()) {
        return results;
    }

    QDirIterator it(dirPath, QDir::Files | QDir::Readable | QDir::NoDotAndDotDot);
    while (it.hasNext()) {
        const QString fullPath = it.next();
        const MediaKind kind = MediaTypes::detectKind(fullPath, false);
        if (kind == MediaKind::Unknown) {
            continue;
        }
        const QFileInfo fi = it.fileInfo();
        MediaEntry entry;
        entry.filePath = QDir::cleanPath(fi.absoluteFilePath());
        entry.fileName = fi.fileName();
        entry.kind = kind;
        entry.fileSize = fi.size();
        entry.lastModified = fi.lastModified();
        results.append(std::move(entry));
    }

    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(results.begin(), results.end(), [&collator](const MediaEntry& a, const MediaEntry& b) {
        const int cmp = collator.compare(a.fileName, b.fileName);
        if (cmp != 0) {
            return cmp < 0;
        }
        return a.fileName < b.fileName;
    });

    return results;
}

void FolderScanner::cancel() {
    m_generation->fetch_add(1, std::memory_order_relaxed);
}

void FolderScanner::scanAsync(const QString& dirPath, const QString& focusFilePath) {
    const quint64 gen = m_generation->fetch_add(1, std::memory_order_relaxed) + 1;
    const QString cleanDir = QDir::cleanPath(dirPath);
    const QString cleanFocus = focusFilePath.isEmpty()
        ? QString()
        : QDir::cleanPath(QFileInfo(focusFilePath).absoluteFilePath()).toLower();

    QPointer<FolderScanner> self(this);
    auto genToken = m_generation;
    auto alive = m_alive;

    QThreadPool::globalInstance()->start([self, genToken, alive, cleanDir, cleanFocus, gen]() {
        if (!alive->load(std::memory_order_acquire) || genToken->load(std::memory_order_relaxed) != gen) {
            return;
        }
        QVector<MediaEntry> entries = scanDirectorySync(cleanDir);
        if (!alive->load(std::memory_order_acquire) || genToken->load(std::memory_order_relaxed) != gen) {
            return;
        }

        int focusIdx = -1;
        if (!cleanFocus.isEmpty()) {
            for (int i = 0; i < entries.size(); ++i) {
                if (entries[i].filePath.toLower() == cleanFocus) {
                    focusIdx = i;
                    break;
                }
            }
        }

        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, alive, genToken, cleanDir, entries = std::move(entries), focusIdx, gen]() {
                    if (self && alive->load(std::memory_order_acquire) &&
                        genToken->load(std::memory_order_relaxed) == gen) {
                        emit self->scanFinished(cleanDir, entries, focusIdx, gen);
                    }
                },
                Qt::QueuedConnection);
        }
    });
}

} // namespace iris
