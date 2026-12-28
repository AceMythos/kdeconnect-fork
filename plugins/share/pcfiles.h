// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
#pragma once

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSharedPointer>
#include <QTemporaryDir>
#include <QUuid>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

// Linux desktop only. Paths on the wire start with an opaque grant ID.
// Resolve beneath an open directory, including when a local path changes.
namespace PcFiles
{
inline bool validName(const QString &name)
{
    return !name.isEmpty() && !name.startsWith(QLatin1Char('.')) && !name.contains(QLatin1Char('/'))
        && !name.contains(QLatin1Char('\\')) && !name.contains(QChar::Null) && name.toUtf8().size() <= 255
        && std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

inline QString descriptorPath(int fd)
{
    return QStringLiteral("/proc/self/fd/") + QString::number(fd);
}

inline QString identity(int fd)
{
    struct stat s {};
    if (fstat(fd, &s) < 0 || !S_ISDIR(s.st_mode) || s.st_uid != geteuid()) {
        return {};
    }
    return QString::number(s.st_dev) + QLatin1Char(':') + QString::number(s.st_ino);
}

inline QString grant(QVariantMap &roots, const QString &path)
{
    if (path.isEmpty()) {
        roots.clear();
        return QStringLiteral("Revoked PC folder access");
    }
    const auto folder = QFileInfo(path).canonicalFilePath();
    const auto prefix = QDir::homePath() + QLatin1Char('/');
    const auto parts = folder.mid(prefix.size()).split(QLatin1Char('/'));
    if (!folder.startsWith(prefix) || !std::all_of(parts.begin(), parts.end(), validName)) {
        return QStringLiteral("Error: Choose a non-hidden folder inside your home directory");
    }
    int fd = open(QFile::encodeName(folder), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
    const auto key = identity(fd);
    if (fd >= 0) close(fd);
    if (key.isEmpty()) return QStringLiteral("Error: Choose a folder you own");
    QVariantMap entry{{QStringLiteral("path"), folder}, {QStringLiteral("identity"), key}};
    for (auto it = roots.begin(); it != roots.end(); ++it) {
        if (it.value().toMap() == entry) return QStringLiteral("Already shared: ") + folder;
    }
    if (roots.size() >= 24) return QStringLiteral("Error: Revoke unused folders first (24 maximum)");
    roots.insert(QUuid::createUuid().toString(QUuid::WithoutBraces), entry);
    return QStringLiteral("Shared: ") + folder;
}

struct Directory {
    int fd = -1;
    QString path;
    Directory() = default;
    Q_DISABLE_COPY(Directory)
    ~Directory() { if (fd >= 0) close(fd); }

    bool resolve(const QVariantMap &roots, const QString &token)
    {
        auto parts = token.split(QLatin1Char('/'));
        auto root = roots.value(parts.takeFirst()).toMap();
        path = root.value(QStringLiteral("path")).toString();
        if (path.isEmpty() || parts.size() > 64 || !std::all_of(parts.begin(), parts.end(), validName)) return false;
        struct open_how how {};
        how.flags = O_DIRECTORY | O_RDONLY | O_CLOEXEC;
        how.resolve = RESOLVE_NO_SYMLINKS;
        fd = syscall(SYS_openat2, AT_FDCWD, QFile::encodeName(path).constData(), &how, sizeof(how));
        if (fd < 0 || identity(fd) != root.value(QStringLiteral("identity")).toString()) return false;
        if (!parts.isEmpty()) {
            const auto relative = parts.join(QLatin1Char('/'));
            how.resolve |= RESOLVE_BENEATH | RESOLVE_NO_XDEV;
            const int child = syscall(SYS_openat2, fd, QFile::encodeName(relative).constData(), &how, sizeof(how));
            if (child < 0) return false;
            close(fd);
            fd = child;
            path += QLatin1Char('/') + relative;
        }
        return true;
    }

    int readFile(const QString &name) const
    {
        if (!validName(name)) return -1;
        struct open_how how {};
        how.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
        how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV;
        int file = syscall(SYS_openat2, fd, QFile::encodeName(name).constData(), &how, sizeof(how));
        struct stat s {};
        if (file < 0) return -1;
        if (fstat(file, &s) || !S_ISREG(s.st_mode) || s.st_nlink != 1 || s.st_uid != geteuid()) {
            close(file);
            return -1;
        }
        return file;
    }
};

// UploadJob opens its input later. Keep the verified file pinned until then.
class Download final : public QFile
{
    int pinned;
public:
    explicit Download(int fd) : QFile(descriptorPath(fd)), pinned(fd) {}
    ~Download() override { close(); ::close(pinned); }
};

struct Incoming {
    Directory dir;
    QScopedPointer<QTemporaryDir> stage;
    QString name;
    QString prepare(const QVariantMap &roots, const QString &token, const QString &file)
    {
        if (!validName(file) || !dir.resolve(roots, token)) return {};
        name = file;
        stage.reset(new QTemporaryDir(descriptorPath(dir.fd) + QStringLiteral("/.incoming-XXXXXX")));
        if (!stage->isValid()) return {};
        return stage->filePath(QStringLiteral("data"));
    }
    QString commit(bool autoRename)
    {
        const auto from = QFile::encodeName(stage->filePath(QStringLiteral("data")));
        for (int n = 0; n < 1000; ++n) {
            const auto target = n ? QStringLiteral("(%1) ").arg(n) + name : name;
            if (renameat2(AT_FDCWD, from, dir.fd, QFile::encodeName(target), RENAME_NOREPLACE) == 0)
                return dir.path + QLatin1Char('/') + target;
            if (!autoRename || errno != EEXIST) break;
        }
        return {};
    }
};

inline QVariantMap failure(const QString &error)
{
    return {{QStringLiteral("error"), error}};
}

inline QVariantMap request(const QVariantMap &roots, const QVariantMap &req, QSharedPointer<QFile> &download)
{
    const auto op = req.value(QStringLiteral("op")).toString();
    const auto token = req.value(QStringLiteral("path")).toString();
    const auto name = req.value(QStringLiteral("name")).toString();
    const auto other = req.value(QStringLiteral("to")).toString();
    const auto dest = req.value(QStringLiteral("dest")).toString();
    const auto denied = failure(QStringLiteral("Folder unavailable. Check PC folder access in COSMIC Connect."));
    const auto invalid = failure(QStringLiteral("Invalid or restricted file name"));
    const auto failed = failure(QStringLiteral("Operation failed. Check permissions, space and duplicate names."));
    Directory dir;
    if (!token.isEmpty() && !dir.resolve(roots, token)) return denied;
    if (op == QStringLiteral("list")) {
        QVariantList entries;
        bool more = false;
        if (token.isEmpty()) {
            for (auto it = roots.begin(); it != roots.end(); ++it) {
                const auto folder = it.value().toMap().value(QStringLiteral("path")).toString();
                entries.append(QVariantMap{{QStringLiteral("name"), QDir::home().relativeFilePath(folder)},
                                           {QStringLiteral("id"), it.key()}, {QStringLiteral("dir"), true}});
            }
        } else {
            QDir folder(descriptorPath(dir.fd));
            const auto files = folder.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDir::DirsFirst | QDir::Name);
            int skip = qMax(0, req.value(QStringLiteral("offset")).toInt());
            for (const auto &f : files) {
                if (!validName(f.fileName()) || (!f.isDir() && !f.isFile())) continue;
                if (skip-- > 0) continue;
                if (entries.size() == 32) { more = true; break; }
                entries.append(QVariantMap{{QStringLiteral("name"), f.fileName()}, {QStringLiteral("dir"), f.isDir()},
                                           {QStringLiteral("size"), f.size()}});
            }
        }
        return {{QStringLiteral("entries"), entries}, {QStringLiteral("more"), more}};
    }
    if (token.isEmpty() || !validName(name)) return invalid;
    const auto src = QFile::encodeName(name);
    if (op == QStringLiteral("mkdir")) {
        if (mkdirat(dir.fd, src, 0700)) return failed;
    } else {
        struct stat s {};
        if (fstatat(dir.fd, src, &s, AT_SYMLINK_NOFOLLOW) || s.st_uid != geteuid()
            || (!S_ISDIR(s.st_mode) && !(S_ISREG(s.st_mode) && s.st_nlink == 1))) return invalid;
        if (op == QStringLiteral("delete")) {
            if (unlinkat(dir.fd, src, S_ISDIR(s.st_mode) ? AT_REMOVEDIR : 0)) return failed;
        } else if (op == QStringLiteral("move")) {
            Directory target;
            if (!validName(other) || !target.resolve(roots, dest)) return invalid;
            if (renameat2(dir.fd, src, target.fd, QFile::encodeName(other), RENAME_NOREPLACE)) return failed;
        } else if (op == QStringLiteral("download") || op == QStringLiteral("copy")) {
            const int fd = dir.readFile(name);
            if (fd < 0) return denied;
            auto file = QSharedPointer<Download>::create(fd);
            if (op == QStringLiteral("download")) {
                download = file;
            } else {
                Incoming copy;
                const auto temp = copy.prepare(roots, dest, other);
                if (temp.isEmpty() || !file->copy(temp) || copy.commit(false).isEmpty()) return failed;
            }
        } else return invalid;
    }
    return {};
}
}
