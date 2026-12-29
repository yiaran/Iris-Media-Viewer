#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace iris {

class UpdateChecker;
class ImageCache;

class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(const QString& activeRenderBackend,
                            ImageCache& cache,
                            QWidget* parent = nullptr);

signals:
    void settingsApplied();
    void cacheCleared();

private:
    void applyAndClose();
    void refreshAssocStatus();

    QComboBox* m_themeCombo = nullptr;
    QComboBox* m_wheelCombo = nullptr;
    QCheckBox* m_filmstripDefaultCheck = nullptr;
    QCheckBox* m_confirmOverwriteCheck = nullptr;

    QComboBox* m_renderCombo = nullptr;
    QCheckBox* m_residentCheck = nullptr;
    QCheckBox* m_autoStartCheck = nullptr;
    bool m_initialAutoStart = false;
    QComboBox* m_windowBehaviorCombo = nullptr;
    QSpinBox* m_cacheSpin = nullptr;
    QLabel* m_cacheUsageLabel = nullptr;

    QLabel* m_assocStatusLabel = nullptr;
    QCheckBox* m_assocImgCheck = nullptr;
    QCheckBox* m_assocVidCheck = nullptr;
    QCheckBox* m_assocAudCheck = nullptr;

    QLineEdit* m_repoSlugEdit = nullptr;
    QCheckBox* m_autoUpdateCheck = nullptr;
    QPushButton* m_btnCheckUpdate = nullptr;
    QLabel* m_updateStatusLabel = nullptr;
    UpdateChecker* m_updateChecker = nullptr;
};

} // namespace iris
