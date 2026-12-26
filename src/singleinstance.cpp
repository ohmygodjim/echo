#include "singleinstance.h"

#include <QDBusMessage>

namespace {
const char *const objectPath = "/echotorrent/App";
}

SingleInstance::SingleInstance(const QString &service, const QDBusConnection &bus, QObject *parent)
    : QObject(parent), m_service(service), m_bus(bus) {}

SingleInstance::~SingleInstance() {
    if (m_owner) {
        m_bus.unregisterService(m_service);
        m_bus.unregisterObject(objectPath);
    }
}

bool SingleInstance::claim() {
    // The object goes up first, so a launch that sees the name can call it.
    if (!m_bus.registerObject(objectPath, this, QDBusConnection::ExportScriptableSlots))
        return false;
    m_owner = m_bus.registerService(m_service);
    if (!m_owner)
        m_bus.unregisterObject(objectPath);
    return m_owner;
}

bool SingleInstance::handOver(const QStringList &targets, const QString &activationToken) const {
    QDBusMessage call = QDBusMessage::createMethodCall(m_service, objectPath, "echotorrent.App", "open");
    call << targets << activationToken;
    return m_bus.call(call, QDBus::Block, 5000).type() == QDBusMessage::ReplyMessage;
}

void SingleInstance::open(const QStringList &targets, const QString &activationToken) {
    emit opened(targets, activationToken);
}
