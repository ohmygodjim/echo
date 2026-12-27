#include "vpn.h"

#include "backend.h"
#include "rootside.h"

Vpn::Vpn(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    connect(backend, &Backend::vpnChanged, this, [this](const VpnStatus &status) {
        const QVariantList before = detected();
        m_status = status;
        if (detected() != before)
            emit detectedChanged();
        emit changed();
    });
    connect(backend, &Backend::applyFinished, this, &Vpn::applyFinished);
}

QVariantList Vpn::detected() const {
    QVariantList list;
    for (const Tunnel &t : m_status.detected)
        list << QVariantMap{{"interface", t.interface},
                            {"provider", t.provider},
                            {"kind", t.kind},
                            {"connected", t.connected},
                            {"carriesPublicRoute", t.carriesPublicRoute},
                            {"usable", t.usable},
                            {"unusableReason", t.unusableReason},
                            {"canConnect", t.canConnect},
                            {"location", t.location},
                            {"approved", t.approved},
                            {"onDemand", t.onDemand}};
    return list;
}

void Vpn::connectVpn() {
    if (!m_status.connected && !m_status.connecting)
        m_backend->connectVpn();
}

void Vpn::applyLock() {
    if (!m_status.applying)
        m_backend->applyLock();
}

void Vpn::detect() {
    m_backend->detectVpns();
}

void Vpn::selectInterface(const QString &interface) {
    if (!m_status.applying && RootSide::validInterfaceName(interface))
        m_backend->selectInterface(interface);
}

QString Vpn::validateInterface(const QString &interface) const {
    return m_backend->validateInterface(interface);
}
