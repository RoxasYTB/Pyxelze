#include "ArchiveParser.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QFileInfo>
#include <QSet>

static const QRegularExpression LineSizeRegex(QStringLiteral(R"(^(.+?)\s+\((\d+)\s+bytes\)$)"));

static bool isJsonArray(const QString& d) {
    return d.startsWith('[') && d.endsWith(']');
}

static void addParentDirs(QList<VirtualFile>& files, const QString& filePath, QSet<QString>& seen) {
    auto dir = QFileInfo(filePath).path().replace('\\', '/');
    while (!dir.isEmpty() && dir != QStringLiteral(".")) {
        if (seen.contains(dir)) break;
        seen.insert(dir);
        VirtualFile vf;
        vf.fullPath = dir;
        vf.name = QFileInfo(dir).fileName();
        vf.isFolder = true;
        files.append(vf);
        dir = QFileInfo(dir).path().replace('\\', '/');
    }
}

// A hostile or corrupt archive must not be able to make the UI build an
// unbounded model. Real archives stay far below this.
static constexpr qsizetype kMaxEntries = 1000000;

static QString normalizeEntryPath(QString name) {
    // Archives produced on Windows may carry backslash separators; the text
    // format already normalised them, the JSON format did not, so the same
    // archive listed differently depending on the roxify output format.
    name.replace('\\', '/');
    while (name.startsWith(QStringLiteral("./")))
        name.remove(0, 2);
    return name;
}

static QList<VirtualFile> parseJson(const QString& data) {
    QList<VirtualFile> result;
    QSet<QString> seenDirs;
    QSet<QString> seenFiles;
    auto doc = QJsonDocument::fromJson(data.toUtf8());
    if (!doc.isArray()) return result;

    for (const auto& val : doc.array()) {
        if (result.size() >= kMaxEntries) break;
        auto obj = val.toObject();
        auto name = normalizeEntryPath(obj[QStringLiteral("name")].toString());
        auto size = obj[QStringLiteral("size")].toInteger();
        if (name.isEmpty() || seenFiles.contains(name)) continue;
        seenFiles.insert(name);

        VirtualFile vf;
        vf.fullPath = name;
        vf.originalPath = name;
        vf.isFolder = name.endsWith('/');
        vf.name = QFileInfo(name).fileName();
        vf.size = qMax<qint64>(0, size);
        result.append(vf);
        addParentDirs(result, vf.isFolder ? name.chopped(1) : name, seenDirs);
    }
    return result;
}

static QList<VirtualFile> parseText(const QString& data) {
    QList<VirtualFile> result;
    QSet<QString> seenDirs;

    QSet<QString> seenFiles;
    for (const auto& line : data.split('\n', Qt::SkipEmptyParts)) {
        if (result.size() >= kMaxEntries) break;
        auto trimmed = line.trimmed();
        if (trimmed.startsWith(QStringLiteral("Files in"))) continue;

        auto match = LineSizeRegex.match(trimmed);
        if (!match.hasMatch()) continue;

        auto path = normalizeEntryPath(match.captured(1).trimmed());
        if (path.isEmpty() || seenFiles.contains(path)) continue;
        seenFiles.insert(path);
        auto size = match.captured(2).toLongLong();

        VirtualFile vf;
        vf.fullPath = path;
        vf.originalPath = path;
        vf.name = QFileInfo(path).fileName();
        vf.size = qMax<qint64>(0, size);
        vf.isFolder = path.endsWith('/');
        result.append(vf);
        addParentDirs(result, vf.isFolder ? path.chopped(1) : path, seenDirs);
    }
    return result;
}

QList<VirtualFile> ArchiveParser::parse(const QString& data) {
    auto d = data.trimmed();
    if (d.isEmpty()) return {};
    return isJsonArray(d) ? parseJson(d) : parseText(d);
}

QStringList ArchiveParser::parseFileNames(const QString& data) {
    auto d = data.trimmed();
    if (d.isEmpty()) return {};

    if (isJsonArray(d)) {
        QStringList names;
        auto doc = QJsonDocument::fromJson(d.toUtf8());
        if (!doc.isArray()) return {};
        QSet<QString> seen;
        for (const auto& val : doc.array()) {
            auto n = normalizeEntryPath(val.toObject()[QStringLiteral("name")].toString());
            if (!n.isEmpty() && !seen.contains(n)) {
                seen.insert(n);
                names.append(n);
            }
        }
        return names;
    }

    QStringList names;
    QSet<QString> seen;
    for (const auto& line : d.split('\n', Qt::SkipEmptyParts)) {
        auto match = LineSizeRegex.match(line.trimmed());
        if (!match.hasMatch()) continue;
        const auto name = normalizeEntryPath(match.captured(1).trimmed());
        if (!name.isEmpty() && !seen.contains(name)) {
            seen.insert(name);
            names.append(name);
        }
    }
    return names;
}
