/**
 * SPDX-FileCopyrightText: 2013 Albert Vaca <albertvaka@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
 */

#ifndef BATTERYPLUGIN_H
#define BATTERYPLUGIN_H

#include <core/kdeconnectplugin.h>

#define PACKET_TYPE_BATTERY QStringLiteral("kdeconnect.battery")
#define PACKET_TYPE_BATTERY_REQUEST QStringLiteral("kdeconnect.battery.request")

class BatteryPlugin : public KdeConnectPlugin
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.kdeconnect.device.battery")
    Q_PROPERTY(int charge READ charge NOTIFY refreshed)
    Q_PROPERTY(bool isCharging READ isCharging NOTIFY refreshed)
    Q_PROPERTY(double temperature READ temperature NOTIFY refreshed)
    Q_PROPERTY(int plugged READ plugged NOTIFY refreshed)
    Q_PROPERTY(int status READ status NOTIFY refreshed)
    Q_PROPERTY(int health READ health NOTIFY refreshed)
    Q_PROPERTY(QString technology READ technology NOTIFY refreshed)
    Q_PROPERTY(int cycleCount READ cycleCount NOTIFY refreshed)

public:
    explicit BatteryPlugin(QObject *parent, const QVariantList &args);

    bool receivePacket(const NetworkPacket &np) override;
    void connected() override;
    QString dbusPath() const override;

    int charge() const;
    bool isCharging() const;
    double temperature() const;
    int plugged() const;
    int status() const;
    int health() const;
    QString technology() const;
    int cycleCount() const;

Q_SIGNALS:
    Q_SCRIPTABLE void refreshed(bool isCharging, int charge);

private:
    void slotChargeChanged();

    // Keep these values in sync with THRESHOLD* constants in
    // kdeconnect-android:BatteryPlugin.java
    // see README for their meaning
    enum ThresholdBatteryEvent { ThresholdNone = 0, ThresholdBatteryLow = 1 };

    int m_charge = -1;
    bool m_isCharging = false;
    double m_temperature = -1.0;
    int m_plugged = 0;
    int m_status = 0;
    int m_health = 0;
    QString m_technology;
    int m_cycleCount = -1;
};

#endif
