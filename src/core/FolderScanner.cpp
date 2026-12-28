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

static QVector<MediaEntry> scanDirectory(const QString& dirPath,
                                          const std::atomic<quint64>* generation, quint64 expected) {
    const auto canceled = [&]() { return generation && generation->load(std::memory_order_relaxed) != expected; };
    QVector<MediaEntry> results;
    QDir dir(dirPath);
    if (!dir.exists()) {
        return results;
    }

    QDirIterator it(dirPath, QDir::Files | QDir::Readable | QDir::NoDotAndDotDot);
    while (it.hasNext()) {
        if (canceled()) return {};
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

    if (canceled()) return {};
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

QVector<MediaEntry> FolderScanner::scanDirectorySync(const QString& dirPath) {
    return scanDirectory(dirPath, nullptr, 0);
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
        QVector<MediaEntry> entries = scanDirectory(cleanDir, genToken.get(), gen);
        if (!alive->load(std::memory_order_acquire) || genToken->load(std::memory_order_relaxed) != gen) {
            return;
        }

        PathIndex paths;
        paths.reserve(entries.size());
        for (int i = 0; i < entries.size(); ++i) {
            if (genToken->load(std::memory_order_relaxed) != gen) return;
            paths.insert(entries.at(i).filePath.toLower(), i);
        }
        const int focusIdx = paths.value(cleanFocus, -1);

        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, alive, genToken, cleanDir, entries = std::move(entries), paths = std::move(paths), focusIdx, gen]() {
                    if (self && alive->load(std::memory_order_acquire) &&
                        genToken->load(std::memory_order_relaxed) == gen) {
                        emit self->scanFinished(cleanDir, entries, focusIdx, gen, paths);
                    }
                },
                Qt::QueuedConnection);
        }
    });
}

} // namespace iris
