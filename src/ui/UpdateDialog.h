#pragma once

#include "core/UpdateChecker.h"

#include <QDialog>
#include <memory>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;

namespace iris {

class UpdatePackage;

class UpdateDialog : public QDialog {
    Q_OBJECT

public:
    explicit UpdateDialog(const ReleaseInfo& info, QWidget* parent = nullptr);
    ~UpdateDialog() override;
    bool installRequested() const { return m_installRequested; }

private:
    friend class MainWindowTest;
    friend class UpdateProbe;
    void onStartDownload();
    void startInstall();
    void verifyDownload();
    void showFailure(const QString& error, bool canceled = false);
    void setBusy(bool busy, const QString& message);

    ReleaseInfo m_info;
    UpdateChecker m_downloader;

    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_progressBar = nullptr;
    QPushButton* m_btnDownload = nullptr;
    QPushButton* m_btnOpenPage = nullptr;
    QPushButton* m_btnSkip = nullptr;
    QPushButton* m_btnClose = nullptr;
    QPushButton* m_btnInstall = nullptr;
    std::shared_ptr<UpdatePackage> m_package;
    bool m_installRequested = false;
    bool m_usePatch = false;
};

} // namespace iris
