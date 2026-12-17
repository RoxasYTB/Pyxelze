#include "RoxRunner.h"
#include "ProcessHelper.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QStandardPaths>

static QMutex s_mutex;
static QString s_roxPath;

static bool tryPath(const QString& path) {
    // exists() alone accepted a directory (or a non-executable file) named
    // roxify_native, which then failed every run with a confusing error.
    const QFileInfo info(path);
    if (info.isFile() && info.isExecutable()) {
        s_roxPath = info.absoluteFilePath();
        return true;
    }
    return false;
}

static void resolve() {
    if (!s_roxPath.isEmpty()) return;

    auto base = QCoreApplication::applicationDirPath();

#ifdef Q_OS_WIN
    const auto bin = QStringLiteral("roxify_native.exe");
#else
    const auto bin = QStringLiteral("roxify_native");
#endif

    if (tryPath(base + QStringLiteral("/roxify/") + bin)) return;
    if (tryPath(base + QStringLiteral("/") + bin)) return;
    if (tryPath(base + QStringLiteral("/../../roxify/target/release/") + bin)) return;
    if (tryPath(base + QStringLiteral("/../roxify/target/release/") + bin)) return;

#ifndef Q_OS_WIN
#ifdef Q_OS_MAC

    if (tryPath(base + QStringLiteral("/../Resources/roxify/roxify_native"))) return;
    if (tryPath(base + QStringLiteral("/../MacOS/roxify/roxify_native"))) return;
    if (tryPath(QStringLiteral("/opt/homebrew/lib/pyxelze/roxify_native"))) return;
    if (tryPath(QStringLiteral("/usr/local/lib/pyxelze/roxify_native"))) return;
    if (tryPath(QStringLiteral("/opt/local/lib/pyxelze/roxify_native"))) return;
#else
    if (tryPath(QStringLiteral("/usr/lib/pyxelze/roxify_native"))) return;
    if (tryPath(QStringLiteral("/usr/local/lib/pyxelze/roxify_native"))) return;
#endif

    auto fromPath = QStandardPaths::findExecutable(QStringLiteral("roxify_native"));
    if (!fromPath.isEmpty()) { s_roxPath = fromPath; return; }

    // NOTE: there used to be a fallback spawning `npm root -g` here. It
    // blocked first use for up to 3 s, executed whatever `npm` was first
    // in PATH, and trusted a globally-installed package. The bundled
    // binary, system locations and PATH lookup above cover real installs.
#endif
}

QString RoxRunner::roxPath() {
    QMutexLocker lock(&s_mutex);
    // Re-validate the cache: the binary may have been moved/deleted since
    // it was resolved (e.g. app updated in place).
    if (!s_roxPath.isEmpty() && !QFileInfo(s_roxPath).isExecutable())
        s_roxPath.clear();
    resolve();
    return s_roxPath;
}

bool RoxRunner::isAvailable() {
    return !roxPath().isEmpty();
}

QString RoxRunner::roxDirectory() {
    const auto path = roxPath();
    return path.isEmpty() ? QString() : QFileInfo(path).absolutePath();
}

bool RoxRunner::tryCheckRox(QString& error) {
    auto r = ProcessHelper::runRox({QStringLiteral("--version")}, 5000);
    if (r.exitCode == 0) return true;
    error = r.stdErr.isEmpty() ? QStringLiteral("Exit code %1").arg(r.exitCode) : r.stdErr;
    return false;
}
