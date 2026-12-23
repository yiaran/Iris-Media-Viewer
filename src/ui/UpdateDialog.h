#pragma once

#include "core/UpdateChecker.h"

#include <QDialog>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;

namespace iris {

class UpdateDialog : public QDialog {
    Q_OBJECT

public:
    explicit UpdateDialog(const ReleaseInfo& info, QWidget* parent = nullptr);
    ~UpdateDialog() override;

private:
    void onStartDownload();

    ReleaseInfo m_info;
    UpdateChecker m_downloader;

    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_progressBar = nullptr;
    QPushButton* m_btnDownload = nullptr;
    QPushButton* m_btnOpenPage = nullptr;
    QPushButton* m_btnSkip = nullptr;
    QPushButton* m_btnClose = nullptr;
    QString m_lastSavedPath;
};

} // namespace iris
