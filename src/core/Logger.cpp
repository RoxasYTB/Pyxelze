#include "Logger.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QMutex>
#include <QStandardPaths>

static QMutex s_mutex;
static QString s_logPath;

// The log used to live at a predictable path in the shared temp directory
// (/tmp/pyxelze.log): any local user could pre-create it as a symlink and
// have Pyxelze append to an arbitrary file, and it grew without bound.
// It now lives in the per-user app-data directory, owner-only, rotated.
static const QString& resolveLogPath() {
    if (!s_logPath.isEmpty()) return s_logPath;

    auto dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (dir.isEmpty())
        dir = QDir::tempPath() + QStringLiteral("/pyxelze");
    QDir().mkpath(dir);
    s_logPath = dir + QStringLiteral("/pyxelze.log");
    return s_logPath;
}

QString Logger::logPath() {
    QMutexLocker lock(&s_mutex);
    return resolveLogPath();
}

void Logger::log(const QString& text) {
    QMutexLocker lock(&s_mutex);
    const auto path = resolveLogPath();

    constexpr qint64 kMaxLogBytes = 1024 * 1024;
    if (QFileInfo(path).size() > kMaxLogBytes) {
        const auto rotated = path + QStringLiteral(".1");
        QFile::remove(rotated);
        QFile::rename(path, rotated);
    }

    QFile f(path);
    const bool existed = f.exists();
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        if (!existed) {
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        f.write(QStringLiteral("[%1] %2\n")
            .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), text).toUtf8());
    }
}

void Logger::logDnd(const QString& text) {
    log(QStringLiteral("[DND] %1").arg(text));
}
