#pragma once

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

// A gpufancontrol target: this machine, or another host reached by SSH. The
// host owns both the readings command (nvidia-smi) and the write command
// (set-fan) so the two always agree on where they land.
struct Host {
    enum Kind { Local, Ssh };
    QString name;
    Kind kind = Local;
    QString target;                 // ssh user@host; empty for Local
    QString setFanPath;             // path to set-fan on the host; default /usr/local/bin/set-fan

    // The command + args to run for a tool. For SSH, wraps with the batch-mode
    // options that keep the GUI from blocking on a password prompt or a dead
    // host.
    QStringList commandAndArgs(const QString &program, const QStringList &args) const;
};

// The app's state. Polls `nvidia-smi` for per-GPU fan % and temperature,
// and drives the `set-fan` CLI through QProcess to change them. The commands
// go through a selected Host so the app can also drive another machine over
// SSH. The hosts come from ~/.config/gpufancontrol/hosts.json, which is
// created on first run with just the local entry.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList gpus READ gpus NOTIFY gpusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QStringList hosts READ hosts NOTIFY hostsChanged)
    Q_PROPERTY(int activeHost READ activeHost NOTIFY activeHostChanged)

public:
    // The constructor arguments let tests inject a fake nvidia-smi and a
    // temp hosts file. With no overrides the backend reads the real file.
    explicit Backend(QObject *parent = nullptr, const QString &hostsFile = {},
                     const QString &nvidiaSmiOverride = {}, int pollMs = 1000);

    QVariantList gpus() const { return m_gpus; }
    QString status() const { return m_status; }
    QStringList hosts() const;
    int activeHost() const { return m_activeIndex; }

    Q_INVOKABLE void setFan(int gpuIndex, int percent);
    Q_INVOKABLE void setAuto(int gpuIndex);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void setActiveHost(int index);

    // Hosts dialog support: expose the full host records (name, kind, target,
    // setFan) so the dialog can edit them; `saveHosts` replaces the list on
    // disk and in memory; `testHost` probes one host and emits `testResult`.
    Q_INVOKABLE QVariantList hostRecords() const;
    Q_INVOKABLE void saveHosts(const QVariantList &hosts, int activeIndex);
    Q_INVOKABLE void testHost(int index);

    // v0.3.0 — parse one `set-fan list-amd` JSON blob into row maps.
    // Static so the test suite can exercise it without wiring a fake
    // set-fan QProcess. Returns an empty list on malformed input.
    static QVariantList parseAmdListJson(const QByteArray &json);

signals:
    void gpusChanged();
    void statusChanged();
    void hostsChanged();
    void activeHostChanged();
    void testResult(int index, bool ok, const QString &message);

private:
    void onSmiFinished(int exitCode, QProcess::ExitStatus status);
    void onAmdFinished(int exitCode, QProcess::ExitStatus status);
    void mergeAndEmit();
    void setStatus(const QString &s);
    void loadHosts();
    void writeDefaultHosts();
    void persistHosts();
    const Host &active() const { return m_hosts[m_activeIndex]; }

    QString m_hostsFile;
    QString m_nvidiaSmiOverride;    // when set, bypasses the Host's command for nvidia-smi
    QString m_setFanOverride;       // when set, bypasses the Host's command for set-fan (tests)
    QList<Host> m_hosts;
    int m_activeIndex = 0;
    QVariantList m_gpus;
    QVariantList m_nvidiaRows;      // from nvidia-smi this cycle
    QVariantList m_amdRows;         // from set-fan list-amd this cycle
    QString m_status;
    // v0.3.0 — fan-state cache is now keyed by "<vendor>:<index>" so
    // AMD and NVIDIA card indices don't collide (both start at 0 on a
    // mixed host like b550).
    QHash<QString, bool> m_manual;
    QHash<QString, int> m_target;
    QProcess m_smi;
    QProcess m_amd;
    QTimer m_timer;
};
