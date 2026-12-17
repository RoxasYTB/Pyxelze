#pragma once
#include <QString>

namespace TempHelper {
    // Creates a uniquely named, owner-only directory under the system temp
    // directory and tracks it for cleanupAll(). Returns an empty string on
    // failure (callers previously received a path that might not exist).
    QString createTempDir(const QString& prefix = QStringLiteral("pyxelze"));
    // Recursive delete, but ONLY for directories inside the system temp
    // directory. Refuses (and logs) anything else: this used to happily
    // removeRecursively() whatever path it was handed.
    bool safeDelete(const QString& path);
    bool safeDeleteFile(const QString& path);
    // Copy helpers now report failure instead of silently dropping files.
    // Hidden files are included; symlinks are recreated as symlinks when
    // their target stays inside the destination tree, skipped otherwise
    // (a crafted archive must not make extraction copy /etc/passwd & co).
    bool moveContents(const QString& srcDir, const QString& destDir);
    bool copyDirectory(const QString& srcDir, const QString& destDir);
    void cleanupAll();
    // True when `path` (canonicalised) is strictly inside the temp dir.
    bool isInsideTempDir(const QString& path);
}
