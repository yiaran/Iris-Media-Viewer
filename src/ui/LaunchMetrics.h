#pragma once

#include <QElapsedTimer>
#include <QObject>

namespace iris {

class MainWindow;

// Allocated only when the caller requested a benchmark log. All times share one clock.
class LaunchMetrics final : public QObject {
public:
    LaunchMetrics(MainWindow* window, const QString& logPath, QElapsedTimer timer, bool cold);
    void setColdStart(qint64 appInit, qint64 windowCtor);
    void setWarmStart(quint64 launcherTick, bool standby);
    void opened(bool emptyTarget);

private:
    void finish(const QString& status);
    void writeLog(const QString& status);

    QElapsedTimer m_clock;
    QString m_path;
    bool m_cold;
    bool m_finished = false;
    bool m_standby = false;
    bool m_preview = false;
    bool m_hit = false;
    bool m_upgradeFailed = false;
    quint64 m_launcherTick = 0;
    qint64 m_appInit = -1;
    qint64 m_windowCtor = -1;
    qint64 m_open = -1;
    qint64 m_firstDecoded = -1;
    qint64 m_fullReady = -1;
    qint64 m_firstPaint = -1;
    qint64 m_warmTotal = -1;
};

} // namespace iris
