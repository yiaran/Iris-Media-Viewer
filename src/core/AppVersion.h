#pragma once

#include <QString>
#include <QStringList>

namespace iris::appinfo {

inline constexpr const char* kAppName = "Iris";
inline constexpr const char* kAppVersion = "1.2.0";

// 默认 GitHub 检查更新仓库（也可在设置页「关于与更新」中修改）
inline constexpr const char* kDefaultGithubRepoSlug = "yiaran/Iris-Media-Viewer";

inline QString currentVersion() {
    return QString::fromLatin1(kAppVersion);
}

inline QString defaultGithubRepoSlug() {
    return QString::fromLatin1(kDefaultGithubRepoSlug);
}

inline bool isRepoSlugConfigured(const QString& slug) {
    const QString trimmed = slug.trimmed();
    const QStringList parts = trimmed.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() != 2) {
        return false;
    }
    if (parts[0].compare(QStringLiteral("your-username"), Qt::CaseInsensitive) == 0 ||
        parts[0].startsWith(QLatin1Char('<'))) {
        return false;
    }
    return true;
}

inline QString normalizeVersionTag(QString tag) {
    tag = tag.trimmed();
    if (tag.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) {
        tag.remove(0, 1);
    }
    const qsizetype plusIdx = tag.indexOf(QLatin1Char('+'));
    if (plusIdx >= 0) {
        tag = tag.left(plusIdx);
    }
    return tag.trimmed();
}

// Compare semantic versions (e.g. "v1.10.0" > "1.2.0", "1.2.0" > "1.2.0-beta.1").
// Returns: -1 if a < b, 0 if a == b, +1 if a > b.
inline int compareSemVer(const QString& aRaw, const QString& bRaw) {
    const QString aNorm = normalizeVersionTag(aRaw);
    const QString bNorm = normalizeVersionTag(bRaw);

    const qsizetype aDash = aNorm.indexOf(QLatin1Char('-'));
    const qsizetype bDash = bNorm.indexOf(QLatin1Char('-'));

    const QString aCore = (aDash >= 0) ? aNorm.left(aDash) : aNorm;
    const QString bCore = (bDash >= 0) ? bNorm.left(bDash) : bNorm;
    const QString aPre = (aDash >= 0) ? aNorm.mid(aDash + 1) : QString();
    const QString bPre = (bDash >= 0) ? bNorm.mid(bDash + 1) : QString();

    const QStringList aParts = aCore.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    const QStringList bParts = bCore.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    const qsizetype count = qMax(aParts.size(), bParts.size());

    for (qsizetype i = 0; i < count; ++i) {
        const int av = (i < aParts.size()) ? aParts[i].toInt() : 0;
        const int bv = (i < bParts.size()) ? bParts[i].toInt() : 0;
        if (av != bv) {
            return (av < bv) ? -1 : 1;
        }
    }

    // Equal numeric core: stable release (empty pre-release) > pre-release (e.g., 1.0.0 > 1.0.0-rc1)
    if (aPre.isEmpty() && bPre.isEmpty()) return 0;
    if (aPre.isEmpty()) return 1;
    if (bPre.isEmpty()) return -1;
    const int cmp = QString::compare(aPre, bPre, Qt::CaseInsensitive);
    return (cmp < 0) ? -1 : (cmp > 0 ? 1 : 0);
}

} // namespace iris::appinfo
