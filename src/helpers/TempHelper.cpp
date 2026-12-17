#include "TempHelper.h"
#include "core/Logger.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QStringList>
#include <QUuid>
#include <QSet>

static QMutex s_mutex;
static QStringList s_trackedDirs;

static QString canonicalTempDir() {
    const auto canonical = QFileInfo(QDir::tempPath()).canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(QDir::tempPath()) : canonical;
}

bool TempHelper::isInsideTempDir(const QString& path) {
    if (path.isEmpty()) return false;
    auto canonical = QFileInfo(path).canonicalFilePath();
    if (canonical.isEmpty()) {
        // Path may not exist (anymore): canonicalise the parent instead so
        // "temp/../etc" style tricks are still resolved.
        const QFileInfo info(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
        const auto parent = QFileInfo(info.absolutePath()).canonicalFilePath();
        if (parent.isEmpty()) return false;
        canonical = parent + QLatin1Char('/') + info.fileName();
    }
    const auto temp = canonicalTempDir();
    return canonical.startsWith(temp + QLatin1Char('/'));
}

QString TempHelper::createTempDir(const QString& prefix) {
    // The prefix becomes a path component: strip anything that could escape
    // the temp directory.
    QString safePrefix;
    for (const QChar c : prefix) {
        if (c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_'))
            safePrefix += c;
    }
    if (safePrefix.isEmpty()) safePrefix = QStringLiteral("pyxelze");

    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto path = QDir::tempPath()
            + QStringLiteral("/%1-%2").arg(safePrefix,
                                           QUuid::createUuid().toString(QUuid::Id128));
        QDir dir;
        if (!dir.mkdir(path))
            continue; // collision or race: retry with a fresh name
        // Extracted archives may contain sensitive files: owner-only.
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
        QMutexLocker lock(&s_mutex);
        s_trackedDirs.append(path);
        return path;
    }
    Logger::log(QStringLiteral("TempHelper: cannot create temp dir for prefix %1").arg(prefix));
    return {};
}

bool TempHelper::safeDelete(const QString& path) {
    {
        QMutexLocker lock(&s_mutex);
        s_trackedDirs.removeAll(path);
    }
    if (path.isEmpty() || !QFileInfo::exists(path))
        return true;
    if (!isInsideTempDir(path)) {
        Logger::log(QStringLiteral("TempHelper: refusing to recursively delete "
                                   "non-temp path: %1").arg(path));
        return false;
    }
    // A symlinked dir inside temp must not redirect the recursive delete.
    if (QFileInfo(path).isSymLink())
        return QFile::remove(path);
    return QDir(path).removeRecursively();
}

bool TempHelper::safeDeleteFile(const QString& path) {
    if (path.isEmpty() || !QFileInfo::exists(path))
        return true;
    if (!isInsideTempDir(path)) {
        Logger::log(QStringLiteral("TempHelper: refusing to delete non-temp file: %1").arg(path));
        return false;
    }
    return QFile::remove(path);
}

namespace {

// Recreate `entry` (a symlink) under destDir only if its target lies
// inside the source tree, in which case it is re-pointed at the
// corresponding location in the destination tree (as a relative link).
// Links escaping the tree are skipped: extracted content is untrusted and
// must not pull in /etc/passwd & co. Note QFileInfo::symLinkTarget()
// returns an absolute path in Qt 6, hence the tree-mapping approach
// instead of inspecting the raw link text.
bool copySymlink(const QFileInfo& entry, const QString& dest,
                 const QString& srcRoot, const QString& destRoot) {
    const auto target = QDir::cleanPath(entry.symLinkTarget());
    if (target.isEmpty()) return false;

    const auto src = QDir::cleanPath(QFileInfo(srcRoot).absoluteFilePath());
    const auto dst = QDir::cleanPath(QFileInfo(destRoot).absoluteFilePath());
    if (!(target == src || target.startsWith(src + QLatin1Char('/')))) {
        Logger::log(QStringLiteral("TempHelper: skipping symlink escaping source tree: %1 -> %2")
                        .arg(entry.absoluteFilePath(), target));
        return false;
    }
    const auto corresponding = dst + target.mid(src.size());
    const auto relative = QDir(QFileInfo(dest).absolutePath()).relativeFilePath(corresponding);
    QFile::remove(dest);
    return QFile::link(relative, dest);
}

// Strict: source is untrusted extracted content (moveContents).
// FollowUserLinks: source is a directory the user explicitly chose to
// archive (copyDirectory) — symlinks are followed like other archivers do,
// with cycle detection so a link loop cannot recurse forever.
enum class Policy { Strict, FollowUserLinks };

bool copyEntry(const QFileInfo& entry, const QString& dest, const QString& srcRoot,
               const QString& destRoot, Policy policy, QSet<QString>& visitedDirs);

bool copyTree(const QString& srcDir, const QString& destDir, const QString& srcRoot,
              const QString& destRoot, Policy policy, QSet<QString>& visitedDirs) {
    const auto canonical = QFileInfo(srcDir).canonicalFilePath();
    if (!canonical.isEmpty()) {
        if (visitedDirs.contains(canonical)) {
            Logger::log(QStringLiteral("TempHelper: skipping directory cycle at %1").arg(srcDir));
            return false;
        }
        visitedDirs.insert(canonical);
    }
    if (!QDir().mkpath(destDir))
        return false;
    bool ok = true;
    const QDir src(srcDir);
    const auto entries = src.entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const auto& entry : entries) {
        const auto dest = destDir + QLatin1Char('/') + entry.fileName();
        ok = copyEntry(entry, dest, srcRoot, destRoot, policy, visitedDirs) && ok;
    }
    if (!canonical.isEmpty())
        visitedDirs.remove(canonical);
    return ok;
}

bool copyEntry(const QFileInfo& entry, const QString& dest, const QString& srcRoot,
               const QString& destRoot, Policy policy, QSet<QString>& visitedDirs) {
    if (entry.isSymLink() && policy == Policy::Strict)
        return copySymlink(entry, dest, srcRoot, destRoot);
    if (entry.isDir()) {
        // Replace a pre-existing file/symlink at the destination, but merge
        // into an existing real directory instead of deleting it wholesale
        // (the old moveContents removeRecursively()d the destination dir).
        const QFileInfo destInfo(dest);
        if (destInfo.exists() && !destInfo.isDir())
            QFile::remove(dest);
        return copyTree(entry.absoluteFilePath(), dest, srcRoot, destRoot, policy, visitedDirs);
    }
    if (entry.isFile()) {
        QFile::remove(dest);
        if (!QFile::copy(entry.absoluteFilePath(), dest)) {
            Logger::log(QStringLiteral("TempHelper: copy failed %1 -> %2")
                            .arg(entry.absoluteFilePath(), dest));
            return false;
        }
        return true;
    }
    // FIFOs, sockets, devices, dangling links: never copy.
    Logger::log(QStringLiteral("TempHelper: skipping special file %1").arg(entry.absoluteFilePath()));
    return false;
}

} // namespace

bool TempHelper::moveContents(const QString& srcDir, const QString& destDir) {
    if (!QDir().mkpath(destDir))
        return false;
    bool ok = true;
    QSet<QString> visited;
    const QDir src(srcDir);
    const auto entries = src.entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const auto& entry : entries) {
        const auto dest = destDir + QLatin1Char('/') + entry.fileName();
        ok = copyEntry(entry, dest, srcDir, destDir, Policy::Strict, visited) && ok;
    }
    return ok;
}

bool TempHelper::copyDirectory(const QString& srcDir, const QString& destDir) {
    QSet<QString> visited;
    return copyTree(srcDir, destDir, srcDir, destDir, Policy::FollowUserLinks, visited);
}

void TempHelper::cleanupAll() {
    QStringList dirs;
    {
        QMutexLocker lock(&s_mutex);
        dirs = s_trackedDirs;
        s_trackedDirs.clear();
    }
    for (const auto& path : dirs)
        safeDelete(path);
}
