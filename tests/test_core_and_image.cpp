#include "core/AppConfig.h"
#include "core/AppVersion.h"
#include "core/FileOperations.h"
#include "core/FolderScanner.h"
#include "core/MediaTypes.h"
#include "core/UpdateChecker.h"
#include "core/WinIntegration.h"
#include "image/AnimationStream.h"
#include "image/EditCommands.h"
#include "image/ImageCache.h"
#include "image/ImageLoader.h"
#include "image/ImageMetadata.h"
#include "image/ImageProcessor.h"
#include "image/WicImageDecoder.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace iris;

class IrisCoreAndImageTest : public QObject {
    Q_OBJECT

private:
    static QImage makeTestPhoto(int w, int h) {
        QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
        img.fill(QColor(40, 80, 140));
        QPainter p(&img);
        p.fillRect(0, 0, w / 2, h / 2, QColor(220, 90, 60));
        p.fillRect(w / 2, h / 2, w / 2, h / 2, QColor(70, 190, 120));
        p.end();
        return img;
    }

private slots:
#ifdef Q_OS_WIN
    void windowsCommandsBelongToOneDirectory() {
        const auto command = QStringLiteral("\"D:\\旧版 Iris\\IrisHost.exe\" --background --delay-ms 12000");
        QVERIFY(WinIntegration::commandTargets(command, "d:/旧版 Iris/IRISHOST.exe"));
        QVERIFY(!WinIntegration::commandTargets(command, "d:/新版 Iris/IrisHost.exe"));
        QVERIFY(!WinIntegration::commandTargets(command, "d:/旧版 Iris/Iris.exe"));
        QVERIFY(!WinIntegration::commandTargets("IrisHost.exe --background", "d:/旧版 Iris/IrisHost.exe"));
        QVERIFY(!WinIntegration::commandTargets({}, "d:/旧版 Iris/IrisHost.exe"));
        const auto launch = QStringLiteral("\"E:\\测试目录\\Iris.exe\" \"%1\"");
        QVERIFY(WinIntegration::commandTargets(launch, "e:/测试目录/Iris.exe"));
        QVERIFY(!WinIntegration::commandTargets(launch, "e:/测试目录2/Iris.exe"));
    }
#endif
    void testMediaTypeDetectionAndFormatting() {
        QCOMPARE(MediaTypes::detectKind("photo.JPG"), MediaKind::Image);
        QCOMPARE(MediaTypes::detectKind("photo.heic"), MediaKind::Image);
        QCOMPARE(MediaTypes::detectKind("photo.avif"), MediaKind::Image);
        QCOMPARE(MediaTypes::detectKind("vector.SVG"), MediaKind::VectorImage);
        QCOMPARE(MediaTypes::detectKind("anim.gif"), MediaKind::AnimatedImage);
        QCOMPARE(MediaTypes::detectKind("clip.mp4"), MediaKind::Video);
        QCOMPARE(MediaTypes::detectKind("movie.mkv"), MediaKind::Video);
        QCOMPARE(MediaTypes::detectKind("song.flac"), MediaKind::Audio);
        QCOMPARE(MediaTypes::detectKind("readme.txt"), MediaKind::Unknown);

        QCOMPARE(MediaTypes::formatDurationMs(65000), QStringLiteral("01:05"));
        QCOMPARE(MediaTypes::formatDurationMs(3661000), QStringLiteral("1:01:01"));
        QCOMPARE(MediaTypes::formatFileSize(512), QStringLiteral("512 B"));
        QCOMPARE(MediaTypes::formatFileSize(2048), QStringLiteral("2.0 KB"));
    }

    void testNaturalFolderSorting() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QStringList names = {"img10.png", "img2.png", "img1.png", "clip.mp4", "song.mp3", "notes.txt"};
        for (const QString& n : names) {
            QFile f(dir.filePath(n));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("stub");
        }

        const auto entries = FolderScanner::scanDirectorySync(dir.path());
        QCOMPARE(entries.size(), 5); // excludes notes.txt

        QStringList imgOrder;
        for (const auto& e : entries) {
            if (MediaTypes::isImageKind(e.kind)) {
                imgOrder << e.fileName;
            }
        }
        QCOMPARE(imgOrder, QStringList({"img1.png", "img2.png", "img10.png"}));
    }

    void testAppConfigAndPlaybackHistoryPersistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(dir.path());
        cfg.setThemeMode(ThemeMode::Light);
        cfg.setRenderEngineMode(RenderEngineMode::CpuSoftware);
        cfg.setWheelActionMode(WheelActionMode::Navigate);
        cfg.setCacheBudgetMB(512);
        cfg.save();

        // Mutate in memory then reload from disk
        cfg.setThemeMode(ThemeMode::Dark);
        cfg.setCacheBudgetMB(128);
        cfg.load();

        QCOMPARE(cfg.themeMode(), ThemeMode::Light);
        QCOMPARE(cfg.renderEngineMode(), RenderEngineMode::CpuSoftware);
        QCOMPARE(cfg.wheelActionMode(), WheelActionMode::Navigate);
        QCOMPARE(cfg.cacheBudgetMB(), 512);

        const QString fakeVideo = dir.filePath("movie.mp4");
        cfg.savePlaybackPosition(fakeVideo, 45000, 120000);
        QCOMPARE(cfg.playbackPosition(fakeVideo), 45000);

        // Near end should auto-clear resume marker
        cfg.savePlaybackPosition(fakeVideo, 119000, 120000);
        QCOMPARE(cfg.playbackPosition(fakeVideo), 0);
    }

    void testImageProcessorAndEditDocumentUndoRedo() {
        QImage src = makeTestPhoto(400, 300);

        EditDocument doc;
        doc.load(src, QStringLiteral("dummy.png"));
        QVERIFY(!doc.isDirty());

        // Crop
        doc.applyCrop(QRect(50, 50, 200, 150));
        QCOMPARE(doc.baseImage().size(), QSize(200, 150));
        QVERIFY(doc.isDirty());

        // Rotate 90 CW
        doc.applyRotate90(true);
        QCOMPARE(doc.baseImage().size(), QSize(150, 200));

        // Flip & Resize
        doc.applyFlip(true, false);
        doc.applyResize(QSize(300, 400));
        QCOMPARE(doc.baseImage().size(), QSize(300, 400));

        // Live color adjustment -> commit
        ColorAdjustments adj;
        adj.brightness = 0.25f;
        adj.grayscale = true;
        doc.setLiveColor(adj);
        const QImage preview = doc.composedImage();
        const QColor px = preview.pixelColor(10, 10);
        QCOMPARE(px.red(), px.green());
        QCOMPARE(px.green(), px.blue());
        doc.commitLiveColor();
        QVERIFY(doc.liveColor().isIdentity());

        // Mosaic + Rectangle annotation
        AnnotationItem mosaic;
        mosaic.type = AnnotationType::Mosaic;
        mosaic.rect = QRectF(10, 10, 80, 80);
        mosaic.mosaicBlockSize = 16;
        doc.applyAnnotation(mosaic);

        AnnotationItem rectAnnot;
        rectAnnot.type = AnnotationType::Rectangle;
        rectAnnot.rect = QRectF(20, 20, 100, 100);
        rectAnnot.color = Qt::red;
        rectAnnot.strokeWidth = 4;
        doc.applyAnnotation(rectAnnot);

        // Undo everything back to original 400x300
        while (doc.undoStack()->canUndo()) {
            doc.undoStack()->undo();
        }
        QCOMPARE(doc.baseImage().size(), QSize(400, 300));
        QVERIFY(!doc.isDirty());

        // Redo back to 300x400
        while (doc.undoStack()->canRedo()) {
            doc.undoStack()->redo();
        }
        QCOMPARE(doc.baseImage().size(), QSize(300, 400));
        QVERIFY(doc.isDirty());
    }

    void testSaveLoadWicAndLruCacheBenchmark() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QImage img4k = makeTestPhoto(3840, 2160);
        const QString jpgPath = dir.filePath("bench_4k.jpg");
        const QString pngPath = dir.filePath("bench_4k.png");
        const QString tiffPath = dir.filePath("bench_small.tiff");

        QString err;
        QVERIFY2(ImageProcessor::saveImage(img4k, jpgPath, "jpg", 92, &err), qPrintable(err));
        QVERIFY2(ImageProcessor::saveImage(img4k, pngPath, "png", 92, &err), qPrintable(err));
        QVERIFY2(ImageProcessor::saveImage(makeTestPhoto(640, 480), tiffPath, "tiff", 92, &err), qPrintable(err));

        // Verify Qt JPEG decode speed on 4K
        const LoadedImage loadedJpg = ImageLoader::load(jpgPath);
        QVERIFY2(loadedJpg.ok, qPrintable(loadedJpg.errorMessage));
        QCOMPARE(loadedJpg.image.size(), QSize(3840, 2160));
        qInfo() << "[BENCH] 4K JPEG decode:" << loadedJpg.decodeTimeMs << "ms via" << loadedJpg.decoderUsed;

        // Verify WIC TIFF decode & metadata
        const LoadedImage loadedTiff = ImageLoader::load(tiffPath);
        QVERIFY2(loadedTiff.ok, qPrintable(loadedTiff.errorMessage));
        QCOMPARE(loadedTiff.image.size(), QSize(640, 480));
        qInfo() << "[BENCH] TIFF decode:" << loadedTiff.decodeTimeMs << "ms via" << loadedTiff.decoderUsed;

        const ImageMetadata meta = ImageMetadataReader::read(jpgPath, loadedJpg.originalSize);
        QCOMPARE(meta.dimensions, QSize(3840, 2160));

        // Benchmark multi-core CPU 4K color adjustment
        ColorAdjustments adj;
        adj.brightness = 0.15f;
        adj.contrast = 0.20f;
        adj.saturation = 0.30f;
        adj.temperature = 0.25f;
        QElapsedTimer tColor;
        tColor.start();
        const QImage graded = ImageProcessor::applyColorAdjustments(loadedJpg.image, adj);
        qInfo() << "[BENCH] 4K multi-core CPU color grading:" << tColor.elapsed() << "ms";
        QCOMPARE(graded.size(), QSize(3840, 2160));

        // Verify byte-budgeted LRU cache eviction
        ImageCache cache;
        cache.setMemoryBudgetMB(64); // 4K ARGB32 image is ~33 MB -> holds at most 1-2 images
        LoadedImage a = loadedJpg;
        a.filePath = dir.filePath("a.jpg");
        LoadedImage b = loadedJpg;
        b.filePath = dir.filePath("b.jpg");
        LoadedImage c = loadedJpg;
        c.filePath = dir.filePath("c.jpg");

        cache.put(a.filePath, a);
        cache.put(b.filePath, b);
        cache.put(c.filePath, c);
        QVERIFY(cache.currentBytesUsed() <= 64LL * 1024 * 1024);
        QVERIFY(cache.get(c.filePath).has_value());
        QVERIFY(!cache.get(a.filePath).has_value()); // LRU victim evicted!
    }

    void testFileOperationsRenameValidationAndCaseOnly() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString origPath = dir.filePath(QStringLiteral("SamplePhoto.PNG"));
        QFile f(origPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("data");
        f.close();

        QString outPath, err;
        // Reject Windows illegal filename characters
        QVERIFY(!FileOperations::renameFile(origPath, QStringLiteral("bad:name.png"), &outPath, &err));
        QVERIFY(!FileOperations::renameFile(origPath, QStringLiteral("bad*name.png"), &outPath, &err));
        QVERIFY(!FileOperations::renameFile(origPath, QStringLiteral("sub/name.png"), &outPath, &err));
        QVERIFY(!FileOperations::renameFile(origPath, QStringLiteral(".."), &outPath, &err));

        // Case-only rename must succeed and preserve target casing
        QVERIFY2(FileOperations::renameFile(origPath, QStringLiteral("samplephoto.png"), &outPath, &err),
                 qPrintable(err));
        QCOMPARE(QFileInfo(outPath).fileName(), QStringLiteral("samplephoto.png"));
        QVERIFY(QFileInfo::exists(outPath));
    }

    void testEditDocumentUndoBudgetAndDraftProtection() {
        // 1. Video snapshot draft must be dirty immediately so accidental navigation prompts user
        EditDocument draftDoc;
        draftDoc.load(makeTestPhoto(320, 240), QString(), true);
        QVERIFY(draftDoc.isUnsavedDraft());
        QVERIFY(draftDoc.isDirty());
        draftDoc.markSavedClean();
        QVERIFY(!draftDoc.isUnsavedDraft());
        QVERIFY(!draftDoc.isDirty());

        // 2. Memory-capped Undo limit scales down automatically on 4K images (~33 MB/frame)
        EditDocument bigDoc;
        bigDoc.setUndoMemoryBudgetMB(128);
        bigDoc.load(makeTestPhoto(3840, 2160), QStringLiteral("big.png"));
        QVERIFY(bigDoc.currentUndoLimit() >= 3);
        QVERIFY(bigDoc.currentUndoLimit() <= 5);
        for (int i = 0; i < 8; ++i) {
            bigDoc.applyFlip(true, false);
        }
        QVERIFY(bigDoc.undoStack()->count() <= bigDoc.currentUndoLimit());

        // 3. Freezing an animated frame preserves sourcePath
        EditDocument animDoc;
        animDoc.load(makeTestPhoto(200, 150), QStringLiteral("clip.gif"));
        animDoc.replaceBaseImagePreservingSource(makeTestPhoto(200, 150));
        QCOMPARE(animDoc.sourcePath(), QStringLiteral("clip.gif"));
        QVERIFY(!animDoc.isDirty());
    }

    void testMosaicStrokeGridAlignment() {
        QImage img = makeTestPhoto(256, 256);
        QVector<QPointF> pts;
        for (int x = 32; x <= 128; x += 2) {
            pts.append(QPointF(x, 64));
        }
        ImageProcessor::applyMosaicStroke(img, pts, 20, 16);
        // Pixels inside the same 16x16 cell (e.g. [48..63, 48..63]) must have identical uniform color
        const QColor c0 = img.pixelColor(48, 48);
        QCOMPARE(img.pixelColor(55, 55), c0);
        QCOMPARE(img.pixelColor(63, 63), c0);
    }

    void testVersionedAtomicSave() {
        QTemporaryDir dir;
        const QString path = dir.filePath("original.png");
        const QString backup = path + ".iris_bak";
        const auto image = makeTestPhoto(320, 200);
        QVERIFY(image.save(path));
        QFile oldBackup(backup);
        QVERIFY(oldBackup.open(QIODevice::WriteOnly));
        oldBackup.write("user backup");
        oldBackup.close();
        const FileStamp before = FileStamp::read(path);
        QVERIFY(before.valid());
        QString error;
        QVERIFY(ImageProcessor::saveImage(makeTestPhoto(64, 128), path, "png", 90, &error, &before));
        QCOMPARE(QImage(path).size(), QSize(64, 128));
        QVERIFY(!ImageProcessor::saveImage(image, path, "png", 90, &error, &before));
        QVERIFY(!error.isEmpty());
        QVERIFY(!ImageProcessor::saveImage(image, path, "unavailable-codec", 90, &error));
        QCOMPARE(QImage(path).size(), QSize(64, 128));
        QVERIFY(oldBackup.open(QIODevice::ReadOnly));
        QCOMPARE(oldBackup.readAll(), QByteArray("user backup"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 2);
    }

    void testCannotOverwriteLockedFile() {
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        const QString path = dir.filePath("locked.png");
        QVERIFY(makeTestPhoto(320, 200).save(path));
        const auto before = FileStamp::read(path);
        const auto native = QDir::toNativeSeparators(path).toStdWString();
        const HANDLE reader = CreateFileW(native.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(reader != INVALID_HANDLE_VALUE);
        QString error;
        const bool saved = ImageProcessor::saveImage(makeTestPhoto(80, 70), path, "png", 90, &error, &before);
        CloseHandle(reader);
        QVERIFY(!saved);
        QVERIFY(!error.isEmpty());
        QCOMPARE(QImage(path).size(), QSize(320, 200));
        QVERIFY(before == FileStamp::read(path));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
#endif
    }

    void testWicEncoderNegotiatedPixelFormat() {
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        const auto photo = makeTestPhoto(320, 200);
        for (auto format : {"jpg", "png", "tiff", "bmp"}) {
            QString err;
            const QString path = dir.filePath(QStringLiteral("wic.") + format);
            QVERIFY2(WicImageDecoder::encode(photo, path, format, 95, &err), qPrintable(err));
            const auto decoded = WicImageDecoder::decode(path);
            QVERIFY2(decoded.ok, qPrintable(decoded.errorMessage));
            QCOMPARE(decoded.image.size(), photo.size());
            for (const QPoint pt : {QPoint(15, 15), QPoint(50, 140), QPoint(290, 180)}) {
                const QColor a = photo.pixelColor(pt);
                const QColor b = decoded.image.pixelColor(pt);
                QVERIFY(std::abs(a.red() - b.red()) < 6);
                QVERIFY(std::abs(a.green() - b.green()) < 6);
                QVERIFY(std::abs(a.blue() - b.blue()) < 6);
            }
        }
#endif
    }

    void testThumbnailSubscriptions() {
        QTemporaryDir dir;
        ImageCache cache;
        auto a = std::make_shared<std::atomic<quint64>>(0);
        auto b = std::make_shared<std::atomic<quint64>>(0);
        const QString first = dir.filePath("one.jpg");
        const QString second = dir.filePath("two.jpg");
        const QString third = dir.filePath("three.jpg");
        for (const auto& path : {first, second, third}) QVERIFY(makeTestPhoto(200, 100).save(path));
        QSignalSpy ready(&cache, &ImageCache::thumbnailReady);
        cache.requestVisibleThumbnails({first, second}, {60, 40}, a);
        cache.requestVisibleThumbnails({second}, {60, 40}, b);
        cache.requestVisibleThumbnails({third}, {60, 40}, a);
        QTRY_COMPARE(ready.size(), 2);
        QVERIFY(!cache.getThumbnail(first));
        QVERIFY(cache.getThumbnail(second));
        QVERIFY(cache.getThumbnail(third));
        cache.clearThumbnails();
        QCOMPARE(cache.currentBytesUsed(), 0);
    }

    void testNoRefillFromPreviewAfterClear() {
        QTemporaryDir dir;
        const auto path = dir.filePath("large.jpg");
        QVERIFY(makeTestPhoto(5120, 540).save(path));
        ImageCache cache;
        QSignalSpy first(&cache, &ImageCache::imageReady);
        QSignalSpy full(&cache, &ImageCache::imageUpgraded);
        cache.requestImage(path, 1);
        cache.clear();
        QTRY_COMPARE_WITH_TIMEOUT(full.size(), 1, 5000);
        QVERIFY(first.first().at(1).value<LoadedImage>().needsStage2Upgrade());
        QVERIFY(full.first().at(1).value<LoadedImage>().ok);
        QCOMPARE(cache.currentBytesUsed(), 0);
    }

    void testFormatAwarePreview() {
        QTemporaryDir dir;
        const auto image = makeTestPhoto(3840, 2161);
        for (auto format : {"png", "jpg"}) {
            const QString path = dir.filePath(QString("over4k.") + format);
            QVERIFY(image.save(path));
            auto first = ImageLoader::loadFastFirstStage(path);
            QVERIFY(first.ok);
            QVERIFY(!first.needsStage2Upgrade());
            QCOMPARE(first.image.size(), image.size());
        }
    }

    void testAlphaPngKeepsPremultipliedPixels() {
        QTemporaryDir dir;
        const auto file = dir.filePath("alpha.png");
        QImage src(257, 263, QImage::Format_ARGB32);
        for (int y = 0; y < src.height(); ++y)
            for (int x = 0; x < src.width(); ++x)
                src.setPixel(x, y, qRgba(x % 256, y % 256, 37, (x + y) % 256));
        QVERIFY(src.save(file));
        const auto image = ImageLoader::loadFastFirstStage(file);
        QVERIFY(image.ok && !image.isProgressivePreview && !image.isAnimated());
        QCOMPARE(image.totalFrameCount, 1);
        QCOMPARE(image.image.format(), QImage::Format_ARGB32_Premultiplied);
        QCOMPARE(image.image, src.convertToFormat(QImage::Format_ARGB32_Premultiplied));
        const auto before = image.image.copy();
        ColorAdjustments adj;
        adj.brightness = 0.2f;
        const auto adjusted = ImageProcessor::applyColorAdjustments(image.image, adj);
        QCOMPARE(image.image, before);
        QCOMPARE(adjusted.format(), QImage::Format_ARGB32_Premultiplied);
        QVERIFY(adjusted != image.image);
        for (int y = 0; y < src.height(); ++y)
            for (int x = 0; x < src.width(); ++x)
                QVERIFY(qAlpha(adjusted.pixel(x, y)) == qAlpha(src.pixel(x, y)));
    }

    void testSparseMosaic() {
        QImage image(256, 48, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixel(x, y, (x + y) % 2 ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
        const auto original = image;
        ImageProcessor::applyMosaicStroke(image, {{4, 24}, {250, 24}}, 6, 8);
        for (int x = 5; x < 250; ++x) {
            int c = qRed(image.pixel(x, 24));
            QVERIFY(c == 127 || c == 128);
            QCOMPARE(image.pixel(x, 0), original.pixel(x, 0));
        }
    }

    void testCacheBudgetInvalidationAndSharing() {
        QTemporaryDir dir;
        const auto path = dir.filePath("test.png");
        QVERIFY(makeTestPhoto(320, 200).save(path));
        ImageCache cache;
        cache.setMemoryBudgetMB(64);
        auto tooLarge = ImageLoader::load(path);
        tooLarge.image = QImage(4097, 4097, QImage::Format_RGB32);
        cache.put(path, tooLarge);
        QCOMPARE(cache.cachedCount(), 0);
        auto first = std::make_shared<std::atomic<quint64>>(1);
        auto second = std::make_shared<std::atomic<quint64>>(1);
        QSignalSpy results(&cache, &ImageCache::imageReady);
        cache.requestImage(path, 1, first);
        cache.requestImage(path, 1, second);
        cache.cancelRequests(first);
        cache.clear();
        QTRY_COMPARE(results.count(), 1);
        QCOMPARE(results.first().at(3).value<ImageCache::Tracker>(), second);
        QCOMPARE(cache.cachedCount(), 0);
        cache.requestImage(path, 2, second);
        QTRY_COMPARE(results.count(), 2);
        QVERIFY(cache.get(path).has_value());
        QSignalSpy thumbs(&cache, &ImageCache::thumbnailReady);
        cache.requestThumbnail(path, {70, 70});
        QTRY_COMPARE(thumbs.count(), 1);
        QVERIFY(cache.getThumbnail(path).has_value());
        QSignalSpy staleThumbnail(&cache, &ImageCache::thumbnailInvalidated);
        QVERIFY(makeTestPhoto(64, 80).save(path));
        QVERIFY(!cache.get(path).has_value());
        QCOMPARE(staleThumbnail.size(), 1);
        QCOMPARE(staleThumbnail.first().first().toString(), path);
        QVERIFY(!cache.getThumbnail(path).has_value());
        cache.requestImage(path, 3, second);
        cache.invalidate(path);
        QTRY_COMPARE(results.count(), 3);
        QVERIFY(!results.last().at(1).value<LoadedImage>().ok);
        QCOMPARE(cache.cachedCount(), 0);
    }

    void testLongAnimationOnDemand() {
        QTemporaryDir dir;
        const auto path = dir.filePath("long.gif");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        // GIF89a, 1x1 global black/white palette. Each frame is a complete 1-pixel LZW image.
        file.write(QByteArray::fromHex("47494638396101000100800000000000ffffff"));
        for (int i = 0; i < 602; ++i) {
            file.write(QByteArray::fromHex("21f90400030000002c0000000001000100000202"));
            file.write(QByteArray::fromHex(i % 2 ? "4c0100" : "440100"));
        }
        file.write(";");
        file.close();
        auto first = ImageLoader::loadFastFirstStage(path);
        QVERIFY(first.ok && first.isAnimated());
        QCOMPARE(first.totalFrameCount, 602);
        QVERIFY(!first.needsStage2Upgrade());
        QCOMPARE(first.estimatedBytes(), first.image.sizeInBytes());
        first.stamp = FileStamp::read(path);
        ImageCache cache;
        AnimationStream stream;
        stream.setSharedCache(&cache);
        QSignalSpy failed(&stream, &AnimationStream::failed);
        stream.start(first, 512);
        QCOMPARE(stream.count(), 602);
        QTRY_VERIFY(cache.currentBytesUsed() > 0);
        for (int i : {1, 600, 601, 600, 2, 0}) {
            stream.request(i);
            QTRY_COMPARE(stream.index(), i);
            QCOMPARE(stream.current().pixelColor(0, 0), QColor(i % 2 ? Qt::white : Qt::black));
            QVERIFY(stream.historyBytes() <= 512);
        }
        QCOMPARE(failed.size(), 0);
        cache.clear();
        QTest::qWait(80);
        QCOMPARE(stream.historyBytes(), 0);
        QCOMPARE(cache.currentBytesUsed(), 0);
        QCOMPARE(stream.current().pixelColor(0, 0), QColor(Qt::black));
        stream.request(601);
        QTRY_COMPARE(stream.index(), 601);
        QCOMPARE(stream.current().pixelColor(0, 0), QColor(Qt::white));
        stream.request(550);
        stream.stop();
        QCOMPARE(stream.count(), 0);
        QCOMPARE(stream.historyBytes(), 0);
        QVERIFY(stream.current().isNull());
    }

    void testAsyncCancellationAndDirectionPreload() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        QVector<MediaEntry> entries;
        for (int i = 0; i < 5; ++i) {
            const QString p = dir.filePath(QStringLiteral("frame_%1.png").arg(i));
            QVERIFY(ImageProcessor::saveImage(makeTestPhoto(320, 240), p, QStringLiteral("png")));
            entries.append(FolderScanner::makeEntry(p));
        }

        // Direction-aware backward preload and clean teardown under active worker tasks
        {
            ImageCache cache;
            QVector<quint64> receivedTokens;
            QObject::connect(&cache, &ImageCache::imageReady,
                             [&](const QString&, const LoadedImage&, quint64 tok) {
                                 receivedTokens.append(tok);
                             });

            cache.requestImage(entries[0].filePath, 1);
            cache.requestImage(entries[1].filePath, 2);
            cache.requestImage(entries[2].filePath, 3);
            QTRY_VERIFY_WITH_TIMEOUT(receivedTokens.contains(3), 5000);
            QVERIFY(!receivedTokens.isEmpty());
            QCOMPARE(receivedTokens.last(), quint64(3));

            cache.preloadNeighbors(entries, 3, 2, -1); // Backward preload prioritizes index 2, 1
            QTRY_VERIFY_WITH_TIMEOUT(cache.get(entries[1].filePath).has_value(), 5000);
        }

        // Safe destruction of FolderScanner while async scan is in-flight
        {
            auto scanner = std::make_unique<FolderScanner>();
            scanner->scanAsync(dir.path(), entries[0].filePath);
            scanner.reset();
        }
        QTest::qWait(80);
    }

    void testProgressiveHugeImageAndZeroCopyRgb32() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // 5K photo (5120x2880 > 4K threshold) to verify two-stage progressive fast preview
        const QString hugeJpg = dir.filePath("huge_5k.jpg");
        QString err;
        QVERIFY2(ImageProcessor::saveImage(makeTestPhoto(5120, 2880), hugeJpg, QStringLiteral("jpg"), 90, &err),
                 qPrintable(err));

        const LoadedImage stage1 = ImageLoader::loadFastFirstStage(hugeJpg, 2048);
        QVERIFY2(stage1.ok, qPrintable(stage1.errorMessage));
        QVERIFY(stage1.isProgressivePreview);
        QVERIFY(stage1.needsStage2Upgrade());
        QCOMPARE(stage1.originalSize, QSize(5120, 2880));
        QVERIFY(stage1.image.width() <= 2048);
        // Opaque JPEG must stay zero-copy Format_RGB32 (no needless ARGB32_Premultiplied copy!)
        QCOMPARE(stage1.image.format(), QImage::Format_RGB32);

        const LoadedImage stage2 = ImageLoader::load(hugeJpg);
        QVERIFY2(stage2.ok, qPrintable(stage2.errorMessage));
        QVERIFY(!stage2.isProgressivePreview);
        QCOMPARE(stage2.image.size(), QSize(5120, 2880));
        QCOMPARE(stage2.image.format(), QImage::Format_RGB32);

        qInfo() << "[BENCH] 5K JPEG Stage1 preview:" << stage1.decodeTimeMs
                << "ms vs Stage2 full:" << stage2.decodeTimeMs << "ms";

        // Verify resident config flags persist cleanly
        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(dir.path());
        cfg.setKeepResidentInBackground(false);
        cfg.setAutoStartInBackground(true);
        cfg.setMultiWindowOnOpen(false);
        cfg.save();

        cfg.setKeepResidentInBackground(true);
        cfg.setAutoStartInBackground(false);
        cfg.setMultiWindowOnOpen(true);
        cfg.load();

        QCOMPARE(cfg.keepResidentInBackground(), false);
        QCOMPARE(cfg.autoStartInBackground(), true);
        QCOMPARE(cfg.multiWindowOnOpen(), false);
    }

    void testExactPatchHistoryAndCleanBranch() {
        for (auto format : {QImage::Format_RGB32, QImage::Format_ARGB32_Premultiplied}) {
            auto original = makeTestPhoto(1200, 800).convertToFormat(format);
            if (original.hasAlphaChannel()) original.fill(QColor(80, 160, 200, 80));
            EditDocument doc;
            doc.load(original, "base.png");
            auto* history = doc.undoStack();
            AnnotationItem item;
            item.type = AnnotationType::Rectangle;
            item.rect = QRectF(34, 17, 42, 56);
            doc.applyAnnotation(item);
            const auto first = doc.baseImage();
            QVERIFY(first != original);
            QVERIFY(history->bytes() > 0 && history->bytes() < original.sizeInBytes()/8);
            doc.markSavedClean();
            item.type = AnnotationType::Brush;
            item.points = {{48, 25}, {0, 0}, {110, 43}};
            doc.applyAnnotation(item);
            const auto second = doc.baseImage();
            QVERIFY(second != first);
            doc.applyRotate90(true);
            const auto third = doc.baseImage();
            history->undo();
            QCOMPARE(doc.baseImage(), second);
            history->undo();
            QCOMPARE(doc.baseImage(), first);
            QVERIFY(!doc.isDirty());
            history->undo();
            QCOMPARE(doc.baseImage().format(), original.format());
            QCOMPARE(doc.baseImage(), original);
            QVERIFY(doc.isDirty());
            history->redo();
            QCOMPARE(doc.baseImage(), first);
            history->redo();
            QCOMPARE(doc.baseImage(), second);
            history->redo();
            QCOMPARE(doc.baseImage(), third);
            doc.markSavedClean();
            history->undo();
            doc.applyCrop({23, 4, 230, 120});
            QVERIFY(doc.isDirty());
            QVERIFY(!history->canRedo());
        }
    }

    void testSharedHistoryBudget() {
        ImageCache cache;
        cache.setMemoryBudgetMB(128);
        EditDocument left, right;
        for (auto* doc : {&left, &right}) {
            doc->setSharedCache(&cache);
            doc->load(makeTestPhoto(2048, 4096), "large.png");
            doc->applyFlip(true, false);
            doc->applyFlip(false, true);
            QCOMPARE(doc->undoStack()->count(), 2);
        }
        QCOMPARE(cache.currentBytesUsed(), 128LL * 1024 * 1024);
        cache.setMemoryBudgetMB(64);
        QVERIFY(cache.currentBytesUsed() <= 64LL * 1024 * 1024);
        QVERIFY(left.isDirty() && right.isDirty());
        cache.clear();
        QVERIFY(left.undoStack()->canUndo() || right.undoStack()->canUndo());
        QCOMPARE(left.undoStack()->bytes()+right.undoStack()->bytes(), cache.currentBytesUsed());
        left.clear();
        right.clear();
        QCOMPARE(cache.currentBytesUsed(), 0);
        QVERIFY(ImageProcessor::resize(makeTestPhoto(3, 2), {65535, 65535}).isNull());
        std::atomic_bool canceled = true;
        ColorAdjustments adj;
        adj.invert = true;
        QVERIFY(ImageProcessor::applyColorAdjustments(makeTestPhoto(720, 480), adj, &canceled).isNull());
    }

    void testSemVerAndGithubReleaseParser() {
        // SemVer comparison edge cases
        QCOMPARE(appinfo::compareSemVer("v1.1.0", "1.0.0"), 1);
        QCOMPARE(appinfo::compareSemVer("v1.10.0", "v1.2.9"), 1);
        QCOMPARE(appinfo::compareSemVer("1.0.0", "v1.0.0"), 0);
        QCOMPARE(appinfo::compareSemVer("1.2.0-beta.1", "1.2.0"), -1);
        QCOMPARE(appinfo::compareSemVer("0.9.5", "1.0.0"), -1);

        QVERIFY(!appinfo::isRepoSlugConfigured("your-username/Iris-Media-Viewer"));
        QVERIFY(!appinfo::isRepoSlugConfigured("invalid-slug"));
        QVERIFY(appinfo::isRepoSlugConfigured("alice/Iris-Media-Viewer"));

        // Offline GitHub /releases/latest JSON parsing + asset ranking (prefers Windows portable .zip)
        const QByteArray sampleJson =
            "{"
            "\"tag_name\":\"v1.2.0\","
            "\"name\":\"Iris v1.2.0\","
            "\"body\":\"- Update checker\\n- Faster cold start\","
            "\"html_url\":\"https://github.com/alice/Iris-Media-Viewer/releases/tag/v1.2.0\","
            "\"published_at\":\"2026-12-23T12:00:00Z\","
            "\"assets\":["
                "{\"name\":\"checksums.txt\",\"size\":128,"
                "\"browser_download_url\":\"https://github.com/alice/Iris-Media-Viewer/releases/download/v1.2.0/checksums.txt\"},"
                "{\"name\":\"Iris_Portable_v1.2.0_win64.zip\",\"size\":58900000,"
                "\"browser_download_url\":\"https://github.com/alice/Iris-Media-Viewer/releases/download/v1.2.0/Iris_Portable_v1.2.0_win64.zip\"}"
            "]"
            "}";

        ReleaseInfo info;
        QString err;
        QVERIFY2(UpdateChecker::parseLatestReleaseJson(sampleJson, info, &err), qPrintable(err));
        QCOMPARE(info.tagName, QStringLiteral("v1.2.0"));
        QCOMPARE(info.version, QStringLiteral("1.2.0"));
        QCOMPARE(info.assetName, QStringLiteral("Iris_Portable_v1.2.0_win64.zip"));
        QCOMPARE(info.assetSizeBytes, qint64(58900000));
        QVERIFY(info.htmlUrl.endsWith(QStringLiteral("/tag/v1.2.0")));

        // Verify auto-check defaults to OFF and persists cleanly
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto& cfg = AppConfig::instance();
        cfg.setStorageDirectory(dir.path());
        cfg.load();
        QCOMPARE(cfg.autoCheckUpdates(), false);
        cfg.setAutoCheckUpdates(true);
        cfg.setSkippedUpdateVersion("1.2.0");
        cfg.setUpdateRepoSlug("alice/Iris-Media-Viewer");
        cfg.save();

        cfg.setAutoCheckUpdates(false);
        cfg.setSkippedUpdateVersion("");
        cfg.setUpdateRepoSlug("");
        cfg.load();
        QCOMPARE(cfg.autoCheckUpdates(), true);
        QCOMPARE(cfg.skippedUpdateVersion(), QStringLiteral("1.2.0"));
        QCOMPARE(cfg.updateRepoSlug(), QStringLiteral("alice/Iris-Media-Viewer"));
    }
};

QTEST_MAIN(IrisCoreAndImageTest)
#include "test_core_and_image.moc"
