#include "ProcessHelper.h"
#include "RoxRunner.h"
#include "Logger.h"
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_MAC
#include <mach/mach.h>
#include <mach/mach_host.h>
#endif

static bool shouldLogRoxTiming(const QStringList& args) {
    if (args.isEmpty()) return false;
    const auto command = args.first();
    return command == QStringLiteral("encode") || command == QStringLiteral("decompress");
}

QStringList ProcessHelper::sanitizeArgsForLog(const QStringList& args) {
    QStringList sanitized;
    sanitized.reserve(args.size());

    for (int index = 0; index < args.size(); ++index) {
        const auto& arg = args.at(index);

        // --passphrase=secret form (the two-argument form is handled below).
        if (arg.startsWith(QStringLiteral("--passphrase="))) {
            sanitized.append(QStringLiteral("--passphrase=***"));
            continue;
        }
        if (arg.startsWith(QStringLiteral("--files="))) {
            sanitized.append(QStringLiteral("--files=<json:%1 bytes>")
                                 .arg(arg.mid(8).toUtf8().size()));
            continue;
        }

        sanitized.append(arg);
        if (arg == QStringLiteral("--passphrase") && index + 1 < args.size()) {
            sanitized.append(QStringLiteral("***"));
            ++index;
        } else if (arg == QStringLiteral("--files") && index + 1 < args.size()) {
            sanitized.append(QStringLiteral("<json:%1 bytes>").arg(args.at(index + 1).toUtf8().size()));
            ++index;
        }
    }

    return sanitized;
}

quint64 ProcessHelper::availableMemoryBytes() {
#ifdef Q_OS_LINUX
    QFile f(QStringLiteral("/proc/meminfo"));
    if (f.open(QIODevice::ReadOnly)) {
        // MemAvailable is near the top; don't read the whole file.
        const auto data = QString::fromUtf8(f.read(4096));
        static const QRegularExpression re(QStringLiteral(R"(MemAvailable:\s+(\d+) kB)"));
        const auto m = re.match(data);
        if (m.hasMatch()) {
            bool ok = false;
            const quint64 kb = m.captured(1).toULongLong(&ok);
            if (ok) return kb * 1024ULL;
        }
    }
#endif
#ifdef Q_OS_WIN
    MEMORYSTATUSEX st;
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st))
        return static_cast<quint64>(st.ullAvailPhys);
#endif
#ifdef Q_OS_MAC
    mach_port_t host = mach_host_self();
    vm_size_t pageSize = 0;
    host_page_size(host, &pageSize);
    vm_statistics64_data_t vmstat;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64,
                          reinterpret_cast<host_info64_t>(&vmstat), &count) == KERN_SUCCESS) {
        const quint64 pages = static_cast<quint64>(vmstat.free_count)
                            + static_cast<quint64>(vmstat.inactive_count);
        return pages * static_cast<quint64>(pageSize);
    }
#endif
    return 0;
}

namespace {

// Bounded capture for one channel. The old implementation kept up to
// ~1.5 GiB per channel (sized from free RAM) and copied the whole buffer
// with QByteArray::right() every 50 ms once full.
struct ChannelCapture {
    QByteArray data;        // kept bytes (head for stdout, tail for stderr)
    QByteArray pendingLine; // bytes not yet terminated by '\n'
    qsizetype cap = 0;
    bool keepTail = false;
    bool truncated = false;
    std::function<void(const QString&)> onLine;

    void append(const QByteArray& chunk) {
        if (chunk.isEmpty()) return;

        if (onLine) {
            pendingLine += chunk;
            qsizetype start = 0;
            while (true) {
                const qsizetype idx = pendingLine.indexOf('\n', start);
                if (idx < 0) break;
                onLine(QString::fromUtf8(pendingLine.mid(start, idx - start)).trimmed());
                start = idx + 1;
            }
            pendingLine.remove(0, start);
            // A child that never emits '\n' must not grow this without bound.
            if (pendingLine.size() > 1024 * 1024) {
                onLine(QString::fromUtf8(pendingLine).trimmed());
                pendingLine.clear();
            }
        }

        if (keepTail) {
            data += chunk;
            if (data.size() > cap) {
                // Amortised trim: only memmove once we are well past the cap.
                if (data.size() > cap + cap / 4) {
                    data.remove(0, data.size() - cap);
                    truncated = true;
                }
            }
        } else if (data.size() < cap) {
            if (chunk.size() > cap - data.size())
                truncated = true;
            data += chunk.left(cap - data.size());
        } else {
            truncated = true;
        }
    }

    void finish() {
        if (keepTail && data.size() > cap) {
            data.remove(0, data.size() - cap);
            truncated = true;
        }
        if (onLine && !pendingLine.isEmpty()) {
            onLine(QString::fromUtf8(pendingLine).trimmed());
            pendingLine.clear();
        }
    }
};

} // namespace

ProcessResult ProcessHelper::runProcess(const QString& program, const QStringList& args,
                                        const ProcessOptions& options) {
    ProcessResult result;

    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    // Never let the child block on (or consume) our stdin.
    proc.setStandardInputFile(QProcess::nullDevice());

    ChannelCapture outCapture{ {}, {}, options.maxOutputBytes, false, false, options.onStdoutLine };
    ChannelCapture errCapture{ {}, {}, options.maxOutputBytes, true, false, options.onStderrLine };

    QObject::connect(&proc, &QProcess::readyReadStandardOutput, &proc,
                     [&] { outCapture.append(proc.readAllStandardOutput()); });
    QObject::connect(&proc, &QProcess::readyReadStandardError, &proc,
                     [&] { errCapture.append(proc.readAllStandardError()); });

    QElapsedTimer timer;
    timer.start();
    proc.start(program, args);
    if (!proc.waitForStarted(5000)) {
        result.failedToStart = true;
        result.stdErr = QStringLiteral("Failed to start process: %1").arg(proc.errorString());
        return result;
    }

    // Event-loop wait instead of the old waitForFinished(50)+processEvents()
    // poll: output is drained as it arrives (no pipe deadlock, no busy
    // wakeups), the UI still repaints, and by default user input is excluded
    // so this synchronous call cannot be re-entered mid-operation.
    QEventLoop loop;
    QTimer watchdog;
    watchdog.setInterval(100);
    bool stopRequested = false;

    auto requestStop = [&] {
        if (stopRequested) return;
        stopRequested = true;
        proc.terminate();
        // Grace period, then force-kill a child that ignores SIGTERM /
        // WM_CLOSE. QProcess::terminate() is a no-op for console children
        // on Windows, so this escalation matters there.
        QTimer::singleShot(2000, &proc, [&] {
            if (proc.state() != QProcess::NotRunning)
                proc.kill();
        });
    };

    QObject::connect(&proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                     &loop, &QEventLoop::quit);
    QObject::connect(&watchdog, &QTimer::timeout, &loop, [&] {
        if (options.cancelFlag && options.cancelFlag->load()) {
            result.cancelled = true;
            requestStop();
        } else if (options.timeoutMs > 0 && timer.elapsed() > options.timeoutMs) {
            result.timedOut = true;
            requestStop();
        }
        if (proc.state() == QProcess::NotRunning)
            loop.quit();
    });
    watchdog.start();

    if (proc.state() != QProcess::NotRunning) {
        loop.exec(options.excludeUserInput ? QEventLoop::ExcludeUserInputEvents
                                            : QEventLoop::AllEvents);
    }
    watchdog.stop();

    // Drain whatever arrived between the last readyRead and exit.
    outCapture.append(proc.readAllStandardOutput());
    errCapture.append(proc.readAllStandardError());
    outCapture.finish();
    errCapture.finish();

    result.crashed = (proc.exitStatus() == QProcess::CrashExit);
    result.exitCode = result.crashed ? -1 : proc.exitCode();
    if (result.timedOut || result.cancelled)
        result.exitCode = -1;
    result.stdOut = QString::fromUtf8(outCapture.data);
    result.stdErr = QString::fromUtf8(errCapture.data);
    result.outputTruncated = outCapture.truncated || errCapture.truncated;
    if (result.outputTruncated)
        Logger::log(QStringLiteral("Process output truncated at %1 bytes/channel: %2")
                        .arg(options.maxOutputBytes).arg(program));
    return result;
}

ProcessResult ProcessHelper::runProcess(const QString& program, const QStringList& args, int timeoutMs) {
    ProcessOptions options;
    options.timeoutMs = timeoutMs;
    return runProcess(program, args, options);
}

ProcessResult ProcessHelper::runRox(const QStringList& args, const ProcessOptions& options) {
    const auto roxPath = RoxRunner::roxPath();
    if (roxPath.isEmpty()) {
        ProcessResult result;
        result.failedToStart = true;
        result.stdErr = QStringLiteral("roxify_native not found");
        return result;
    }

    QElapsedTimer timer;
    timer.start();
    const auto result = runProcess(roxPath, args, options);
    logRoxTiming(args, timer.elapsed(), result.exitCode);
    // NOTE: the old code also appended stderr to a predictable, world-
    // writable /tmp/roxify_debug.log (symlink-attackable, broken on
    // Windows, and it could contain unsanitised output). Debug output now
    // goes through Logger, which lives in the per-user app-data directory.
    if (!result.stdErr.isEmpty()
        && (result.stdErr.contains(QStringLiteral("[PACK]"))
            || result.stdErr.contains(QStringLiteral("DEBUG")))) {
        Logger::log(QStringLiteral("[ROX][DEBUG] %1").arg(result.stdErr.left(8192)));
    }
    return result;
}

ProcessResult ProcessHelper::runRox(const QStringList& args, int timeoutMs) {
    ProcessOptions options;
    options.timeoutMs = timeoutMs;
    return runRox(args, options);
}

bool ProcessHelper::directoryHasEntries(const QString& path) {
    QDir dir(path);
    return dir.exists() && !dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty();
}

void ProcessHelper::logRoxTiming(const QStringList& args, qint64 elapsedMs, int exitCode) {
    if (!shouldLogRoxTiming(args)) return;

    Logger::log(
        QStringLiteral("[ROX][TIMING] op=%1 elapsed_ms=%2 exit=%3 args=%4")
            .arg(args.first())
            .arg(elapsedMs)
            .arg(exitCode)
            .arg(sanitizeArgsForLog(args).join(QLatin1Char(' ')))
    );
}
