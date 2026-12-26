#include "vpn.h"

#include "backend.h"

Vpn::Vpn(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    connect(backend, &Backend::vpnChanged, this, [this](const VpnStatus &status) {
        m_connected = status.connected;
        m_connecting = status.connecting;
        m_location = status.location;
        m_locked = status.locked;
        m_statusText = status.statusText;
        m_exposed = status.exposed;
        emit changed();
    });
}

void Vpn::connectVpn() {
    if (!m_connected && !m_connecting)
        m_backend->connectVpn();
}
