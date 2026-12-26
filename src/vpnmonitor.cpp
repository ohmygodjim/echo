#include "vpnmonitor.h"

#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSocketNotifier>
#include <QTimer>

#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <unistd.h>

VpnMonitor::VpnMonitor(const RpcOptions &options, QObject *parent) : QObject(parent), m_options(options) {}

VpnMonitor::~VpnMonitor() {
    // Quitting must not kill the helper halfway through connecting; it is
    // left to finish on its own.
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->disconnect(this);
        m_process->setParent(nullptr);
    }
    delete m_notifier;
    if (m_netlink >= 0)
        ::close(m_netlink);
}

void VpnMonitor::start() {
    if (m_netlink < 0) {
        m_netlink = ::socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
        sockaddr_nl address{};
        address.nl_family = AF_NETLINK;
        address.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR;
        if (m_netlink >= 0 && ::bind(m_netlink, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0) {
            m_notifier = new QSocketNotifier(m_netlink, QSocketNotifier::Read, this);
            connect(m_notifier, &QSocketNotifier::activated, this, [this] {
                // What changed doesn't matter, only how things stand now.
                char buffer[8192];
                while (::recv(m_netlink, buffer, sizeof buffer, 0) > 0) {
                }
                refresh();
            });
        }
    }
    m_connected = interfaceHolds(m_options.vpnInterface, m_options.bindV4);
    m_location = m_connected ? readLocation() : QString();
}

bool VpnMonitor::interfaceHolds(const QString &interface, const QString &address) {
    const QNetworkInterface found = QNetworkInterface::interfaceFromName(interface);
    if (!found.isValid())
        return false;
    QList<QHostAddress> held;
    for (const QNetworkAddressEntry &entry : found.addressEntries())
        held << entry.ip();
    return carries(found.flags(), held, address);
}

bool VpnMonitor::carries(QNetworkInterface::InterfaceFlags flags, const QList<QHostAddress> &held,
                         const QString &address) {
    if (!(flags & QNetworkInterface::IsUp))
        return false;
    const QHostAddress wanted(address);
    for (const QHostAddress &one : held)
        if (one.isEqual(wanted, QHostAddress::StrictConversion))
            return true;
    return false;
}

QString VpnMonitor::readLocation() const {
    QFile file(m_options.vpnStateFile);
    // A pipe or a device would block the window.
    if (!QFileInfo(m_options.vpnStateFile).isFile() || !file.open(QIODevice::ReadOnly))
        return {};
    const QJsonObject state = QJsonDocument::fromJson(file.read(1 << 20)).object();
    return state.value("last").toObject().value("location").toString().simplified().left(60);
}

void VpnMonitor::refresh() {
    const bool connected = interfaceHolds(m_options.vpnInterface, m_options.bindV4);
    const QString location = connected ? readLocation() : QString();
    if (connected == m_connected && location == m_location)
        return;
    m_connected = connected;
    m_location = location;
    emit changed();
}

void VpnMonitor::connectVpn(std::function<void(bool, const QString &)> done) {
    const QString program = m_options.vpnConnectCommand.value(0);
    if (m_process)
        return done(false, {});
    if (program.isEmpty() || !QFileInfo(program).isExecutable())
        return done(false, {});
    m_process = new QProcess(this);
    m_process->setStandardOutputFile(QProcess::nullDevice());
    auto *timeout = new QTimer(m_process);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, m_process, &QProcess::kill);
    const auto finish = [this, done](bool ok) {
        if (!m_process)
            return;
        QProcess *process = std::exchange(m_process, nullptr);
        const QString detail = QString::fromUtf8(process->readAllStandardError())
                                   .trimmed().section('\n', -1).left(200);
        process->deleteLater();
        refresh();
        done(ok, detail);
        emit changed();
    };
    connect(m_process, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit && code == 0);
    });
    connect(m_process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(false);
    });
    timeout->start(90000);
    m_process->start(program, m_options.vpnConnectCommand.mid(1));
    emit changed();
}
