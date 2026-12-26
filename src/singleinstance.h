// One window per session: the first instance owns a D-Bus name, and a later
// launch hands it its arguments and exits.
#pragma once

#include <QDBusConnection>
#include <QObject>
#include <QStringList>

class SingleInstance : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "echotorrent.App")

public:
    static constexpr const char *defaultService = "echotorrent.App";

    explicit SingleInstance(const QString &service = defaultService,
                            const QDBusConnection &bus = QDBusConnection::sessionBus(), QObject *parent = nullptr);
    ~SingleInstance() override;

    // True when this process is now the one instance.
    bool claim();
    // Gives the running instance these targets; false if it didn't take them.
    bool handOver(const QStringList &targets, const QString &activationToken) const;

public slots:
    Q_SCRIPTABLE void open(const QStringList &targets, const QString &activationToken);

signals:
    void opened(const QStringList &targets, const QString &activationToken);

private:
    QString m_service;
    QDBusConnection m_bus;
    bool m_owner = false;
};
