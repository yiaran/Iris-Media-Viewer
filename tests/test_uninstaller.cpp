#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#include "core/IrisRegistrySpec.h"
#endif

// Only use a copy inside a fresh temporary directory. Never touch registry,
// non-portable settings, an installed executable or an existing package.
class UninstallerTest : public QObject {
    Q_OBJECT
    static void put(const QString& path, const QByteArray& bytes) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(bytes), bytes.size());
    }
    static QByteArray checksum(const QString& path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return {};
        return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex().toUpper();
    }

private slots:
#ifdef Q_OS_WIN
    void processOwnership_data() {
        QTest::addColumn<bool>("sameInstall");
        QTest::newRow("other-installation-left-alone") << false;
        QTest::newRow("cancel-keeps-configuration") << true;
    }

    void processOwnership() {
        QFETCH(bool, sameInstall);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.filePath("app"));
        QVERIFY(QDir().mkpath(dir.path()));
        const auto copy = dir.filePath("Uninstall.exe");
        const QString executable = sameInstall ? dir.filePath("IrisHost.exe") : tmp.filePath("IrisHost.exe");
        QVERIFY(QFile::copy(QString::fromUtf8(IRIS_UNINSTALLER_PATH), copy));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), executable));
        put(dir.filePath("IrisData/config.ini"), "protected");
        put(dir.filePath("portable.flag"), {});
        QProcess host;
        host.start(executable, {QStringLiteral("--simulate-cancel")});
        QVERIFY(host.waitForReadyRead(5000));
        QVERIFY(host.readAllStandardOutput().contains("ready"));

        QProcess child;
        child.start(copy, {"--silent", "--no-registry", "--keep-files"});
        QVERIFY(child.waitForFinished(6000));
        QCOMPARE(child.exitCode(), sameInstall ? 1 : 0);
        QCOMPARE(dir.exists("portable.flag"), sameInstall);
        QCOMPARE(dir.exists("IrisData/config.ini"), sameInstall);
        QVERIFY(host.state() == QProcess::NotRunning || host.waitForFinished(5000));
        QCOMPARE(host.exitStatus(), QProcess::NormalExit);
        QCOMPARE(host.exitCode(), sameInstall ? 11 : 0);
    }
#endif

    void scopedCleanup_data() {
        QTest::addColumn<bool>("keep");
        QTest::addColumn<bool>("badManifest");
        QTest::newRow("keep-portable") << true << false;
        QTest::newRow("remove-portable") << false << false;
        QTest::newRow("reject-traversal") << true << true;
    }

    void scopedCleanup() {
        QFETCH(bool, keep);
        QFETCH(bool, badManifest);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto root = tmp.filePath(QStringLiteral("测试 (%folder%) & viewer"));
        QVERIFY(QDir().mkpath(root));
        const QDir dir(root);
        const auto copy = dir.filePath("Uninstall.exe");
        const auto built = QString::fromUtf8(IRIS_UNINSTALLER_PATH);
        QVERIFY2(QFile::copy(built, copy), qPrintable(built));
        put(dir.filePath("Iris.exe"), "launcher");
        put(dir.filePath("IrisHost.exe"), "host");
        put(dir.filePath("styles/plugin.dll"), "owned");
        put(dir.filePath("Qt6Core.dll"), "original");
        QByteArray manifest;
        for (auto name : {"Iris.exe", "IrisHost.exe", "Uninstall.exe", "styles\\plugin.dll", "Qt6Core.dll"}) {
            const auto hash = checksum(dir.filePath(QDir::fromNativeSeparators(name)));
            QCOMPARE(hash.size(), 64);
            manifest += hash + "  " + name + "\r\n";
        }
        put(dir.filePath("styles/memo.txt"), "private");
        put(dir.filePath("Qt6Unrelated.dll"), "private");
        put(dir.filePath("Qt6Core.dll"), "updated");
        put(dir.filePath("portable.flag"), {});
        put(dir.filePath("IrisData/config.ini"), "local");
        put(dir.filePath("IrisData/notes.txt"), "private");
        put(tmp.filePath("outside.dll"), "outside");
        if (badManifest) manifest += checksum(tmp.filePath("outside.dll")) + "  ..\\outside.dll\r\n";
        put(dir.filePath("iris-payload.sha256"), manifest);

        QProcess child;
        child.setWorkingDirectory(tmp.path());
        QStringList args{"--silent", "--no-registry"};
        if (keep) args << "--keep-config";
        child.start(copy, args);
        QVERIFY(child.waitForFinished(35000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), badManifest ? 1 : 0);
        QCOMPARE(dir.exists("portable.flag"), keep);
        QCOMPARE(dir.exists("IrisData/config.ini"), keep);
        QCOMPARE(dir.exists("Iris.exe"), badManifest);
        QCOMPARE(dir.exists("IrisHost.exe"), badManifest);
        QCOMPARE(dir.exists("styles/plugin.dll"), badManifest);
        QTRY_COMPARE_WITH_TIMEOUT(dir.exists("Uninstall.exe"), badManifest, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(dir.exists("iris-payload.sha256"), badManifest, 10000);
        QVERIFY(dir.exists("Qt6Core.dll"));
        QVERIFY(dir.exists("Qt6Unrelated.dll"));
        QVERIFY(dir.exists("styles/memo.txt"));
        QVERIFY(dir.exists("IrisData/notes.txt"));
        QVERIFY(QFile::exists(tmp.filePath("outside.dll")));
    }
};

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (app.arguments().contains("--simulate-cancel")) {
        const auto pid = std::to_wstring(GetCurrentProcessId());
        HANDLE request = CreateEventW(nullptr, FALSE, FALSE, (iris::regspec::kExitEvent + pid).c_str());
        HANDLE declined = CreateEventW(nullptr, FALSE, FALSE, (iris::regspec::kExitDeclined + pid).c_str());
        if (!request || !declined) return 2;
        std::puts("ready");
        std::fflush(stdout);
        const bool asked = WaitForSingleObject(request, 2000) == WAIT_OBJECT_0;
        if (asked) {
            SetEvent(declined);
            Sleep(200);
        }
        CloseHandle(request);
        CloseHandle(declined);
        return asked ? 11 : 0;
    }
#endif
    UninstallerTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_uninstaller.moc"
