#include "vpnmonitor.h"

#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSocketNotifier>

#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <unistd.h>

VpnMonitor::VpnMonitor(const RpcOptions &options, QObject *parent) : QObject(parent), m_options(options) {
    m_settle.setSingleShot(true);
    m_settle.setInterval(200);
    connect(&m_settle, &QTimer::timeout, this, &VpnMonitor::detect);
}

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
        address.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR | RTMGRP_IPV4_ROUTE
            | RTMGRP_IPV6_ROUTE;
        if (m_netlink >= 0 && ::bind(m_netlink, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0) {
            // Policy rules have no bit in the old mask.
            for (const int group : {RTNLGRP_IPV4_RULE, RTNLGRP_IPV6_RULE})
                ::setsockopt(m_netlink, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &group, sizeof group);
            m_notifier = new QSocketNotifier(m_netlink, QSocketNotifier::Read, this);
            connect(m_notifier, &QSocketNotifier::activated, this, [this] {
                // What changed doesn't matter, only how things stand now.
                char buffer[8192];
                while (::recv(m_netlink, buffer, sizeof buffer, 0) > 0) {
                }
                refresh();
                if (!m_settle.isActive())
                    m_settle.start();
            });
        }
    }
    m_connected = interfaceHolds(m_options.vpnInterface, m_options.bindV4);
    m_location = m_connected ? readLocation() : QString();
    detect();
}

void VpnMonitor::setOptions(const RpcOptions &options) {
    if (options.vpnInterface == m_options.vpnInterface && options.bindV4 == m_options.bindV4)
        return;
    m_options = options;
    refresh();
    if (!m_settle.isActive())
        m_settle.start();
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

// Everything detection can show, to tell whether anything did change.
QString VpnMonitor::described() const {
    QString all;
    for (const VpnDetect::Candidate &c : candidates())
        all += QString("%1 %2 %3 %4 %5 %6\n").arg(c.link.name).arg(c.link.index).arg(int(c.problem))
                   .arg(c.carries6).arg(c.link.v4.join(','), provider(c.link.name));
    return all + QString::number(m_snapshot.valid);
}

void VpnMonitor::detect() {
    m_settle.stop();
    m_snapshot = m_options.snapshot ? m_options.snapshot() : VpnDetect::take(::getuid());
    if (const QString now = described(); now != m_described) {
        m_described = now;
        emit changed();
    }
    if (!m_options.commandLine)
        askNetworkManager();
}

void VpnMonitor::nmcli(const QStringList &arguments, std::function<void(const QByteArray &)> then) {
    auto *process = new QProcess(this);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LC_ALL", "C");
    process->setProcessEnvironment(environment);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::finished, this, [process, then](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        if (status == QProcess::NormalExit && code == 0)
            then(process->readAllStandardOutput().left(1 << 20));
    });
    connect(process, &QProcess::errorOccurred, process, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            process->deleteLater();
    });
    QTimer::singleShot(5000, process, &QProcess::kill);
    process->start(m_options.programs.nmcli, arguments);
}

// For the profile behind each link, and behind the locked one while it is away,
// so that it can still be connected.
void VpnMonitor::askNetworkManager() {
    if (m_options.programs.nmcli.isEmpty() || !QFileInfo(m_options.programs.nmcli).isExecutable()
        || !QFileInfo("/run/NetworkManager").isDir())
        return;
    const int asking = ++m_asking;
    const auto publish = [this] {
        if (const QString now = described(); now != m_described) {
            m_described = now;
            emit changed();
        }
    };
    nmcli({"-t", "-f", "DEVICE,STATE,CON-UUID,CONNECTION", "device"},
          [this, asking, publish](const QByteArray &devices) {
              if (asking != m_asking)
                  return;
              m_nm.clear();
              for (const Providers::NmLink &link : Providers::parseNmDevices(devices))
                  m_nm.insert(link.interface, link);
              publish();
              if (m_snapshot.find(m_options.vpnInterface))
                  return;
              nmcli({"-t", "-f", "UUID,TYPE", "connection", "show"}, [this, asking, publish](const QByteArray &list) {
                  QStringList arguments{"-g", "connection.uuid,connection.interface-name,connection.id",
                                        "connection", "show"};
                  const QStringList uuids = Providers::parseNmWireGuard(list);
                  if (asking != m_asking || uuids.isEmpty())
                      return;
                  for (const QString &uuid : uuids)
                      arguments << "uuid" << uuid;
                  nmcli(arguments, [this, asking, publish](const QByteArray &profiles) {
                      if (asking != m_asking)
                          return;
                      for (const Providers::NmLink &link : Providers::parseNmProfiles(profiles))
                          // NetworkManager lists what it merely sees as a
                          // profile too: only those with no link now count.
                          if (!m_nm.contains(link.interface) && !m_snapshot.find(link.interface))
                              m_nm.insert(link.interface, link);
                      publish();
                  });
              });
          });
}

QString VpnMonitor::provider(const QString &interface) const {
    Providers::Facts facts;
    facts.interface = interface;
    if (const VpnDetect::Link *link = m_snapshot.find(interface))
        facts.v4 = link->v4;
    facts.profile = m_nm.value(interface).profile;
    // systemd keeps this link for as long as the unit is up.
    facts.wgQuick = QFileInfo("/run/systemd/units/invocation:wg-quick@" + interface + ".service").isSymLink();
    return Providers::name(facts);
}

Providers::Command VpnMonitor::command(const QString &interface) const {
    return Providers::connectCommand(m_options.vpnConnectCommand, provider(interface), nmUuid(interface),
                                     m_options.programs);
}

void VpnMonitor::connectVpn(const Providers::Command &command,
                            std::function<void(bool, const QString &)> done) {
    if (m_process)
        return done(false, {});
    if (!command.isValid())
        return done(false, {});
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    // No prompt can be answered: it fails instead.
    m_process->setStandardInputFile(QProcess::nullDevice());
    auto *timeout = new QTimer(m_process);
    timeout->setSingleShot(true);
    auto late = std::make_shared<bool>(false);
    connect(timeout, &QTimer::timeout, m_process, [process = m_process, late] {
        *late = true;
        process->kill();
    });
    const auto finish = [this, command, done, late](bool ok) {
        if (!m_process)
            return;
        QProcess *process = std::exchange(m_process, nullptr);
        const QString problem = ok ? QString()
            : Providers::connectProblem(command, m_options.programs, process->readAll().right(65536), *late);
        process->deleteLater();
        refresh();
        detect();
        done(ok, problem);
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
    m_process->start(command.program, command.arguments);
    emit changed();
}
