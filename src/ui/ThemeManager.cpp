#include "ui/ThemeManager.h"

#include "core/WinIntegration.h"

#include <QApplication>
#include <QFile>
#include <QGuiApplication>
#include <QStyleHints>
#include <QWidget>

namespace iris {

ThemeManager& ThemeManager::instance() {
    static ThemeManager s_instance;
    return s_instance;
}

ThemeManager::ThemeManager() {
    if (auto* hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme) {
            if (m_mode == ThemeMode::System) {
                applyTheme(ThemeMode::System);
            }
        });
    }
}

bool ThemeManager::resolveDark(ThemeMode mode) const {
    if (mode == ThemeMode::Dark) {
        return true;
    }
    if (mode == ThemeMode::Light) {
        return false;
    }
    if (auto* hints = QGuiApplication::styleHints()) {
        return hints->colorScheme() != Qt::ColorScheme::Light;
    }
    return true;
}

void ThemeManager::applyTheme(ThemeMode mode) {
    const bool nextDark = resolveDark(mode);
    if (m_appliedOnce && m_mode == mode && m_isDark == nextDark) {
        return;
    }
    m_mode = mode;
    m_isDark = nextDark;
    m_appliedOnce = true;

    const QString qssPath = m_isDark
        ? QStringLiteral(":/styles/dark.qss")
        : QStringLiteral(":/styles/light.qss");

    QFile file(qssPath);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (auto* app = qobject_cast<QApplication*>(QCoreApplication::instance())) {
            QByteArray style = file.readAll();
            QFile controls(QStringLiteral(":/styles/controls.qss"));
            if (controls.open(QIODevice::ReadOnly)) style += '\n' + controls.readAll();
            app->setStyleSheet(QString::fromUtf8(style));
        }
    }

    applyToAllWindows();
    emit themeChanged(m_isDark);
}

void ThemeManager::registerWindow(QWidget* window) {
    if (!window) {
        return;
    }
    m_windows.append(window);
    WinIntegration::applyDarkTitleBar(window, m_isDark);
}

void ThemeManager::applyToAllWindows() {
    for (int i = m_windows.size() - 1; i >= 0; --i) {
        if (m_windows[i].isNull()) {
            m_windows.removeAt(i);
            continue;
        }
        WinIntegration::applyDarkTitleBar(m_windows[i].data(), m_isDark);
    }
}

} // namespace iris
