/**
 * SPDX-FileCopyrightText: 2013 Albert Vaca <albertvaka@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
 */

#include "shareplugin.h"
#include "pcfiles.h"
#include "core/kdeconnectconfig.h"
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

#include <QDBusConnection>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QMimeData>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>

#include <KApplicationTrader>
#include <KIO/Job>
#include <KIO/MkpathJob>
// KJobTracker intentionally not included — cosmic-connect handles progress display
#include <KLocalizedString>
#include <KNotification>
#include <KPluginFactory>
#include <KSystemClipboard>

#include "core/daemon.h"
#include "core/filetransferjob.h"
#include "plugin_share_debug.h"

K_PLUGIN_CLASS_WITH_JSON(SharePlugin, "kdeconnect_share.json")

SharePlugin::SharePlugin(QObject *parent, const QVariantList &args)
    : KdeConnectPlugin(parent, args)
    , m_compositeJob()
{
}

static const auto foldersKey = QStringLiteral("cosmicPcFoldersV1");

QVariantMap SharePlugin::pcFolders() const
{
    if (!device()->isPaired() || !device()->isReachable()) return {};
    const auto stored = KdeConnectConfig::instance().getDeviceProperty(device()->id(), foldersKey);
    return QJsonDocument::fromJson(stored.toUtf8()).toVariant().toMap();
}

QString SharePlugin::setPcFolder(const QString &path)
{
    if (!device()->isPaired() || !device()->isReachable()) return QStringLiteral("Error: Device disconnected");
    auto roots = pcFolders();
    const auto message = PcFiles::grant(roots, path);
    // Trusted device properties survive a reconnect and are removed on unpair.
    KdeConnectConfig::instance().setDeviceProperty(device()->id(), foldersKey,
        QString::fromUtf8(QJsonDocument::fromVariant(roots).toJson(QJsonDocument::Compact)));
    if (pcFolders() != roots) return QStringLiteral("Error: Could not save access settings");
    return message;
}

void SharePlugin::pcReply(const QString &id, QVariantMap result)
{
    if (id.isEmpty() || !device()->isPaired() || !device()->isReachable()) return;
    result.insert(QStringLiteral("id"), id);
    NetworkPacket reply(PACKET_TYPE_SHARE_REQUEST);
    reply.set(QStringLiteral("pcReply"), result);
    sendPacket(reply);
}

void SharePlugin::pcRequest(const QVariantMap &request)
{
    const auto id = request.value(QStringLiteral("id")).toString();
    if (id.isEmpty() || id.size() > 64 || !device()->isPaired() || !device()->isReachable()) return;
    if (m_pendingRequests >= 4) {
        pcReply(id, PcFiles::failure(QStringLiteral("PC busy. Try again.")));
        return;
    }
    const auto roots = pcFolders();
    const auto op = request.value(QStringLiteral("op")).toString();
    if (op == QStringLiteral("list") || op == QStringLiteral("copy")) {
        ++m_pendingRequests;
        auto watcher = new QFutureWatcher<QVariantMap>(this);
        connect(watcher, &QFutureWatcher<QVariantMap>::finished, this, [this, watcher, roots, id]() {
            --m_pendingRequests;
            pcReply(id, roots == pcFolders() ? watcher->result() : PcFiles::failure(QStringLiteral("Folder access changed")));
            watcher->deleteLater();
        });
        watcher->setFuture(QtConcurrent::run([roots, request]() {
            QSharedPointer<QFile> unused;
            return PcFiles::request(roots, request, unused);
        }));
        return;
    }
    QSharedPointer<QFile> file;
    auto result = PcFiles::request(roots, request, file);
    if (file) {
        NetworkPacket packet(PACKET_TYPE_SHARE_REQUEST);
        packet.set(QStringLiteral("filename"), request.value(QStringLiteral("name")).toString());
        packet.setPayload(file, file->size());
        if (!sendPacket(packet)) result = PcFiles::failure(QStringLiteral("Could not queue download"));
    }
    pcReply(id, result);
}

QUrl SharePlugin::destinationDir() const
{
    const QString defaultDownloadPath = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    QUrl dir = QUrl::fromLocalFile(config()->getString(QStringLiteral("incoming_path"), defaultDownloadPath));

    if (dir.path().contains(QLatin1String("%1"))) {
        dir.setPath(dir.path().arg(device()->name()));
    }

    KJob *job = KIO::mkpath(dir);
    bool ret = job->exec();
    if (!ret) {
        qWarning() << "couldn't create" << dir;
    }

    return dir;
}

QUrl SharePlugin::getFileDestination(const QString filename) const
{
    const QUrl dir = destinationDir().adjusted(QUrl::StripTrailingSlash);
    QUrl destination(dir);
    destination.setPath(dir.path() + QStringLiteral("/") + filename, QUrl::DecodedMode);
    return destination;
}

static QString cleanFilename(const QString &filename)
{
    int idx = filename.lastIndexOf(QLatin1Char('/'));
    return idx >= 0 ? filename.mid(idx + 1) : filename;
}

void SharePlugin::setDateModified(const QUrl &destination, const qint64 timestamp)
{
    QFile receivedFile(destination.toLocalFile());
    if (!receivedFile.exists() || !receivedFile.open(QIODevice::ReadWrite | QIODevice::Text)) {
        return;
    }
    receivedFile.setFileTime(QDateTime::fromMSecsSinceEpoch(timestamp), QFileDevice::FileTime(QFileDevice::FileModificationTime));
}

void SharePlugin::setDateCreated(const QUrl &destination, const qint64 timestamp)
{
    QFile receivedFile(destination.toLocalFile());
    if (!receivedFile.exists() || !receivedFile.open(QIODevice::ReadWrite | QIODevice::Text)) {
        return;
    }
    receivedFile.setFileTime(QDateTime::fromMSecsSinceEpoch(timestamp), QFileDevice::FileTime(QFileDevice::FileBirthTime));
}

bool SharePlugin::receivePacket(const NetworkPacket &np)
{
    if (np.has(QStringLiteral("pcRequest"))) {
        pcRequest(np.body().value(QStringLiteral("pcRequest")).toMap());
        return true;
    }
    /*
        //TODO: Write a test like this
        if (np.type() == PACKET_TYPE_PING) {

            qCDebug(KDECONNECT_PLUGIN_SHARE) << "sending file" << (QDesktopServices::storageLocation(QDesktopServices::HomeLocation) + "/.bashrc");

            NetworkPacket out(PACKET_TYPE_SHARE_REQUEST);
            out.set("filename", mDestinationDir + "itworks.txt");
            AutoClosingQFile* file = new AutoClosingQFile(QDesktopServices::storageLocation(QDesktopServices::HomeLocation) + "/.bashrc"); //Test file to
       transfer

            out.setPayload(file, file->size());

            device()->sendPacket(out);

            return true;

        }
    */

    qCDebug(KDECONNECT_PLUGIN_SHARE) << "File transfer";

    if (np.hasPayload() || np.has(QStringLiteral("filename"))) {
        //         qCDebug(KDECONNECT_PLUGIN_SHARE) << "receiving file" << filename << "in" << dir << "into" << destination;
        const QString filename = cleanFilename(np.get<QString>(QStringLiteral("filename"), QString::number(QDateTime::currentMSecsSinceEpoch())));
        if (filename.isEmpty() || filename == QStringLiteral(".") || filename == QStringLiteral("..") || filename.contains(QChar::Null)) return false;
        QUrl destination;
        QSharedPointer<PcFiles::Incoming> incoming;
        const auto token = np.get<QString>(QStringLiteral("pcDestination"));
        const auto receipt = np.get<QString>(QStringLiteral("pcReceipt"));
        if (np.has(QStringLiteral("pcDestination"))) {
            incoming = QSharedPointer<PcFiles::Incoming>::create();
            const auto temp = incoming->prepare(pcFolders(), token, filename);
            if (temp.isEmpty()) {
                pcReply(receipt, PcFiles::failure(QStringLiteral("Cannot save to selected folder. Check PC access.")));
                return false;
            }
            destination = QUrl::fromLocalFile(temp);
        } else {
            destination = getFileDestination(filename);
        }

        if (np.hasPayload()) {
            qint64 dateCreated = np.get<qint64>(QStringLiteral("creationTime"), QDateTime::currentMSecsSinceEpoch());
            qint64 dateModified = np.get<qint64>(QStringLiteral("lastModified"), QDateTime::currentMSecsSinceEpoch());
            const bool open = np.get<bool>(QStringLiteral("open"), false);

            if (!m_compositeJob) {
                m_compositeJob = new CompositeFileTransferJob(device()->id());
                m_compositeJob->setProperty("destUrl", incoming ? QUrl::fromLocalFile(incoming->dir.path).toString() : destination.adjusted(QUrl::RemoveFilename).toString());
                m_compositeJob->setProperty("immediateProgressReporting", true);
                // registerJob intentionally skipped — cosmic-connect shows its own progress
            }

            FileTransferJob *job = np.createPayloadTransferJob(destination);
            job->setOriginName(device()->name() + QStringLiteral(": ") + filename);
            job->setAutoRenameIfDestinatinonExists(true);

            const QString transferId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            const quint64 totalBytes = np.payloadSize() >= 0 ? static_cast<quint64>(np.payloadSize()) : 0;
            m_progressThrottle.invalidate();
            Q_EMIT transferStarted(transferId, filename, totalBytes);

            connect(job, QOverload<KJob *, KJob::Unit, qulonglong>::of(&KJob::processedAmount), this, [this, transferId](KJob *j, KJob::Unit unit, qulonglong amount) {
                if (unit != KJob::Bytes)
                    return;
                if (m_progressThrottle.isValid() && m_progressThrottle.elapsed() < 150)
                    return;
                m_progressThrottle.start();
                qulonglong total = j->totalAmount(KJob::Bytes);
                Q_EMIT transferProgress(transferId, amount, total > 0 ? total : 0, static_cast<int>(j->percent()));
            });

            connect(job, &KJob::result, this, [this, dateCreated, dateModified, open, transferId, incoming, token, receipt](KJob *job) -> void {
                if (incoming) {
                    PcFiles::Directory check;
                    QString path;
                    if (!job->error() && check.resolve(pcFolders(), token)
                        && PcFiles::identity(check.fd) == PcFiles::identity(incoming->dir.fd)) {
                        setDateModified(qobject_cast<FileTransferJob *>(job)->destination(), dateModified);
                        path = incoming->commit(true);
                    }
                    if (path.isEmpty()) {
                        const auto error = job->error() ? job->errorString() : QStringLiteral("Destination unavailable");
                        Q_EMIT transferFailed(transferId, 1, error);
                        pcReply(receipt, PcFiles::failure(error));
                    } else {
                        const auto url = QUrl::fromLocalFile(path).toString();
                        Q_EMIT shareReceived(url);
                        Q_EMIT transferFinished(transferId, url);
                        pcReply(receipt, {});
                    }
                    return;
                }
                finished(job, dateCreated, dateModified, open);
                if (!job->error()) {
                    FileTransferJob *ftjob = qobject_cast<FileTransferJob *>(job);
                    Q_EMIT transferFinished(transferId, ftjob ? ftjob->destination().toString() : QString());
                } else {
                    Q_EMIT transferFailed(transferId, job->error(), job->errorString());
                }
            });
            m_compositeJob->addSubjob(job);

            if (!m_compositeJob->isRunning()) {
                m_compositeJob->start();
            }
        } else {
            QFile file(destination.toLocalFile());
            const bool created = file.open(QIODevice::WriteOnly | QIODevice::NewOnly);
            file.close();
            if (incoming) {
                const auto path = created ? incoming->commit(true) : QString();
                if (!path.isEmpty()) Q_EMIT shareReceived(QUrl::fromLocalFile(path).toString());
                pcReply(receipt, path.isEmpty() ? PcFiles::failure(QStringLiteral("Could not save empty file")) : QVariantMap());
            }
        }
    } else if (np.has(QStringLiteral("text"))) {
        QString text = np.get<QString>(QStringLiteral("text"));

        auto mimeData = new QMimeData;
        mimeData->setText(text);
        KSystemClipboard::instance()->setMimeData(mimeData, QClipboard::Clipboard);

        QUrl url;
        QStringList lines = text.split(QStringLiteral("\n"), Qt::SkipEmptyParts);
        if (lines.count()) {
            url.setUrl(lines[lines.count() - 1].trimmed());
        }

        KNotification *notif = new KNotification(QStringLiteral("textShareReceived"));
        notif->setComponentName(QStringLiteral("kdeconnect"));
        notif->setText(text);
        notif->setTitle(i18nc("@info Some piece of text was received from a connected device", "Shared text from %1 copied to clipboard", device()->name()));
        QStringList actions;
        actions << i18nc("@action:button Edit text with default text editor", "Open in Text Editor");
        if (url.isValid() && (url.scheme() == QStringLiteral("http") || url.scheme() == QStringLiteral("https"))) {
            qDebug() << url;
            actions << i18nc("@action:button Open URL with default app", "Open Link");
        }
        notif->setActions(actions);

        connect(notif, &KNotification::action1Activated, this, [this, text]() {
            KService::Ptr service = KApplicationTrader::preferredService(QStringLiteral("text/plain"));
            const QString defaultApp = service ? service->desktopEntryName() : QString();

            if (defaultApp == QLatin1String("org.kde.kate") || defaultApp == QLatin1String("org.kde.kwrite")) {
                QProcess *proc = new QProcess();
                connect(proc, SIGNAL(finished(int)), proc, SLOT(deleteLater()));
                proc->start(defaultApp.section(QStringLiteral("."), 2, 2), QStringList(QStringLiteral("--stdin")));
                proc->write(text.toUtf8());
                proc->closeWriteChannel();
            } else {
                QTemporaryFile tmpFile;
                tmpFile.setFileTemplate(QStringLiteral("kdeconnect-XXXXXX.txt"));
                tmpFile.setAutoRemove(false);
                tmpFile.open();
                tmpFile.write(text.toUtf8());
                tmpFile.close();

                const QString fileName = tmpFile.fileName();
                QDesktopServices::openUrl(QUrl::fromLocalFile(fileName));
                Q_EMIT shareReceived(fileName);
            }
        });

        connect(notif, &KNotification::action2Activated, this, [this, url]() {
            QDesktopServices::openUrl(url);
            Q_EMIT shareReceived(url.toString());
        });

        notif->sendEvent();

    } else if (np.has(QStringLiteral("url"))) {
        QUrl url = QUrl::fromEncoded(np.get<QByteArray>(QStringLiteral("url")));
        QDesktopServices::openUrl(url);
        Q_EMIT shareReceived(url.toString());
    } else {
        qCDebug(KDECONNECT_PLUGIN_SHARE) << "Error: Nothing attached!";
    }

    return true;
}

void SharePlugin::finished(KJob *job, const qint64 dateModified, const qint64 dateCreated, const bool open)
{
    FileTransferJob *ftjob = qobject_cast<FileTransferJob *>(job);
    if (ftjob && !job->error()) {
        Q_EMIT shareReceived(ftjob->destination().toString());
        setDateCreated(ftjob->destination(), dateCreated);
        setDateModified(ftjob->destination(), dateModified);
        qCDebug(KDECONNECT_PLUGIN_SHARE) << "File transfer finished." << ftjob->destination();
        if (open) {
            QDesktopServices::openUrl(ftjob->destination());
        }
    } else {
        qCDebug(KDECONNECT_PLUGIN_SHARE) << "File transfer failed." << (ftjob ? ftjob->destination() : QUrl());
    }
}

void SharePlugin::openDestinationFolder()
{
    QDesktopServices::openUrl(destinationDir());
}

void SharePlugin::shareTracked(const QString &url, const QString &id)
{
    const QUrl source(url);
    if (!source.isLocalFile() || !QFileInfo(source.toLocalFile()).isFile() || id.isEmpty() || id.size() > 100) {
        Q_EMIT uploadStatus(id, 0, 0, QStringLiteral("failed"));
        return;
    }
    shareUrl(source, false, id);
}

void SharePlugin::shareUrl(const QUrl &url, bool open, const QString &id)
{
    NetworkPacket packet(PACKET_TYPE_SHARE_REQUEST);
    if (url.isLocalFile()) {
        QSharedPointer<QFile> ioFile(new QFile(url.toLocalFile()));
        // Local metadata only: the request ID is never serialized onto the wire.
        if (!id.isEmpty()) {
            ioFile->setProperty("uploadId", id);
        }

        if (!ioFile->exists()) {
            if (!id.isEmpty()) {
                Q_EMIT uploadStatus(id, 0, 0, QStringLiteral("failed"));
            }
            Daemon::instance()->reportError(i18n("Could not share file"), i18n("%1 does not exist", url.toLocalFile()));
            return;
        } else {
            QFileInfo info(*ioFile);
            packet.setPayload(ioFile, ioFile->size());
            packet.set<QString>(QStringLiteral("filename"), QUrl(url).fileName());
            packet.set<qint64>(QStringLiteral("creationTime"), info.birthTime().toMSecsSinceEpoch());
            packet.set<qint64>(QStringLiteral("lastModified"), info.lastModified().toMSecsSinceEpoch());
            packet.set<bool>(QStringLiteral("open"), open);
        }
    } else {
        packet.set<QString>(QStringLiteral("url"), url.toString());
    }
    if (!sendPacket(packet) && !id.isEmpty()) {
        Q_EMIT uploadStatus(id, 0, 0, QStringLiteral("failed"));
    }
}

void SharePlugin::shareUrls(const QStringList &urls)
{
    for (const QString &url : urls) {
        shareUrl(QUrl(url), false);
    }
}

void SharePlugin::shareText(const QString &text)
{
    NetworkPacket packet(PACKET_TYPE_SHARE_REQUEST);
    packet.set<QString>(QStringLiteral("text"), text);
    sendPacket(packet);
}

QString SharePlugin::dbusPath() const
{
    return QStringLiteral("/modules/kdeconnect/devices/") + device()->id() + QStringLiteral("/share");
}

#include "shareplugin.moc"
