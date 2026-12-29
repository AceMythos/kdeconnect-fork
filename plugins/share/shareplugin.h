/**
 * SPDX-FileCopyrightText: 2013 Albert Vaca <albertvaka@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
 */

#ifndef SHAREPLUGIN_H
#define SHAREPLUGIN_H

#include <QElapsedTimer>
#include <QPointer>
#include <QUuid>

#include <core/compositefiletransferjob.h>
#include <core/kdeconnectplugin.h>

#define PACKET_TYPE_SHARE_REQUEST QStringLiteral("kdeconnect.share.request")
#define PACKET_TYPE_SHARE_REQUEST_UPDATE QStringLiteral("kdeconnect.share.request.update")

class SharePlugin : public KdeConnectPlugin
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.kdeconnect.device.share")

public:
    explicit SharePlugin(QObject *parent, const QVariantList &args);

    /// Helper method, QDBus won't recognize QUrl
    Q_SCRIPTABLE void shareUrl(const QString &url)
    {
        shareUrl(QUrl(url), false);
    }
    Q_SCRIPTABLE void shareUrls(const QStringList &urls);
    Q_SCRIPTABLE void shareTracked(const QString &url, const QString &id);
    Q_SCRIPTABLE QString setPcFolder(const QString &path);
    Q_SCRIPTABLE void shareText(const QString &text);
    Q_SCRIPTABLE void openFile(const QString &file)
    {
        shareUrl(QUrl(file), true);
    }

    bool receivePacket(const NetworkPacket &np) override;
    void connected() override
    {
    }
    QString dbusPath() const override;

private Q_SLOTS:
    void openDestinationFolder();

Q_SIGNALS:
    Q_SCRIPTABLE void uploadStatus(const QString &id, quint64 sent, quint64 total, const QString &state);
    Q_SCRIPTABLE void shareReceived(const QString &url);
    Q_SCRIPTABLE void transferStarted(const QString &transferId, const QString &fileName, quint64 totalBytes);
    Q_SCRIPTABLE void transferProgress(const QString &transferId, quint64 bytesTransferred, quint64 totalBytes, int percent);
    Q_SCRIPTABLE void transferFinished(const QString &transferId, const QString &url);
    Q_SCRIPTABLE void transferFailed(const QString &transferId, int errorCode, const QString &errorString);

private:
    QVariantMap pcFolders() const;
    void pcRequest(const QVariantMap &request);
    void pcReply(const QString &id, QVariantMap result);
    int m_pendingRequests = 0;
    void finished(KJob *job, const qint64 dateCreated, const qint64 dateModified, const bool open);
    void shareUrl(const QUrl &url, bool open, const QString &id = {});
    QUrl destinationDir() const;
    QUrl getFileDestination(const QString filename) const;
    void setDateModified(const QUrl &destination, const qint64 timestamp);
    void setDateCreated(const QUrl &destination, const qint64 timestamp);

    QPointer<CompositeFileTransferJob> m_compositeJob;
    QElapsedTimer m_progressThrottle;
};
#endif
