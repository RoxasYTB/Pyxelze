// Unit tests that do NOT need the roxify_native binary: process handling,
// archive-listing parsing, temp-dir safety and path-traversal guards.
// Run with: cmake -DPYXELZE_BUILD_TESTS=ON && ctest --output-on-failure
#include "archive/ArchiveParser.h"
#include "archive/ExtractionService.h"
#include "core/Logger.h"
#include "core/ProcessHelper.h"
#include "helpers/TempHelper.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <cstdlib>

class UnitTests : public QObject {
    Q_OBJECT
private slots:
    // ---- ArchiveParser ----
    void parserJsonNormalisesBackslashes()
    {
        const auto files = ArchiveParser::parse(
            QStringLiteral(R"([{"name":"dir\\file.txt","size":12}])"));
        QCOMPARE(files.size(), 2); // file + synthesised parent dir
        QCOMPARE(files.first().fullPath, QStringLiteral("dir/file.txt"));
        QCOMPARE(files.first().size, qint64(12));
        QVERIFY(files.last().isFolder);
    }

    void parserJsonDedupesAndClamps()
    {
        const auto files = ArchiveParser::parse(QStringLiteral(
            R"([{"name":"a.txt","size":-5},{"name":"a.txt","size":3},{"name":"","size":1}])"));
        QCOMPARE(files.size(), 1);
        QCOMPARE(files.first().size, qint64(0));
    }

    void parserTextFormat()
    {
        const auto files = ArchiveParser::parse(QStringLiteral(
            "Files in archive:\n"
            "nested/data with spaces.bin (65537 bytes)\n"
            "hello.txt (14 bytes)\n"));
        QCOMPARE(files.size(), 3); // 2 files + nested/
        QCOMPARE(ArchiveParser::parseFileNames(QStringLiteral(
                     "hello.txt (14 bytes)\nhello.txt (14 bytes)\n")).size(), 1);
    }

    void parserFolderEntries()
    {
        const auto files = ArchiveParser::parse(
            QStringLiteral(R"([{"name":"empty-dir/","size":0}])"));
        QCOMPARE(files.size(), 1);
        QVERIFY(files.first().isFolder);
    }

    // ---- ProcessHelper ----
    void sanitizeMasksPassphraseBothForms()
    {
        const auto sanitized = ProcessHelper::sanitizeArgsForLog(
            {QStringLiteral("decompress"), QStringLiteral("a.png"),
             QStringLiteral("--passphrase"), QStringLiteral("hunter2"),
             QStringLiteral("--passphrase=hunter3"),
             QStringLiteral("--files"), QStringLiteral("[\"x\"]")});
        const auto joined = sanitized.join(QLatin1Char(' '));
        QVERIFY(!joined.contains(QStringLiteral("hunter2")));
        QVERIFY(!joined.contains(QStringLiteral("hunter3")));
        QVERIFY(joined.contains(QStringLiteral("***")));
    }

    void runProcessCapturesOutputAndExitCode()
    {
        const auto r = ProcessHelper::runProcess(
            QCoreApplication::applicationFilePath(),
            {QStringLiteral("--child-echo")}, 10000);
        QCOMPARE(r.exitCode, 7);
        QCOMPARE(r.stdOut.trimmed(), QStringLiteral("child output"));
        QCOMPARE(r.stdErr.trimmed(), QStringLiteral("child error"));
        QVERIFY(!r.succeeded());
    }

    void runProcessTimeoutKeepsPartialOutput()
    {
        QElapsedTimer timer;
        timer.start();
        const auto r = ProcessHelper::runProcess(
            QCoreApplication::applicationFilePath(),
            {QStringLiteral("--child-sleep")}, 400);
        QVERIFY(r.timedOut);
        QVERIFY(r.stdOut.contains(QStringLiteral("before sleep")));
        QVERIFY(timer.elapsed() < 4000);
    }

    void runProcessCancellation()
    {
        std::atomic<bool> cancel{false};
        QTimer::singleShot(200, [&cancel] { cancel.store(true); });
        ProcessOptions options;
        options.timeoutMs = 30000;
        options.cancelFlag = &cancel;
        const auto r = ProcessHelper::runProcess(
            QCoreApplication::applicationFilePath(),
            {QStringLiteral("--child-sleep")}, options);
        QVERIFY(r.cancelled);
        QVERIFY(!r.succeeded());
    }

    void runProcessCrashIsNotSuccess()
    {
        const auto r = ProcessHelper::runProcess(
            QCoreApplication::applicationFilePath(),
            {QStringLiteral("--child-crash")}, 10000);
#ifdef Q_OS_WIN
        QVERIFY(!r.succeeded());
#else
        QVERIFY(r.crashed);
        QCOMPARE(r.exitCode, -1);
#endif
    }

    void runProcessFailedToStart()
    {
        const auto r = ProcessHelper::runProcess(
            QStringLiteral("/nonexistent/pyxelze-no-such-binary"), {}, 5000);
        QVERIFY(r.failedToStart);
        QVERIFY(!r.succeeded());
    }

    void runProcessOutputIsBounded()
    {
        ProcessOptions options;
        options.timeoutMs = 30000;
        options.maxOutputBytes = 8192;
        const auto r = ProcessHelper::runProcess(
            QCoreApplication::applicationFilePath(),
            {QStringLiteral("--child-flood")}, options);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.outputTruncated);
        QVERIFY(r.stdOut.size() <= 8192);
        QVERIFY(r.stdErr.size() <= 8192);
        // stderr keeps its tail: the last line must survive.
        QVERIFY(r.stdErr.contains(QStringLiteral("last-error-line")));
    }

    void runProcessLineCallback()
    {
        QStringList lines;
        ProcessOptions options;
        options.timeoutMs = 10000;
        options.onStdoutLine = [&lines](const QString& line) { lines.append(line); };
        const auto r = ProcessHelper::runProcess(
            QCoreApplication::applicationFilePath(),
            {QStringLiteral("--child-progress")}, options);
        QCOMPARE(r.exitCode, 0);
        QCOMPARE(lines.size(), 3);
        QCOMPARE(lines.at(1), QStringLiteral("PROGRESS:50:100:encode"));
        // Streaming must not consume the captured output.
        QVERIFY(r.stdOut.contains(QStringLiteral("done")));
    }

    // ---- TempHelper ----
    void tempDirIsInsideTempAndPrivate()
    {
        const auto dir = TempHelper::createTempDir(QStringLiteral("../../evil"));
        QVERIFY(!dir.isEmpty());
        QVERIFY(TempHelper::isInsideTempDir(dir));
        QVERIFY(QFileInfo(dir).isDir());
#ifndef Q_OS_WIN
        const auto perms = QFileInfo(dir).permissions();
        QVERIFY(!(perms & QFileDevice::ReadGroup));
        QVERIFY(!(perms & QFileDevice::ReadOther));
#endif
        QVERIFY(TempHelper::safeDelete(dir));
        QVERIFY(!QFileInfo::exists(dir));
    }

    void safeDeleteRefusesNonTempPaths()
    {
        QTemporaryDir outside; // in temp: use home instead
        const auto victim = QDir::homePath() + QStringLiteral("/pyxelze-unit-victim");
        QDir().mkpath(victim);
        QFile marker(victim + QStringLiteral("/keep.txt"));
        QVERIFY(marker.open(QIODevice::WriteOnly));
        marker.write("keep");
        marker.close();

        QVERIFY(!TempHelper::safeDelete(victim));
        QVERIFY(QFileInfo::exists(victim + QStringLiteral("/keep.txt")));
        QVERIFY(!TempHelper::safeDelete(QDir::homePath()));
        QVERIFY(!TempHelper::safeDeleteFile(victim + QStringLiteral("/keep.txt")));

        QDir(victim).removeRecursively();
    }

    void copyDirectoryIncludesHiddenFiles()
    {
        QTemporaryDir src;
        QTemporaryDir dest;
        QFile hidden(src.path() + QStringLiteral("/.hidden"));
        QVERIFY(hidden.open(QIODevice::WriteOnly));
        hidden.write("secret");
        hidden.close();
        QDir().mkpath(src.path() + QStringLiteral("/sub"));
        QFile nested(src.path() + QStringLiteral("/sub/file.txt"));
        QVERIFY(nested.open(QIODevice::WriteOnly));
        nested.write("data");
        nested.close();

        QVERIFY(TempHelper::copyDirectory(src.path(), dest.path() + QStringLiteral("/copy")));
        QVERIFY(QFileInfo::exists(dest.path() + QStringLiteral("/copy/.hidden")));
        QVERIFY(QFileInfo::exists(dest.path() + QStringLiteral("/copy/sub/file.txt")));
    }

#ifndef Q_OS_WIN
    void moveContentsSkipsEscapingSymlinks()
    {
        QTemporaryDir src;
        QTemporaryDir dest;
        QFile real(src.path() + QStringLiteral("/real.txt"));
        QVERIFY(real.open(QIODevice::WriteOnly));
        real.write("real");
        real.close();
        // Symlink escaping the destination tree (crafted-archive scenario).
        QVERIFY(QFile::link(QStringLiteral("/etc/passwd"),
                            src.path() + QStringLiteral("/escape.txt")));
        // Relative symlink staying inside the tree is preserved.
        QVERIFY(QFile::link(QStringLiteral("real.txt"),
                            src.path() + QStringLiteral("/alias.txt")));

        TempHelper::moveContents(src.path(), dest.path());
        QVERIFY(QFileInfo::exists(dest.path() + QStringLiteral("/real.txt")));
        QVERIFY(!QFileInfo::exists(dest.path() + QStringLiteral("/escape.txt")));
        QVERIFY(QFileInfo(dest.path() + QStringLiteral("/alias.txt")).isSymLink());
    }
#endif

    // ---- ExtractionService path guard ----
    void missingFilesRefusesTraversal()
    {
        QTemporaryDir root;
        const auto out = root.path() + QStringLiteral("/out");
        QDir().mkpath(out);
        QFile outside(root.path() + QStringLiteral("/secret.txt"));
        QVERIFY(outside.open(QIODevice::WriteOnly));
        outside.write("secret");
        outside.close();

        // ../secret.txt exists on disk but must be reported missing:
        // internal paths may not escape the output directory.
        const auto missing = ExtractionService::missingFiles(
            out, {QStringLiteral("../secret.txt"), QStringLiteral("/etc/passwd")});
        QCOMPARE(missing.size(), 2);
    }

    // ---- Logger ----
    void logLivesOutsideSharedTemp()
    {
        const auto path = Logger::logPath();
        QVERIFY(!path.isEmpty());
        QVERIFY(path != QDir::tempPath() + QStringLiteral("/pyxelze.log"));
        Logger::log(QStringLiteral("unit test entry"));
        QVERIFY(QFileInfo::exists(path));
    }
};

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Pyxelze"));
    app.setOrganizationName(QStringLiteral("Pyxelze"));
    const auto args = app.arguments();

    // Child-process modes used by the ProcessHelper tests.
    if (args.contains(QStringLiteral("--child-echo"))) {
        QTextStream(stdout) << "child output\n";
        QTextStream(stderr) << "child error\n";
        return 7;
    }
    if (args.contains(QStringLiteral("--child-sleep"))) {
        QTextStream(stdout) << "before sleep\n" << Qt::flush;
        QThread::sleep(30);
        return 0;
    }
    if (args.contains(QStringLiteral("--child-crash"))) {
        std::abort();
    }
    if (args.contains(QStringLiteral("--child-flood"))) {
        const QByteArray chunk(65536, 'x');
        for (int i = 0; i < 32; ++i) {
            fwrite(chunk.constData(), 1, chunk.size(), stdout);
            fwrite(chunk.constData(), 1, chunk.size(), stderr);
        }
        QTextStream(stderr) << "\nlast-error-line\n";
        return 0;
    }
    if (args.contains(QStringLiteral("--child-progress"))) {
        QTextStream(stdout) << "PROGRESS:0:100:encode\n"
                            << "PROGRESS:50:100:encode\n"
                            << "done\n";
        return 0;
    }

    UnitTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "UnitTests.moc"
