// The QML singleton Vpn.
#pragma once

#include <QObject>

class Backend;

class Vpn : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(bool connecting READ connecting NOTIFY changed)
    Q_PROPERTY(QString location READ location NOTIFY changed)
    Q_PROPERTY(bool locked READ locked NOTIFY changed)
    Q_PROPERTY(QString statusText READ statusText NOTIFY changed)
    Q_PROPERTY(bool exposed READ exposed NOTIFY changed)

public:
    explicit Vpn(Backend *backend, QObject *parent = nullptr);

    bool connected() const { return m_connected; }
    bool connecting() const { return m_connecting; }
    QString location() const { return m_location; }
    bool locked() const { return m_locked; }
    QString statusText() const { return m_statusText; }
    bool exposed() const { return m_exposed; }

    // Call this from a click and from nothing else.
    Q_INVOKABLE void connectVpn();

signals:
    void changed();

private:
    Backend *m_backend;
    bool m_connected = false;
    bool m_connecting = false;
    QString m_location;
    bool m_locked = false;
    QString m_statusText;
    bool m_exposed = false;
};
