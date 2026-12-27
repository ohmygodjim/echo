// The QML singleton Vpn. Only lockState "on" means protected.
#pragma once

#include <QObject>
#include <QVariantList>

#include "types.h"

class Backend;

class Vpn : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(bool connecting READ connecting NOTIFY changed)
    Q_PROPERTY(QString location READ location NOTIFY changed)
    Q_PROPERTY(bool locked READ locked NOTIFY changed)
    Q_PROPERTY(QString statusText READ statusText NOTIFY changed)
    Q_PROPERTY(bool exposed READ exposed NOTIFY changed)
    Q_PROPERTY(QString lockState READ lockState NOTIFY changed)
    Q_PROPERTY(bool applying READ applying NOTIFY changed)
    Q_PROPERTY(QString applyMessage READ applyMessage NOTIFY changed)
    Q_PROPERTY(bool configured READ configured NOTIFY changed)
    Q_PROPERTY(QString providerName READ providerName NOTIFY changed)
    Q_PROPERTY(QString interfaceName READ interfaceName NOTIFY changed)
    Q_PROPERTY(QString selectedInterface READ selectedInterface NOTIFY changed)
    Q_PROPERTY(bool pendingApply READ pendingApply NOTIFY changed)
    Q_PROPERTY(bool canConnect READ canConnect NOTIFY changed)
    Q_PROPERTY(QString connectError READ connectError NOTIFY changed)
    Q_PROPERTY(bool scanning READ scanning NOTIFY changed)
    Q_PROPERTY(QVariantList detected READ detected NOTIFY detectedChanged)

public:
    explicit Vpn(Backend *backend, QObject *parent = nullptr);

    bool connected() const { return m_status.connected; }
    bool connecting() const { return m_status.connecting; }
    QString location() const { return m_status.location; }
    bool locked() const { return m_status.locked; }
    QString statusText() const { return m_status.statusText; }
    bool exposed() const { return m_status.exposed; }
    QString lockState() const { return Lock::name(m_status.lockState); }
    bool applying() const { return m_status.applying; }
    QString applyMessage() const { return m_status.applyMessage; }
    bool configured() const { return m_status.configured; }
    QString providerName() const { return m_status.providerName; }
    QString interfaceName() const { return m_status.interfaceName; }
    QString selectedInterface() const {
        return m_status.selectedInterface.isEmpty() ? m_status.interfaceName : m_status.selectedInterface;
    }
    bool pendingApply() const { return selectedInterface() != m_status.interfaceName; }
    bool canConnect() const { return m_status.canConnect; }
    QString connectError() const { return m_status.connectError; }
    bool scanning() const { return m_status.scanning; }
    QVariantList detected() const;

    // Call these from a click and from nothing else.
    Q_INVOKABLE void connectVpn();
    Q_INVOKABLE void applyLock();
    Q_INVOKABLE void detect();
    Q_INVOKABLE void selectInterface(const QString &interface);
    Q_INVOKABLE QString validateInterface(const QString &interface) const;

signals:
    void changed();
    // Only when the list itself differs, so picking from it doesn't rebuild it.
    void detectedChanged();
    void applyFinished(bool ok, const QString &message);

private:
    Backend *m_backend;
    VpnStatus m_status;
};
