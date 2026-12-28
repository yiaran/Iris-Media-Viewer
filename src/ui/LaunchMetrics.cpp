#include "ui/LaunchMetrics.h"
#include "ui/MainWindow.h"

#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <QTimer>

#ifdef Q_OS_WIN
#include "core/HostPipe.h"
#include <psapi.h>
#endif

namespace iris {

LaunchMetrics::LaunchMetrics(MainWindow* window, const QString& logPath, QElapsedTimer timer, bool cold)
    : QObject(window), m_clock(timer), m_path(logPath), m_cold(cold) {
    connect(window, &MainWindow::imageDecoded, this, [this](qint64, bool preview, bool hit) {
        if (m_firstDecoded < 0) {
            m_firstDecoded = m_clock.elapsed();
            m_preview = preview;
            m_hit = hit;
        }
        if (!preview) {
            m_fullReady = m_clock.elapsed();
            if (m_firstPaint >= 0) finish(QStringLiteral("ok"));
        }
    });
    connect(window, &MainWindow::contentPresented, this, [this] {
        if (m_firstPaint >= 0) return;
        m_firstPaint = m_clock.elapsed();
#ifdef Q_OS_WIN
        const auto now = ipc::preciseTickMs();
        if (m_launcherTick && now >= m_launcherTick) m_warmTotal = qint64(now - m_launcherTick);
#endif
        if (!m_preview || m_fullReady >= 0) finish(QStringLiteral("ok"));
        else if (m_upgradeFailed) finish(QStringLiteral("previewOnly"));
    });
    connect(window, &MainWindow::contentFailed, this, [this] { finish(QStringLiteral("failed")); });
    connect(window, &MainWindow::upgradeFailed, this, [this] {
        m_upgradeFailed = true;
        if (m_firstPaint >= 0) finish(QStringLiteral("previewOnly"));
    });
    connect(window, &MainWindow::targetRequested, this, [this] {
        if (m_open >= 0) finish(QStringLiteral("superseded"));
    });
    QTimer::singleShot(30000, this, [this] { finish(QStringLiteral("timeout")); });
}

void LaunchMetrics::setColdStart(qint64 appInit, qint64 windowCtor) {
    m_appInit = appInit;
    m_windowCtor = windowCtor;
}

void LaunchMetrics::setWarmStart(quint64 launcherTick, bool standby) {
    m_launcherTick = launcherTick;
    m_standby = standby;
}

void LaunchMetrics::opened(bool emptyTarget) {
    m_open = m_clock.elapsed();
    if (emptyTarget) finish(QStringLiteral("noTarget"));
}

void LaunchMetrics::finish(const QString& status) {
    if (m_finished) return;
    m_finished = true;
    // Never write a log or quit synchronously inside paintEvent / frameSwapped.
    disconnect(parent(), nullptr, this, nullptr);
    QTimer::singleShot(0, this, [this, status] {
        writeLog(status);
        deleteLater();
    });
}

void LaunchMetrics::writeLog(const QString& status) {
    QFile file(m_path);
    const bool opened = file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    if (opened) {
        QTextStream out(&file);
        out << "status=" << status << "\n";
        if (m_cold) {
            out << "appInitMs=" << m_appInit << "\nwindowCtorMs=" << m_windowCtor << "\n";
        } else {
            out << "warmLaunchTotalMs=" << m_warmTotal << "\nusedStandbyWindow=" << int(m_standby) << "\n";
        }
        out << "openTargetMs=" << m_open << "\nfirstDecodedMs=" << m_firstDecoded
            << "\nfirstPaintReadyMs=" << m_firstPaint << "\nfullImageReadyMs=" << m_fullReady
            << "\ncacheHit=" << int(m_hit) << "\nfirstWasPreview=" << int(m_preview) << "\n";
#ifdef Q_OS_WIN
        PROCESS_MEMORY_COUNTERS_EX memory{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
            out << "workingSetBytes=" << memory.WorkingSetSize << "\nprivateBytes=" << memory.PrivateUsage
                << "\npeakWorkingSetBytes=" << memory.PeakWorkingSetSize << "\npeakCommitBytes=" << memory.PeakPagefileUsage << "\n";
        }
#endif
    }
    if (m_cold) {
        const bool success = status == QStringLiteral("ok") || status == QStringLiteral("noTarget");
        QCoreApplication::exit(opened && success ? 0 : 1);
    }
}

} // namespace iris
