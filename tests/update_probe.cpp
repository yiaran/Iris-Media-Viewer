// End-to-end release check. Only accepts a disposable extracted package
// with a test-only marker. Never targets a user's live installation.
#include "update/UpdatePackage.h"
#include "core/AppVersion.h"
#include "ui/UpdateDialog.h"
#include "ui/WarmHostManager.h"
#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QDebug>
#include <QTimer>
#include <QTemporaryDir>
#include "../tools/upgrade/Bridge.h"
#include <cstring>

namespace iris {
// Opt-in offline exercise of the actual post-download UI and process handoff.
// It runs inside a disposable copy, so the helper must come from the OLD package.
class UpdateProbe {
public:
    static int selfUpdate(QApplication& app) {
        const QDir root(app.applicationDirPath());
        QFile marker(root.filePath(".iris-disposable-probe"));
        const auto args = app.arguments();
        if (args.size() != 6 || !root.exists("portable.flag") || !marker.open(QIODevice::ReadOnly)
            || marker.readAll() != "test" || (args[2] != "full" && args[2] != "delta")
            || app.platformName() != "offscreen" || appinfo::compareSemVer(args[5], appinfo::currentVersion()) <= 0)
            return 3;
        marker.close();
        app.setQuitOnLastWindowClosed(false);
        WarmHostManager host(&app);
        host.openTargetWindow({}, RenderEngineMode::CpuSoftware);
        ReleaseInfo info;
        info.version = args[5];
        info.tagName = "v" + info.version;
        info.full = {"https://example.invalid/test.zip", QByteArray::fromHex(args[4].toLatin1()), QFileInfo(args[3]).size()};
        if (args[2] == "delta") info.patch = info.full;
        UpdateDialog dialog(info);
        QString error;
        dialog.m_package = UpdatePackage::create(root.absolutePath(), error);
        if (!dialog.m_package || !QFile::copy(args[3], dialog.m_package->archivePath())) return 4;
        QTimer answer;
        QObject::connect(&answer, &QTimer::timeout, &app, [&] {
            auto* box = qobject_cast<QMessageBox*>(app.activeModalWidget());
            if (!box) return;
            if (box->windowTitle() == QStringLiteral("重启并更新") && box->text().contains(info.tagName)) {
                answer.stop();
                box->button(QMessageBox::Yes)->click();
            } else {
                qCritical() << box->text();
                app.exit(12);
            }
        });
        QTimer::singleShot(18000, &app, [&] { app.exit(13); });
        QTimer::singleShot(0, &app, [&] {
            answer.start(30);
            dialog.show();
            emit dialog.m_downloader.downloadFinished(true, dialog.m_package->archivePath(), {}, false);
        });
        const int result = app.exec();
        return result || dialog.installRequested() ? result : 14;
    }
};
} // namespace iris

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--disposable-self-update")) {
        QApplication app(argc, argv);
        return iris::UpdateProbe::selfUpdate(app);
    }
    QCoreApplication app(argc, argv);
    const auto a = app.arguments();
    if (a.size() == 2 && a[1] == "--check-latest") {
        const QDir dir(app.applicationDirPath());
        if (!dir.exists(".iris-disposable-probe") || !dir.exists("portable.flag")) return 3;
        // Opt-in network check. Only request metadata and a small public checksum.
        iris::UpdateChecker checker;
        QTemporaryDir temp;
        if (!temp.isValid()) return 4;
        QObject::connect(&checker, &iris::UpdateChecker::checkFailed, &app, [&](const QString& reason, bool) {
            qCritical() << reason;
            app.exit(9);
        });
        const auto verify = [&](const QString& version) {
            qInfo() << "GitHub latest release metadata OK:" << version;
            const QString sha = QStringLiteral("https://github.com/yiaran/Iris-Media-Viewer/"
                "releases/download/v1.1.0/Iris_Portable_v1.1.0_win64.zip.sha256");
            checker.downloadAsset(sha, temp.filePath("probe.sha256"));
        };
        QObject::connect(&checker, &iris::UpdateChecker::upToDate, &app,
                         [&](const QString&, const QString& version, bool) { verify(version); });
        QObject::connect(&checker, &iris::UpdateChecker::updateAvailable, &app,
                         [&](const iris::ReleaseInfo& info, bool) { verify(info.version); });
        QObject::connect(&checker, &iris::UpdateChecker::downloadFinished, &app,
                         [&](bool ok, const QString& path, const QString& reason) {
            QFile file(path);
            if (ok && file.open(QIODevice::ReadOnly) &&
                file.readAll().toLower().contains("5a5532e4cdb7489b7aea44353e5ae325609ea6ed67d90495ca6c8b2b71eac398")) {
                qInfo() << "Release asset redirect and checksum OK";
                app.exit(0);
            } else {
                qCritical() << "Asset verification failed:" << reason;
                app.exit(10);
            }
        });
        QTimer::singleShot(42000, &app, [&] { app.exit(11); });
        QTimer::singleShot(0, &app, [&] { checker.checkLatestRelease(iris::appinfo::defaultGithubRepoSlug(), true); });
        return app.exec();
    }
    if (a.size() != 5) return 2;
    QDir target(a[1]);
    if (!target.exists(".iris-disposable-probe") || !target.exists("portable.flag") ||
        target.canonicalPath() == app.applicationDirPath()) return 3;
    if (a[2] == "bridge") {
        HMODULE payload = LoadLibraryExW(a[3].toStdWString().c_str(), nullptr,
                                        LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (!payload) return 8;
        std::wstring reason;
        const int result = iris::portable::upgradeLegacy(payload, target.absolutePath().toStdWString(), reason);
        FreeLibrary(payload);
        if (result) qCritical() << QString::fromStdWString(reason);
        return result;
    }
    QString err;
    auto pkg = iris::UpdatePackage::create(target.absolutePath(), err);
    if (!pkg) { qCritical() << err; return 4; }
    const bool local = a[2] == "local";
    const iris::UpdateAsset asset{"https://github.com", QByteArray::fromHex(a[4].toLatin1()), QFileInfo(a[3]).size()};
    if (!local && !QFile::copy(a[3],pkg->archivePath())) return 5;
    if (local ? !pkg->stageLocal(a[3], err) :
        !pkg->stageArchive(asset, iris::appinfo::currentVersion(), a[2]=="delta", err)) {
        qCritical() << err;
        return 6;
    }
    if (!pkg->launch(err)) { qCritical() << err; return 7; }
    qInfo() << "Verified and handed off";
    return 0;
}
