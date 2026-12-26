// The QML singleton Engine: the engine's state, the totals, and the actions
// that aren't about one torrent. actionFinished is the one place every action
// in the app reports to, for a toast.
#pragma once

#include <QObject>
#include <QUrl>
#include <qqmlregistration.h>

class Backend;
class FilePicker;
struct EngineStatus;

class Engine : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString stateText READ stateText NOTIFY changed)
    Q_PROPERTY(qint64 downRate READ downRate NOTIFY changed)
    Q_PROPERTY(qint64 upRate READ upRate NOTIFY changed)
    Q_PROPERTY(qint64 freeBytes READ freeBytes NOTIFY changed)
    Q_PROPERTY(bool driveMounted READ driveMounted NOTIFY changed)
    Q_PROPERTY(QString driveName READ driveName NOTIFY changed)
    Q_PROPERTY(bool altSpeed READ altSpeed WRITE setAltSpeed NOTIFY changed)
    Q_PROPERTY(double prepareProgress READ prepareProgress NOTIFY changed)
    Q_PROPERTY(bool vpnBlocked READ vpnBlocked NOTIFY changed)
    // A drive that can be ejected is there.
    Q_PROPERTY(bool driveRemovable READ driveRemovable NOTIFY changed)
    Q_PROPERTY(bool ejecting READ ejecting NOTIFY changed)

public:
    enum State { Stopped, Starting, Ready, Preparing, Error };
    Q_ENUM(State)

    explicit Engine(Backend *backend, QObject *parent = nullptr);

    State state() const { return m_state; }
    QString stateText() const { return m_stateText; }
    qint64 downRate() const { return m_downRate; }
    qint64 upRate() const { return m_upRate; }
    qint64 freeBytes() const { return m_freeBytes; }
    bool driveMounted() const { return m_driveMounted; }
    QString driveName() const { return m_driveName; }
    bool altSpeed() const { return m_altSpeed; }
    void setAltSpeed(bool on);
    double prepareProgress() const { return m_prepareProgress; }
    bool vpnBlocked() const { return m_vpnBlocked; }
    bool driveRemovable() const { return m_driveRemovable; }
    bool ejecting() const { return m_ejecting; }

    // Lowercase, as the command line prints it.
    static QString stateName(State state);
    static bool isMagnet(const QString &text);

    Q_INVOKABLE void addMagnet(const QString &text);
    Q_INVOKABLE void addFile(const QUrl &url);
    Q_INVOKABLE void pauseAll();
    Q_INVOKABLE void resumeAll();
    Q_INVOKABLE void eject();
    Q_INVOKABLE void startEngine();
    Q_INVOKABLE void stopEngine();
    // The desktop's own file dialog; what is chosen there is added.
    Q_INVOKABLE void browseTorrent();
    // Tests hand in their own; otherwise it is the portal's.
    void setFilePicker(FilePicker *picker);

    void report(const QString &action, bool ok, const QString &message);

signals:
    void changed();
    void actionFinished(const QString &action, bool ok, const QString &message);
    void torrentFileChosen();
    // An unplugged drive is back, and what ran on it is being checked and
    // resumed.
    void driveReturned(const QString &driveName);

private:
    void update(const EngineStatus &status);

    Backend *m_backend;
    FilePicker *m_picker = nullptr;
    State m_state = Stopped;
    QString m_stateText;
    qint64 m_downRate = 0;
    qint64 m_upRate = 0;
    qint64 m_freeBytes = 0;
    bool m_driveMounted = false;
    QString m_driveName;
    bool m_altSpeed = false;
    double m_prepareProgress = -1;
    bool m_vpnBlocked = false;
    bool m_driveRemovable = false;
    bool m_ejecting = false;
};
