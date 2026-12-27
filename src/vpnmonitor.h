// What the kernel says about VPNs: whether the one in use is up with its
// address, and which tunnels there are. Changes arrive over netlink (links,
// addresses, routes and policy rules), so nothing is polled.
#pragma once

#include <QHash>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QObject>
#include <QTimer>
#include <functional>

#include "rpcoptions.h"
#include "vpndetect.h"

class QProcess;
class QSocketNotifier;

class VpnMonitor : public QObject {
    Q_OBJECT

public:
    VpnMonitor(const RpcOptions &options, QObject *parent = nullptr);
    ~VpnMonitor() override;

    void start();
    // The lock changed: another interface or address.
    void setOptions(const RpcOptions &options);
    bool connected() const { return m_connected; }
    bool connecting() const { return m_process != nullptr; }
    // The server's place as vpnStateFile has it, when connected. Only for show.
    QString location() const { return m_location; }

    // Looks again now whether the VPN is on. Cheap.
    void refresh();
    // Looks again now for tunnels, and asks NetworkManager about them.
    void detect();
    // As last looked.
    const VpnDetect::Snapshot &snapshot() const { return m_snapshot; }
    QList<VpnDetect::Candidate> candidates() const { return VpnDetect::candidates(m_snapshot); }
    // A recognised name for that interface, else empty.
    QString provider(const QString &interface) const;
    // NetworkManager's profile for it, else empty.
    QString nmUuid(const QString &interface) const { return m_nm.value(interface).uuid; }
    // What would connect the VPN on that interface; invalid where nothing can.
    Providers::Command command(const QString &interface) const;
    // Runs it. Only for an explicit request from the user. problem is
    // translated, empty on success.
    void connectVpn(const Providers::Command &command, std::function<void(bool ok, const QString &problem)> done);

    static bool interfaceHolds(const QString &interface, const QString &address);
    // A link that is down keeps its addresses but carries nothing.
    static bool carries(QNetworkInterface::InterfaceFlags flags, const QList<QHostAddress> &held,
                        const QString &address);

signals:
    void changed();

private:
    QString readLocation() const;
    void askNetworkManager();
    void nmcli(const QStringList &arguments, std::function<void(const QByteArray &)> then);
    QString described() const;

    RpcOptions m_options;
    QSocketNotifier *m_notifier = nullptr;
    QProcess *m_process = nullptr;
    int m_netlink = -1;
    bool m_connected = false;
    QString m_location;
    VpnDetect::Snapshot m_snapshot;
    QHash<QString, Providers::NmLink> m_nm; // by interface
    QTimer m_settle;                        // gathers a burst of changes into one look
    QString m_described;
    int m_asking = 0; // which question to NetworkManager is the newest
};
