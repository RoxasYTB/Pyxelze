#pragma once
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>

struct ProcessResult {
    int exitCode = -1;
    QString stdOut;
    QString stdErr;
    // Failure modes that used to collapse into exitCode == -1 (and a crashed
    // child could even report exitCode == 0, looking like success).
    bool timedOut = false;
    bool cancelled = false;
    bool crashed = false;
    bool failedToStart = false;
    bool outputTruncated = false;

    bool succeeded() const {
        return exitCode == 0 && !timedOut && !cancelled && !crashed && !failedToStart;
    }
};

struct ProcessOptions {
    int timeoutMs = 600000;
    // Hard cap per channel. stdout keeps its head (callers parse the `list`
    // JSON from the start), stderr keeps its tail (errors are printed last).
    qsizetype maxOutputBytes = 64 * 1024 * 1024;
    // Set from a UI callback / another thread to request cancellation.
    // The child gets terminate() first, then kill() after a grace period.
    std::atomic<bool>* cancelFlag = nullptr;
    // Called on the calling thread for every complete output line.
    std::function<void(const QString&)> onStdoutLine;
    std::function<void(const QString&)> onStderrLine;
    // Default: exclude user-input events while waiting, so a synchronous
    // call cannot be re-entered by clicks/keys starting a second operation
    // on top of the first. ProgressDialog opts out: it is modal and needs
    // its Cancel button.
    bool excludeUserInput = true;
};

namespace ProcessHelper {
    ProcessResult runProcess(const QString& program, const QStringList& args, const ProcessOptions& options);
    ProcessResult runProcess(const QString& program, const QStringList& args, int timeoutMs = 600000);
    ProcessResult runRox(const QStringList& args, const ProcessOptions& options);
    ProcessResult runRox(const QStringList& args, int timeoutMs = 600000);
    bool directoryHasEntries(const QString& path);
    void logRoxTiming(const QStringList& args, qint64 elapsedMs, int exitCode);
    // Best-effort available physical memory in bytes, 0 when unknown.
    quint64 availableMemoryBytes();
    // Args with secrets masked, safe to write to the log.
    QStringList sanitizeArgsForLog(const QStringList& args);
}
