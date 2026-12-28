// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
#include "pcfiles.h"
#include <cassert>

int main()
{
    QTemporaryDir temp(QDir::homePath() + "/cc-test-XXXXXX");
    assert(temp.isValid());
    QVariantMap roots;
    PcFiles::grant(roots, QDir::homePath());
    assert(roots.isEmpty());
    PcFiles::grant(roots, temp.path());
    assert(roots.size() == 1);
    const auto id = roots.firstKey();
    roots = QJsonDocument::fromJson(QJsonDocument::fromVariant(roots).toJson()).toVariant().toMap();
    QSharedPointer<QFile> download;
    auto run = [&](QString op, QString path, QString name = {}, QString to = {}) {
        return PcFiles::request(roots, {{"op", op}, {"path", path}, {"name", name},
            {"dest", id}, {"to", to}}, download);
    };
    assert(run("mkdir", id, "子").isEmpty());
    assert(run("mkdir", id, "../escape").contains("error"));
    assert(run("list", id + "/..").contains("error"));
    assert(run("list", "/tmp").contains("error"));
    assert(QFile::link("/tmp", temp.filePath("link")));
    assert(run("list", id + "/link").contains("error"));
    assert(run("download", id, "link").contains("error"));
    for (int i = 0; i < 2; ++i) {
        PcFiles::Incoming incoming;
        QFile output(incoming.prepare(roots, id, "a b.txt"));
        assert(output.open(QIODevice::WriteOnly));
        assert(output.write("hello") == 5);
        output.close();
        assert(incoming.commit(true) == temp.filePath(i ? "(1) a b.txt" : "a b.txt"));
    }
    assert(run("list", id)["entries"].toList().size() == 3);
    assert(run("copy", id, "a b.txt", "copy").isEmpty());
    assert(run("move", id, "copy", "a b.txt").contains("error"));
    assert(run("move", id, "copy", "renamed").isEmpty());
    assert(run("download", id, "renamed").isEmpty());
    assert(download && download->open(QIODevice::ReadOnly) && download->readAll() == "hello");
    assert(run("delete", id, "renamed").isEmpty());
    assert(!QFile::exists(temp.filePath("renamed")));
    PcFiles::grant(roots, {});
    assert(run("list", id).contains("error"));
    puts("PASS: grants, paths, links, staged uploads, duplicates, copy, move, download, delete, revoke");
}
