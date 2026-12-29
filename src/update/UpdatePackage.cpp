#include "update/UpdatePackage.h"
#include "update/PortableFiles.h"
#include "core/AppVersion.h"
#include "core/WinIntegration.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTimer>
#include <QScopeGuard>
#include <QUuid>
#include <QtCore/private/qzipreader_p.h>
#include <windows.h>

namespace iris {
namespace {
namespace fs = std::filesystem;
constexpr qint64 MiB = 1024 * 1024;
const QString prefix = QStringLiteral("Iris_Portable/");
const QString manifest = QStringLiteral("iris-payload.sha256");

fs::path native(const QString& p) { return QDir::toNativeSeparators(p).toStdWString(); }
QString nameOf(const fs::path& p) { return QDir::fromNativeSeparators(QString::fromStdWString(p.wstring())); }

bool writeComponent(const QString& next, const QString& rel, const QByteArray& data, qint64 size) {
    if (data.isEmpty() || data.size() != size) return false;
    const auto path = next + QLatin1Char('/') + rel;
    const auto parent = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(parent) || !portable::plainEntry(native(parent), true)) return false;
    QFile out(path);
    return out.open(QIODevice::WriteOnly | QIODevice::NewOnly) && out.write(data) == data.size() && out.flush();
}
} // namespace

UpdatePackage::UpdatePackage(QString directory) : m_directory(std::move(directory)) {}

UpdatePackage::Ptr UpdatePackage::create(const QString& installation, QString& error) {
    const auto base = QFileInfo(installation).absoluteFilePath();
    const auto path = base + QStringLiteral("/.iris-update-") + QUuid::createUuid().toString(QUuid::Id128);
    if (!portable::plainEntry(native(base), true) || !portable::plainEntry(native(base) / portable::kManifest, false) ||
        !QDir().mkdir(path)) {
        error = QStringLiteral("当前目录不可写或缺少便携版清单。可以选择仅下载完整包。");
        return {};
    }
    return Ptr(new UpdatePackage(path));
}

UpdatePackage::~UpdatePackage() {
    if (m_handedOff) return;
    const auto stage = native(m_directory);
    if (!portable::validStageName(stage.filename().wstring()) || !portable::plainEntry(stage, true)) return;
    // Only clean files we can create in this unique temporary folder.
    QFile::remove(archivePath());
    QFile::remove(m_directory + QStringLiteral("/IrisApply.exe"));
    const auto next = stage / L"next";
    if (portable::plainEntry(next, true)) {
        portable::Manifest files;
        portable::readManifest(next, files);
        for (const auto& [file, _] : files) {
            if (portable::plainEntry((next / file).parent_path(), true)) {
                DeleteFileW((next / file).c_str());
                if (file.has_parent_path()) RemoveDirectoryW((next / file.parent_path()).c_str());
            }
        }
        DeleteFileW((next / portable::kManifest).c_str());
        RemoveDirectoryW(next.c_str());
    }
    RemoveDirectoryW(stage.c_str());
}

QString UpdatePackage::archivePath() const {
    return m_directory + QStringLiteral("/download.zip");
}

bool UpdatePackage::stageArchive(const UpdateAsset& asset, const QString& version, bool delta, QString& error) {
    error = QStringLiteral("更新包大小或 SHA-256 与发布信息不符，已停止安装。");
    QFile input(archivePath());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!asset.valid() || asset.bytes > 160 * MiB || !input.open(QIODevice::ReadOnly) ||
        input.size() != asset.bytes || !hash.addData(&input) || hash.result() != asset.sha256 || !input.seek(0)) return false;

    error = QStringLiteral("更新包结构错误、内容不完整或包含非程序文件。");
    QZipReader zip(&input);
    const auto items = zip.fileInfoList();
    if (zip.status() != QZipReader::NoError || items.isEmpty() || items.size() > 257) return false;
    QHash<QString, qint64> sizes;
    qint64 expanded = 0;
    for (const auto& entry : items) {
        if (!entry.isFile || entry.isDir || entry.isSymLink || !entry.filePath.startsWith(prefix) ||
            entry.size <= 0 || entry.size > 128 * MiB || (expanded += entry.size) > 384 * MiB) return false;
        const auto rel = entry.filePath.mid(prefix.size());
        if (rel.contains('\\') || rel.contains(QStringLiteral("//")) || sizes.contains(rel) ||
            (rel != manifest && !portable::allowedPayload(native(rel)))) return false;
        sizes.insert(rel, entry.size);
    }
    const auto next = m_directory + QStringLiteral("/next");
    const auto bytes = sizes.take(manifest);
    if (bytes <= 0 || bytes > 128 * 1024 || !QDir().mkdir(next) ||
        !writeComponent(next, manifest, zip.fileData(prefix + manifest), bytes)) return false;
    portable::Manifest after, before;
    if (!portable::readManifest(native(next), after) ||
        !portable::readManifest(native(m_directory).parent_path(), before)) return false;
    for (const auto& [file, digest] : after) {
        const auto rel = nameOf(file);
        const auto size = sizes.take(rel);
        const bool unchanged = before.contains(file) && before.at(file) == digest;
        if (!size && !(delta && unchanged)) return false;
        if (unchanged) continue;
        // Construct destinations from the whitelisted manifest, never from an
        // archive path. prepare() verifies the bytes that reached disk.
        if (!writeComponent(next, rel, zip.fileData(prefix + rel), size)) return false;
    }
    if (!sizes.isEmpty() || zip.status() != QZipReader::NoError) return false;
    zip.close();
    input.close();
    if (!QFile::remove(archivePath())) return false;
    return verify(version, QCoreApplication::applicationDirPath(), error);
}

bool UpdatePackage::stageLocal(const QString& source, QString& error) {
    const auto original = native(m_directory).parent_path();
    const auto src = native(source);
    const auto next = native(m_directory) / L"next";
    error = QStringLiteral("无法验证便携版目录，或复制新版组件失败。");
    portable::Manifest before, after;
    if (!portable::readManifest(original, before) || !portable::readManifest(src, after) ||
        !CreateDirectoryW(next.c_str(), nullptr) ||
        !CopyFileW((src / portable::kManifest).c_str(), (next / portable::kManifest).c_str(), TRUE)) return false;
    for (const auto& [rel, hash] : after) {
        if (before.contains(rel) && before.at(rel) == hash) continue;
        if (!portable::plainEntry((src / rel).parent_path(), true) || !portable::plainEntry(src / rel, false) ||
            !QDir().mkpath(nameOf((next / rel).parent_path())) ||
            !CopyFileW((src / rel).c_str(), (next / rel).c_str(), TRUE)) return false;
    }
    return verify(appinfo::currentVersion(), source, error);
}

bool UpdatePackage::verify(const QString& version, const QString& helperSource, QString& error) {
    const auto stage = native(m_directory);
    portable::Plan plan;
    std::wstring reason;
    if (!portable::prepare(stage, plan, reason)) {
        error = QString::fromStdWString(reason);
        return false;
    }
    const auto installed = QString::fromStdWString(portable::fileVersion(stage.parent_path() / L"IrisHost.exe"));
    if (version.toStdWString() != plan.version || installed.isEmpty() || appinfo::compareSemVer(version, installed) <= 0) {
        error = QStringLiteral("更新包版本不匹配或当前版本已更新。");
        return false;
    }
    const auto helper = stage / portable::kApplyExe;
    const auto original = native(helperSource) / L"Uninstall.exe";
    if (!portable::plainEntry(original, false) || !CopyFileW(original.c_str(), helper.c_str(), TRUE)) {
        error = QStringLiteral("无法准备更新组件，请检查目录写入权限。");
        return false;
    }
    const auto digest = portable::sha256(helper);
    if (digest != plan.before.at(L"Uninstall.exe") && digest != plan.after.at(L"Uninstall.exe")) {
        error = QStringLiteral("维护组件校验失败。");
        return false;
    }
    m_helperHash = digest;
    m_oldHash = QString::fromStdString(plan.oldDigest);
    m_newHash = QString::fromStdString(plan.newDigest);
    error.clear();
    return true;
}

bool UpdatePackage::otherInstanceRunning(const QString& installation) {
    return portable::otherInstanceRunning(native(installation));
}

bool UpdatePackage::launch(QString& error) {
    const auto root = QFileInfo(m_directory).absolutePath();
    if (m_handedOff || m_oldHash.isEmpty() || m_newHash.isEmpty()) {
        error = QStringLiteral("尚未完成更新校验。");
        return false;
    }
    if (otherInstanceRunning(root)) {
        error = QStringLiteral("该目录还有其他 Iris 进程在运行，请先从托盘退出其他实例，再重试。");
        return false;
    }
    const auto worker = m_directory + QStringLiteral("/IrisApply.exe");
    // The user may have spent time reviewing unsaved edits since verification.
    // Pin and recheck the helper until Windows has opened its executable image.
    const auto file = native(worker);
    const HANDLE pin = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    const auto release = qScopeGuard([pin] { if (pin != INVALID_HANDLE_VALUE) CloseHandle(pin); });
    if (pin == INVALID_HANDLE_VALUE || !portable::plainEntry(file.parent_path(), true) ||
        !portable::plainEntry(file, false) || m_helperHash.empty() || portable::sha256(file) != m_helperHash) {
        error = QStringLiteral("更新组件已改变或被占用，已停止更新。");
        return false;
    }
    const QStringList args{QStringLiteral("--apply"), QString::number(QCoreApplication::applicationPid()), m_oldHash, m_newHash};
    m_handedOff = QProcess::startDetached(worker, args, m_directory);
    if (!m_handedOff) error = QStringLiteral("无法启动更新组件，原版文件保持不变。");
    return m_handedOff;
}

void UpdatePackage::finishRestart() {
    const auto name = qEnvironmentVariable("IRIS_FINISH_UPDATE");
    if (name.isEmpty()) return;
    qunsetenv("IRIS_FINISH_UPDATE");
    const auto folder = name.toStdWString();
    if (!portable::validStageName(folder)) return;
    const auto stage = native(QCoreApplication::applicationDirPath()) / folder;
    if (!portable::plainEntry(stage, true)) return;
    QTimer::singleShot(250, qApp, [stage, folder]() {
        HANDLE ack = OpenEventW(EVENT_MODIFY_STATE, FALSE, (L"Local\\IrisReady_" + folder).c_str());
        if (!ack) return;
        SetEvent(ack);
        CloseHandle(ack);
        WinIntegration::refreshRegisteredVersion();
        auto* timer = new QTimer(qApp);
        QObject::connect(timer, &QTimer::timeout, timer, [stage, timer, attempts = 0]() mutable {
            if (++attempts > 24 || !portable::plainEntry(stage, true)) { timer->deleteLater(); return; }
            if (DeleteFileW((stage / portable::kApplyExe).c_str())) {
                RemoveDirectoryW(stage.c_str()); // Only if empty.
                timer->deleteLater();
            }
        });
        timer->start(500);
    });
}
} // namespace iris
