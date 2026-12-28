#pragma once

#include "core/MediaTypes.h"

#include <QHash>
#include <QObject>
#include <QVector>
#include <atomic>
#include <memory>

namespace iris {

using PathIndex = QHash<QString, int>;

class FolderScanner : public QObject {
    Q_OBJECT

public:
    explicit FolderScanner(QObject* parent = nullptr);
    ~FolderScanner() override;

    // Synchronous natural-sorted folder scan (usable in worker thread & unit tests)
    static QVector<MediaEntry> scanDirectorySync(const QString& dirPath);
    static MediaEntry makeEntry(const QString& filePath);

    // Async scan: results arrive on the main thread via scanFinished()
    void scanAsync(const QString& dirPath, const QString& focusFilePath = QString());
    void cancel();

signals:
    void scanFinished(const QString& dirPath,
                      const QVector<iris::MediaEntry>& entries,
                      int focusIndex,
                      quint64 generation, const iris::PathIndex& paths);

private:
    std::shared_ptr<std::atomic<quint64>> m_generation = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
};

} // namespace iris
