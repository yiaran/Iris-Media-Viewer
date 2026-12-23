#pragma once

#include "core/AppConfig.h"

#include <QObject>
#include <QPointer>
#include <QVector>

class QWidget;

namespace iris {

class ThemeManager : public QObject {
    Q_OBJECT

public:
    static ThemeManager& instance();

    void applyTheme(ThemeMode mode);
    void registerWindow(QWidget* window);
    bool isDarkActive() const { return m_isDark; }
    ThemeMode currentMode() const { return m_mode; }

signals:
    void themeChanged(bool isDark);

private:
    ThemeManager();
    bool resolveDark(ThemeMode mode) const;
    void applyToAllWindows();

    ThemeMode m_mode = ThemeMode::System;
    bool m_isDark = true;
    bool m_appliedOnce = false;
    QVector<QPointer<QWidget>> m_windows;
};

} // namespace iris
