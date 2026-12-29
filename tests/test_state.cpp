#include "core/AppConfig.h"
#include "core/StateStore.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

using namespace iris;

class StateTest : public QObject {
    Q_OBJECT

    static QJsonObject history(const QTemporaryDir& dir) {
        QFile json(dir.filePath("playback_history.json"));
        return json.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(json.readAll()).object() : QJsonObject{};
    }

private slots:
    void contendedLocksDoNotBlockView() {
        QTemporaryDir dir;
        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(dir.path());
        QLockFile settingsLock(dir.filePath("config.lock")), historyLock(dir.filePath("playback_history.lock"));
        QVERIFY(settingsLock.tryLock());
        QVERIFY(historyLock.tryLock());
        QElapsedTimer timer;
        timer.start();
        cfg.setThemeMode(ThemeMode::Dark);
        cfg.save();
        const auto track = dir.filePath("video.avi");
        cfg.savePlaybackPosition(track, 3500, 10000);
        QTest::qWait(35);
        cfg.savePlaybackPosition(track, 5200, 10000);
        QCOMPARE(cfg.playbackPosition(track), 5200);
        QVERIFY2(timer.elapsed() < 170, "a file lock blocked the UI");
        settingsLock.unlock();
        historyLock.unlock();
        QVERIFY(cfg.flush());
        QCOMPARE(history(dir).value(track.toLower()).toInteger(), 5200);
        cfg.load();
        QCOMPARE(cfg.themeMode(), ThemeMode::Dark);
    }

    void failedBatchIsRetried() {
        QTemporaryDir dir;
        const auto storage = dir.filePath("storage");
        QFile obstacle(storage);
        QVERIFY(obstacle.open(QIODevice::WriteOnly));
        obstacle.close();
        StateStore store;
        store.reset(storage);
        store.saveSettings({{"performance/cacheBudgetMB", 192}});
        store.savePosition("video", 3000);
        QVERIFY(!store.flush());
        QVERIFY(obstacle.rename(dir.filePath("original")));
        store.savePosition("video", 4700);
        QVERIFY(store.flush());
        QCOMPARE(QSettings(storage + "/config.ini", QSettings::IniFormat).value("performance/cacheBudgetMB").toInt(), 192);
        StateStore reloaded;
        reloaded.reset(storage);
        qint64 position = -1;
        reloaded.withPosition("video", this, [&](qint64 value) { position = value; });
        QTRY_COMPARE(position, 4700);
    }

    void recentEntriesSurviveTrimmingAndClearing() {
        QTemporaryDir dir;
        StateStore store;
        store.reset(dir.path());
        for (int i=0; i<500; ++i) store.savePosition(QString::number(i), 2000+i);
        store.savePosition("0", 9999);
        store.savePosition("500", 4567);
        QVERIFY(store.flush());
        const auto result = history(dir);
        QCOMPARE(result.value("0").toInteger(), 9999);
        QVERIFY(!result.contains("1"));
        QCOMPARE(result.value("500").toInteger(), 4567);
        QCOMPARE(result.value("_iris_recent").toArray().size(), 500);
        store.clearHistory();
        store.savePosition("fresh", 3333);
        QVERIFY(store.flush());
        QVERIFY(!history(dir).contains("0"));
        QCOMPARE(history(dir).value("fresh").toInteger(), 3333);
    }

    void twoProcessesMergeDirtyFields() {
        QTemporaryDir dir;
        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(dir.path());
        cfg.setCacheBudgetMB(175);
        cfg.save();
        QVERIFY(cfg.flush());
        QProcess sibling;
        sibling.start(QCoreApplication::applicationFilePath(), {"--write-side",dir.path()});
        QVERIFY(sibling.waitForFinished(10000));
        QCOMPARE(sibling.exitCode(), 0);
        // This process still has the old budget. Saving only the theme must
        // not undo the other process's more recent choice.
        cfg.setThemeMode(ThemeMode::Light);
        cfg.save();
        cfg.savePlaybackPosition(dir.filePath("local.avi"), 35000, 120000);
        QVERIFY(cfg.flush());
        cfg.load();
        QCOMPARE(cfg.themeMode(), ThemeMode::Light);
        QCOMPARE(cfg.cacheBudgetMB(), 257);
        QCOMPARE(history(dir).value(dir.filePath("other.avi").toLower()).toInteger(), 27000);
        QCOMPARE(history(dir).value(dir.filePath("local.avi").toLower()).toInteger(), 35000);
    }

    void previousNumericHistoryIsReadOnDemand() {
        QTemporaryDir dir;
        QFile f(dir.filePath("playback_history.json"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"video\":4250}");
        f.close();
        StateStore store;
        store.reset(dir.path());
        qint64 saved = -1;
        store.withPosition("video", this, [&](qint64 ms){ saved = ms; });
        QTRY_COMPARE(saved, 4250);
        store.savePosition("video", 0);
        QCOMPARE(store.position("video"), 0);
        QVERIFY(store.flush());
        QVERIFY(history(dir).isEmpty());
    }
};

int main(int argc, char** argv) {
    QCoreApplication app(argc,argv);
    if (app.arguments().size()==3 && app.arguments()[1]=="--write-side") {
        auto& cfg=AppConfig::instance();
        const QDir dir(app.arguments()[2]);
        cfg.setStorageDirectory(dir.path());
        cfg.setCacheBudgetMB(257);
        cfg.save();
        cfg.savePlaybackPosition(dir.filePath("other.avi"), 27000, 120000);
        // Simulate a forwarded invocation: no event loop and no explicit flush.
        // The parent asserts timely exit and checks both files left on disk.
        return 0;
    }
    StateTest tests;
    return QTest::qExec(&tests,argc,argv);
}

#include "test_state.moc"
