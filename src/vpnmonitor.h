// The VPN tunnel: up only when its link is up and holds its address.
// Changes arrive from the kernel over netlink, so nothing is polled.
#pragma once

#include <QHostAddress>
#include <QNetworkInterface>
#include <QObject>
#include <functional>

#include "rpcoptions.h"

class QProcess;
class QSocketNotifier;

class VpnMonitor : public QObject {
    Q_OBJECT

public:
    VpnMonitor(const RpcOptions &options, QObject *parent = nullptr);
    ~VpnMonitor() override;

    void start();
    bool connected() const { return m_connected; }
    bool connecting() const { return m_process != nullptr; }
    // The server's place as vpnStateFile has it, when connected. Only for show.
    QString location() const { return m_location; }

    // Looks again now.
    void refresh();
    // Runs the helper. Only for an explicit request from the user.
    void connectVpn(std::function<void(bool ok, const QString &detail)> done);

    static bool interfaceHolds(const QString &interface, const QString &address);
    // A link that is down keeps its addresses but carries nothing.
    static bool carries(QNetworkInterface::InterfaceFlags flags, const QList<QHostAddress> &held,
                        const QString &address);

signals:
    void changed();

private:
    QString readLocation() const;

    RpcOptions m_options;
    QSocketNotifier *m_notifier = nullptr;
    QProcess *m_process = nullptr;
    int m_netlink = -1;
    bool m_connected = false;
    QString m_location;
};
