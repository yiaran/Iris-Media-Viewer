#pragma once
#include "core/UpdateChecker.h"
#include <memory>
#include <string>

namespace iris {

// Only the staged files belong to this object. On cancellation the running
// installation is intact. After handoff the standalone worker owns the stage.
class UpdatePackage {
public:
    using Ptr = std::shared_ptr<UpdatePackage>;
    static Ptr create(const QString& installation, QString& error);
    ~UpdatePackage();

    QString archivePath() const;
    bool stageArchive(const UpdateAsset& asset, const QString& version, bool delta, QString& error);
    bool stageLocal(const QString& source, QString& error);
    bool launch(QString& error);
    static void finishRestart();
    static bool otherInstanceRunning(const QString& installation);

private:
    explicit UpdatePackage(QString directory);
    bool verify(const QString& version, const QString& helperSource, QString& error);
    QString m_directory;
    QString m_oldHash;
    QString m_newHash;
    std::string m_helperHash;
    bool m_handedOff = false;
};

} // namespace iris
