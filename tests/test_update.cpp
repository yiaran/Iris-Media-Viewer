#include "core/AppVersion.h"
#include "core/UpdateChecker.h"
#include "update/UpdatePackage.h"
#include "update/PortableFiles.h"
#include <QtTest>
#include <QTemporaryDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <windows.h>
#include <fstream>
#include <vector>

using namespace iris;
namespace p = iris::portable;
namespace fs = std::filesystem;

class UpdateTest : public QObject {
    Q_OBJECT
    static void write(const fs::path& file, const std::string& data) {
        fs::create_directories(file.parent_path());
        std::ofstream output(file, std::ios::binary);
        output << data;
        QVERIFY(output.good());
    }
    static QByteArray contents(const fs::path& path) {
        QFile f(QString::fromStdWString(path.wstring()));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
    }
    static QJsonObject release() {
        const QString slug = QStringLiteral("https://github.com/") + appinfo::defaultGithubRepoSlug();
        const QString tag = QStringLiteral("v99.1.0");
        const auto asset = [&](const QString& name, int size) {
            return QJsonObject{{"name", name}, {"size", size}, {"state", "uploaded"},
                {"browser_download_url", slug + "/releases/download/" + tag + "/" + name},
                {"digest", "sha256:" + QString(64, QLatin1Char('a'))}};
        };
        return {{"html_url", slug + "/releases/tag/" + tag}, {"tag_name", tag},
                {"assets", QJsonArray{asset("Iris_Update_v" + appinfo::currentVersion() + "_to_" + tag + "_win64.zip", 1234),
                                     asset("Iris_Portable_" + tag + "_win64.zip", 50000)}}};
    }
    static ReleaseInfo parse(const QJsonObject& obj) {
        ReleaseInfo info;
        UpdateChecker::parseLatestReleaseJson(QJsonDocument(obj).toJson(), info);
        return info;
    }
private slots:
    void trustedAssetsOnly() {
        auto obj = release();
        const auto good = parse(obj);
        QVERIFY(good.full.valid());
        QVERIFY(good.patch.valid());
        QCOMPARE(good.patch.bytes, 1234);
        QCOMPARE(good.assetName, QStringLiteral("Iris_Portable_v99.1.0_win64.zip"));
        obj["html_url"] = "https://github.com/elsewhere/Iris/releases/tag/v99.1.0";
        QVERIFY(!parse(obj).full.valid());
        for (const auto& flag : {"draft","prerelease"}) {
            obj = release(); obj[flag] = true;
            QVERIFY(!parse(obj).full.valid());
        }
        for (const auto& key : {"digest","state","browser_download_url","size"}) {
            obj = release();
            auto assets = obj["assets"].toArray();
            auto full = assets[1].toObject(); full.remove(key);
            assets[1] = full; obj["assets"] = assets;
            const auto result = parse(obj);
            QVERIFY(!result.full.valid() && !result.patch.valid());
        }
        obj = release();
        obj["assets"] = QJsonArray{obj["assets"].toArray().first()};
        QVERIFY(parse(obj).assetName.isEmpty());
    }
    void cancelClosesTemporaryFileBeforeNotification() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UpdateChecker checker;
        QSignalSpy finished(&checker, &UpdateChecker::downloadFinished);
        const auto path = dir.filePath("download.zip");
        write(path.toStdWString(), "original");
        connect(&checker, &UpdateChecker::downloadFinished, this, [&](bool ok, const QString&, const QString&, bool canceled) {
            QVERIFY(!ok && canceled);
            QVERIFY(!checker.isDownloading());
            QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{"download.zip"});
            QCOMPARE(contents(path.toStdWString()), QByteArray("original"));
        });
        checker.downloadAsset(QStringLiteral("https://127.0.0.1:1/"), path, 20000);
        checker.cancelDownload();
        QTRY_COMPARE(finished.count(), 1);
    }
    void manifestBoundaries() {
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const fs::path root(dir.path().toStdWString());
        const auto hash = std::string(64, 'A') + "  ";
        const auto basic = hash + "Iris.exe\r\n" + hash + "IrisHost.exe\r\n" + hash + "Uninstall.exe\r\n";
        p::Manifest files;
        write(root / p::kManifest, basic + hash + "styles\\plugin.dll\n");
        QVERIFY(p::readManifest(root, files));
        for (const auto& invalid : std::vector<std::string>{"..\\file.dll", "styles\\..\\file.dll", "IrisData\\me.dll", "portable.flag",
                "notes.txt", "C:\\dir.dll", "imageformats\\con.dll", "file.dll:ads", "Iris.exe",
                "styles\\my.dll\n" + hash + "styles\\MY.dll"}) {
            write(root / p::kManifest, basic + hash + invalid + "\n");
            QVERIFY2(!p::readManifest(root, files), invalid.c_str());
        }
    }
    void badArchiveNeverWritesComponents() {
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const fs::path root(dir.path().toStdWString());
        write(root / p::kManifest, "not a valid manifest");
        QString error;
        auto package = UpdatePackage::create(dir.path(), error);
        QVERIFY(package);
        const auto bad = QByteArray("bad zip");
        write(package->archivePath().toStdWString(), bad.toStdString());
        UpdateAsset asset{QStringLiteral("https://github.com"), QByteArray(32, 'x'), bad.size()};
        QVERIFY(!package->stageArchive(asset, "99.1.0", false, error));
        QVERIFY(error.contains("SHA-256"));
        asset.sha256 = QCryptographicHash::hash(bad, QCryptographicHash::Sha256);
        QVERIFY(!package->stageArchive(asset, "99.1.0", false, error));
        package.reset();
        QCOMPARE(fs::directory_iterator(root)->path().filename().wstring(), std::wstring(p::kManifest));
        QCOMPARE(contents(root / p::kManifest), QByteArray("not a valid manifest"));
    }
    void transaction_data() {
        QTest::addColumn<int>("scenario");
        QTest::newRow("replace-add-retire") << 0;
        QTest::newRow("failure-after-replacement") << 1;
        QTest::newRow("failed-restart-rolls-back") << 2;
        QTest::newRow("unrelated-collision") << 3;
        QTest::newRow("modified-original") << 4;
    }
    void transaction() {
        QFETCH(int, scenario);
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const fs::path root(dir.path().toStdWString());
        const auto stage = root / L".iris-update-0123456789abcdef0123456789abcdef";
        const auto next = stage / L"next";
        p::Plan plan;
        for (const auto* name : {L"Iris.exe",L"IrisHost.exe",L"Uninstall.exe",L"styles\\retired.dll"}) {
            write(root / name, "old");
            plan.before[name] = p::sha256(root / name);
        }
        for (const auto* name : {L"Iris.exe",L"IrisHost.exe",L"Uninstall.exe",L"styles\\new.dll"}) {
            write(next / name, "new");
            plan.after[name] = p::sha256(next / name);
        }
        write(root / p::kManifest, "old list"); plan.oldDigest = p::sha256(root / p::kManifest);
        write(next / p::kManifest, "new list"); plan.newDigest = p::sha256(next / p::kManifest);
        write(root / L"IrisData/config.ini", "settings");
        write(root / L"portable.flag", "");
        write(root / L"styles/notes.txt", "memo");
        const auto lockedPath = root / L"IrisHost.exe";
        HANDLE handle = INVALID_HANDLE_VALUE;
        if (scenario == 1) {
            handle = CreateFileW(lockedPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            QVERIFY(handle != INVALID_HANDLE_VALUE);
        }
        if (scenario == 3) write(root / L"styles/new.dll", "user");
        if (scenario == 4) write(lockedPath, "edited");
        std::wstring error;
        const bool ok = p::install(stage, plan, error);
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        QCOMPARE(ok, scenario == 0 || scenario == 2);
        if (scenario == 1) QCOMPARE(contents(root / L"Iris.exe"), QByteArray("new"));
        if (scenario != 0 && scenario != 4) QVERIFY(p::rollback(stage, plan));
        p::discard(stage, plan);
        QCOMPARE(contents(root / L"Iris.exe"), scenario == 0 ? "new" : "old");
        QCOMPARE(contents(root / p::kManifest), scenario == 0 ? "new list" : "old list");
        QCOMPARE(contents(lockedPath), scenario == 4 ? "edited" : scenario == 0 ? "new" : "old");
        QCOMPARE(fs::exists(root / L"styles/retired.dll"), scenario != 0);
        if (scenario == 3) QCOMPARE(contents(root / L"styles/new.dll"), QByteArray("user"));
        else QCOMPARE(fs::exists(root / L"styles/new.dll"), scenario == 0);
        QCOMPARE(contents(root / L"IrisData/config.ini"), QByteArray("settings"));
        QCOMPARE(contents(root / L"styles/notes.txt"), QByteArray("memo"));
        QVERIFY(fs::exists(root / L"portable.flag"));
    }
};
QTEST_GUILESS_MAIN(UpdateTest)
#include "test_update.moc"
