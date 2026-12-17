#include "CompressionService.h"
#include "core/RoxRunner.h"
#include "core/ProcessHelper.h"
#include "core/Logger.h"
#include "security/PassphraseManager.h"
#include "helpers/TempHelper.h"
#include "ui/PassphraseDialog.h"
#include "ui/ProgressDialog.h"
#include "localization/Localization.h"
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QUuid>

static bool isAccessDenied(const QString& err) {
    return err.contains(QStringLiteral("access denied"), Qt::CaseInsensitive)
        || err.contains(QStringLiteral("os error 5"), Qt::CaseInsensitive);
}

static QStringList buildEncodeArgs(const QString& dirPath, const QString& outputFile, const QStringList& passArgs = {}) {
    QStringList args{QStringLiteral("encode"), dirPath, outputFile};
    args.append(passArgs);
    return args;
}

static bool compressViaTempFile(QWidget* parent, const QString& dirPath, const QString& outputFile, const QStringList& passArgs) {
    auto tempFile = QDir::tempPath() + QStringLiteral("/pyxelze-encode-%1.png").arg(QUuid::createUuid().toString(QUuid::Id128));
    Logger::log(QStringLiteral("CompressViaTempFile: %1 -> %2").arg(dirPath, tempFile));

    auto args = buildEncodeArgs(dirPath, tempFile, passArgs);
    auto r = ProgressDialog::runRoxWithProgress(parent, L::get("compression.fallback"), L::get("compression.fallbackProgress"), args);

    if (r.succeeded() && QFile::exists(tempFile)) {
        // Stage next to the destination first (same filesystem), then swap.
        // The old code removed the existing output and then renamed across
        // filesystems, which could fail and lose both files.
        const auto staged = outputFile + QStringLiteral(".pyxelze-partial-")
            + QUuid::createUuid().toString(QUuid::Id128);
        bool stagedOk = QFile::rename(tempFile, staged);
        if (!stagedOk)
            stagedOk = QFile::copy(tempFile, staged);
        if (stagedOk) {
            QFile::remove(outputFile);
            if (QFile::rename(staged, outputFile)) {
                TempHelper::safeDeleteFile(tempFile);
                return true;
            }
            QFile::remove(staged);
        }
    }
    TempHelper::safeDeleteFile(tempFile);
    return false;
}

bool CompressionService::compressDirectory(QWidget* parent, const QString& dirPath, const QString& outputFile) {
    auto out = outputFile;
    if (out.isEmpty()) {
        QFileInfo fi(dirPath);
        out = fi.absolutePath() + QStringLiteral("/") + fi.fileName() + QStringLiteral(".png");
    }
    Logger::log(QStringLiteral("CompressDirectory: %1 -> %2").arg(dirPath, out));

    auto pass = PassphraseDialog::prompt(parent, L::get("compression.passphraseTitle"), L::get("compression.passphrasePrompt"));
    if (!pass.has_value()) return false;

    QStringList passArgs;
    if (!pass->isEmpty())
        passArgs = PassphraseManager::buildPassphraseArgs(*pass);

    auto args = buildEncodeArgs(dirPath, out, passArgs);
    auto r = ProgressDialog::runRoxWithProgress(parent, L::get("compression.encoding"), L::get("compression.encodingFile").replace(QStringLiteral("{0}"), QFileInfo(dirPath).fileName()), args);

    if (r.succeeded() && QFile::exists(out))
        return true;

    if (isAccessDenied(r.stdErr))
        return compressViaTempFile(parent, dirPath, out, passArgs);

    return false;
}
