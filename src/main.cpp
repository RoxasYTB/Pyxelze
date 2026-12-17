#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QDir>
#include "core/AppConstants.h"
#include "localization/Localization.h"
#include "archive/ExtractionService.h"
#include "archive/CompressionService.h"
#include "security/LicenseManager.h"
#include "ui/MainWindow.h"

static int runExtractHere(const QString& filePath) {
    L::init();
    auto info = QFileInfo(filePath);
    auto destDir = info.absolutePath() + QLatin1Char('/') + info.completeBaseName();
    QDir().mkpath(destDir);
    return ExtractionService::extractWithProgress(nullptr, filePath, destDir) ? 0 : 1;
}

static int runExtractTo(const QString& filePath) {
    L::init();
    auto dir = QFileDialog::getExistingDirectory(nullptr, L::get("toolbar.extractAll"));
    if (dir.isEmpty()) return 0;
    auto destDir = dir + QLatin1Char('/') + QFileInfo(filePath).completeBaseName();
    QDir().mkpath(destDir);
    return ExtractionService::extractWithProgress(nullptr, filePath, destDir) ? 0 : 1;
}

static int runEncode(const QString& filePath) {
    L::init();
    return CompressionService::compressDirectory(nullptr, filePath) ? 0 : 1;
}

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Pyxelze"));
    app.setApplicationVersion(QString::fromLatin1(AppConstants::Version));
    app.setOrganizationName(QStringLiteral("Pyxelze"));

    QString action;
    QString fileToOpen;
    // QApplication::arguments() is Unicode-correct on Windows, where argv
    // is ANSI-encoded and mangles paths with non-ASCII characters.
    for (const auto& arg : app.arguments().mid(1)) {
        if (arg == QStringLiteral("--extract-here") || arg == QStringLiteral("--extract-to") || arg == QStringLiteral("--encode")) {
            action = arg;
        } else if (!arg.startsWith('-')) {
            fileToOpen = arg;
        }
    }

    L::init();

    if (!LicenseManager::ensureActivated(nullptr)) {
        return 0;
    }

    if (!action.isEmpty() && !fileToOpen.isEmpty()) {
        if (action == QStringLiteral("--extract-here"))
            return runExtractHere(fileToOpen);
        if (action == QStringLiteral("--extract-to"))
            return runExtractTo(fileToOpen);
        if (action == QStringLiteral("--encode"))
            return runEncode(fileToOpen);
    }

    MainWindow w(fileToOpen);
    w.show();

    return app.exec();
}
