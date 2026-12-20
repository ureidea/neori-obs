#pragma once
#include <QDir>
#include <QFileInfo>

namespace neori::live {
enum class Stage { Ready, Missing, Rejected, Start, Mismatch, Timeout, Stopped, Protocol };
inline const char *stageName(Stage stage) {
    switch (stage) {
    case Stage::Ready: return "ready";
    case Stage::Missing: return "missing";
    case Stage::Rejected: return "path-rejected";
    case Stage::Start: return "start-failed";
    case Stage::Mismatch: return "hello-mismatch";
    case Stage::Timeout: return "hello-timeout";
    case Stage::Stopped: return "stopped";
    case Stage::Protocol: return "protocol";
    }
    return "unknown";
}
struct Program {
    QString file;
    Stage issue = Stage::Ready;
};

// Derive the only permitted target from the loaded DLL, independently of
// the data path returned by OBS. Never run a relative filename or search PATH.
inline Program bundledReference(QString dll, QString found) {
    const Program reject{{}, Stage::Rejected};
    if (found.isEmpty()) return {{}, Stage::Missing};
    dll = QDir::fromNativeSeparators(dll);
    found = QDir::fromNativeSeparators(found);
    const QString installed = "/neori/bin/64bit/neori.dll", portable = "/obs-plugins/64bit/neori.dll";
    const QString relative = "../../data/obs-plugins/neori/neori-reference.exe";
    if (!QFileInfo(dll).isAbsolute() || !QFileInfo(dll).isFile()) return reject;
    const auto canonical = QFileInfo(dll).canonicalFilePath();
    QString root, suffix;
    if (canonical.endsWith(installed, Qt::CaseInsensitive)) {
        root = canonical.chopped(installed.size()) + "/neori";
        suffix = "/data/neori-reference.exe";
    } else if (canonical.endsWith(portable, Qt::CaseInsensitive)) {
        root = canonical.chopped(portable.size());
        suffix = "/data/obs-plugins/neori/neori-reference.exe";
    } else return reject;
    if (QFileInfo(found).isRelative() && found != relative) return reject;
    const auto expected = root + suffix;
    if (QFileInfo(found).absoluteFilePath().compare(expected, Qt::CaseInsensitive)) return reject;
    // Canonicalize the file as well as the directory. A redirected data
    // directory or a link to an executable outside the bundle is not a match.
    for (const auto &part : suffix.split('/', Qt::SkipEmptyParts)) {
        root += "/" + part;
        QFileInfo entry(root);
        if (entry.isSymLink() || entry.isJunction()) return reject;
        if (!entry.exists()) return {{}, Stage::Missing};
    }
    const QFileInfo target(expected);
    const auto absolute = target.canonicalFilePath();
    if (!target.isFile() || !target.isExecutable() || absolute.compare(expected, Qt::CaseInsensitive))
        return reject;
    return {absolute};
}
} // namespace neori::live
