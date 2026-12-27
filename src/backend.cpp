#include "backend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVariantMap>

namespace {

QStringList smiArgs() {
    return {QStringLiteral("--query-gpu=index,name,fan.speed,temperature.gpu"),
            QStringLiteral("--format=csv,noheader,nounits")};
}

QString defaultSetFanPath() {
    const QString env = qEnvironmentVariable("GPUFANCONTROL_SETFAN");
    if (!env.isEmpty())
        return env;
    const QString installed = QStringLiteral("/usr/local/bin/set-fan");
    if (QFileInfo::exists(installed))
        return installed;
    return QDir::homePath() + QStringLiteral("/Work/gpufancontrol/system/scripts/set-fan");
}

QString defaultHostsFile() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
                        + QStringLiteral("/gpufancontrol");
    QDir().mkpath(dir);
    return dir + QStringLiteral("/hosts.json");
}

}  // namespace

QStringList Host::commandAndArgs(const QString &program, const QStringList &args) const {
    const QString setFan = setFanPath.isEmpty() ? QStringLiteral("/usr/local/bin/set-fan") : setFanPath;
    // Program is a logical name ("nvidia-smi" or "set-fan"); resolve per host.
    // set-fan needs UID 0 (NV-CONTROL requirement), so it goes through sudo
    // (NOPASSWD rule in /etc/sudoers.d/gpufancontrol). nvidia-smi is
    // unprivileged and stays direct. GPUFANCONTROL_SUDO overrides the wrapper
    // (empty = none) for tests and hosts using a different escalator.
    const bool needsSudo = program == QStringLiteral("set-fan");
    const QString resolved = needsSudo ? setFan : program;
    QStringList sudoWrap;
    if (needsSudo) {
        const QString sudo = qEnvironmentVariableIsSet("GPUFANCONTROL_SUDO")
                                 ? qEnvironmentVariable("GPUFANCONTROL_SUDO")
                                 : QStringLiteral("sudo -n");
        if (!sudo.trimmed().isEmpty())
            sudoWrap = sudo.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    }
    if (kind == Local)
        return sudoWrap + QStringList{resolved} + args;
    // BatchMode so a password prompt never hangs the GUI; a short connect
    // timeout and server-alive interval so a dead or slow host fails fast.
    QStringList ssh{
        QStringLiteral("ssh"),
        QStringLiteral("-o"), QStringLiteral("BatchMode=yes"),
        QStringLiteral("-o"), QStringLiteral("ConnectTimeout=5"),
        QStringLiteral("-o"), QStringLiteral("ServerAliveInterval=10"),
        target,
    };
    return ssh + sudoWrap + QStringList{resolved} + args;
}

Backend::Backend(QObject *parent, const QString &hostsFile, const QString &nvidiaSmiOverride, int pollMs)
    : QObject(parent),
      m_hostsFile(hostsFile.isEmpty() ? defaultHostsFile() : hostsFile),
      m_nvidiaSmiOverride(nvidiaSmiOverride),
      // v0.3.0 — tests can inject a fake set-fan through this env var
      // the same way the nvidia-smi override works. Production reads it
      // once at construction, so later changes don't surprise a running
      // poll loop.
      m_setFanOverride(qEnvironmentVariable("GPUFANCONTROL_SETFAN_OVERRIDE")) {
    loadHosts();
    connect(&m_smi, &QProcess::finished, this, &Backend::onSmiFinished);
    connect(&m_amd, &QProcess::finished, this, &Backend::onAmdFinished);
    connect(&m_timer, &QTimer::timeout, this, &Backend::refresh);
    m_timer.start(pollMs);
    refresh();
}

QStringList Backend::hosts() const {
    QStringList names;
    for (const Host &h : m_hosts)
        names << h.name;
    return names;
}

void Backend::loadHosts() {
    QFile f(m_hostsFile);
    if (!f.exists()) {
        writeDefaultHosts();
    }
    if (!f.open(QIODevice::ReadOnly)) {
        m_hosts = {Host{QStringLiteral("this machine"), Host::Local, QString(), defaultSetFanPath()}};
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    const QJsonObject root = doc.object();
    m_hosts.clear();
    for (const QJsonValue &v : root.value(QStringLiteral("hosts")).toArray()) {
        const QJsonObject o = v.toObject();
        Host h;
        h.name = o.value(QStringLiteral("name")).toString();
        h.kind = o.value(QStringLiteral("kind")).toString() == QStringLiteral("ssh") ? Host::Ssh : Host::Local;
        h.target = o.value(QStringLiteral("target")).toString();
        h.setFanPath = o.value(QStringLiteral("setFan")).toString();
        if (h.kind == Host::Local && h.setFanPath.isEmpty())
            h.setFanPath = defaultSetFanPath();
        m_hosts << h;
    }
    if (m_hosts.isEmpty())
        m_hosts << Host{QStringLiteral("this machine"), Host::Local, QString(), defaultSetFanPath()};
    m_activeIndex = qBound(0, root.value(QStringLiteral("activeIndex")).toInt(0), int(m_hosts.size()) - 1);
}

void Backend::writeDefaultHosts() {
    QJsonObject local{
        {QStringLiteral("name"), QStringLiteral("this machine")},
        {QStringLiteral("kind"), QStringLiteral("local")},
    };
    QJsonObject root{
        {QStringLiteral("hosts"), QJsonArray{local}},
        {QStringLiteral("activeIndex"), 0},
    };
    QFile f(m_hostsFile);
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(root).toJson());
}

void Backend::persistHosts() {
    QJsonArray arr;
    for (const Host &h : m_hosts) {
        QJsonObject o{
            {QStringLiteral("name"), h.name},
            {QStringLiteral("kind"), h.kind == Host::Ssh ? QStringLiteral("ssh") : QStringLiteral("local")},
        };
        if (!h.target.isEmpty())
            o[QStringLiteral("target")] = h.target;
        if (!h.setFanPath.isEmpty())
            o[QStringLiteral("setFan")] = h.setFanPath;
        arr << o;
    }
    QJsonObject root{
        {QStringLiteral("hosts"), arr},
        {QStringLiteral("activeIndex"), m_activeIndex},
    };
    QFile f(m_hostsFile);
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(root).toJson());
}

QVariantList Backend::hostRecords() const {
    QVariantList out;
    for (const Host &h : m_hosts) {
        QVariantMap row;
        row[QStringLiteral("name")] = h.name;
        row[QStringLiteral("kind")] = h.kind == Host::Ssh ? QStringLiteral("ssh") : QStringLiteral("local");
        row[QStringLiteral("target")] = h.target;
        row[QStringLiteral("setFan")] = h.setFanPath;
        out << row;
    }
    return out;
}

void Backend::saveHosts(const QVariantList &hosts, int activeIndex) {
    QList<Host> next;
    for (const QVariant &v : hosts) {
        const QVariantMap m = v.toMap();
        Host h;
        h.name = m.value(QStringLiteral("name")).toString();
        h.kind = m.value(QStringLiteral("kind")).toString() == QStringLiteral("ssh") ? Host::Ssh : Host::Local;
        h.target = m.value(QStringLiteral("target")).toString();
        h.setFanPath = m.value(QStringLiteral("setFan")).toString();
        next << h;
    }
    if (next.isEmpty())
        return;
    m_hosts = next;
    m_activeIndex = qBound(0, activeIndex, int(m_hosts.size()) - 1);
    persistHosts();
    emit hostsChanged();
    emit activeHostChanged();
    m_gpus.clear();
    emit gpusChanged();
    if (m_smi.state() != QProcess::NotRunning) {
        m_smi.kill();
        m_smi.waitForFinished(500);
    }
    refresh();
}

void Backend::testHost(int index) {
    if (index < 0 || index >= m_hosts.size())
        return;
    QStringList argv;
    if (!m_nvidiaSmiOverride.isEmpty())
        argv = QStringList{m_nvidiaSmiOverride, QStringLiteral("--query-gpu=count"),
                           QStringLiteral("--format=csv,noheader")};
    else
        argv = m_hosts[index].commandAndArgs(QStringLiteral("nvidia-smi"),
                                             {QStringLiteral("--query-gpu=count"),
                                              QStringLiteral("--format=csv,noheader")});
    const QString program = argv.takeFirst();
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p, index](int code, QProcess::ExitStatus st) {
        const bool ok = st == QProcess::NormalExit && code == 0;
        const QString out = ok ? QString::fromUtf8(p->readAllStandardOutput()).trimmed()
                               : QString::fromUtf8(p->readAllStandardError()).trimmed();
        emit testResult(index, ok, ok ? tr("ok — %1 GPUs").arg(out) : out);
        p->deleteLater();
    });
    p->start(program, argv);
}

void Backend::setActiveHost(int index) {
    if (index < 0 || index >= m_hosts.size() || index == m_activeIndex)
        return;
    m_activeIndex = index;
    emit activeHostChanged();
    m_gpus.clear();
    emit gpusChanged();
    // Kill an in-flight poll on the old host so its late answer doesn't
    // land on the new host's view.
    if (m_smi.state() != QProcess::NotRunning) {
        m_smi.kill();
        m_smi.waitForFinished(500);
    }
    // Persist so the next launch restores the last-selected host.
    persistHosts();
    refresh();
}

void Backend::refresh() {
    // Kick both vendor pollers in parallel. mergeAndEmit() stitches
    // their outputs once each has landed in its own cache; a missing
    // vendor is treated as "no cards of that kind", not an error.
    if (m_smi.state() == QProcess::NotRunning) {
        QStringList argv;
        if (!m_nvidiaSmiOverride.isEmpty()) {
            argv = QStringList{m_nvidiaSmiOverride} + smiArgs();
        } else {
            argv = active().commandAndArgs(QStringLiteral("nvidia-smi"), smiArgs());
        }
        const QString program = argv.takeFirst();
        m_smi.start(program, argv);
    }
    if (m_amd.state() == QProcess::NotRunning) {
        QStringList argv;
        if (!m_setFanOverride.isEmpty()) {
            argv = QStringList{m_setFanOverride, QStringLiteral("list-amd")};
        } else {
            argv = active().commandAndArgs(QStringLiteral("set-fan"),
                                           {QStringLiteral("list-amd")});
        }
        const QString program = argv.takeFirst();
        m_amd.start(program, argv);
    }
}

void Backend::onSmiFinished(int exitCode, QProcess::ExitStatus status) {
    m_nvidiaRows.clear();
    if (status != QProcess::NormalExit || exitCode != 0) {
        // Only surface the error when there are no AMD rows either —
        // on an all-AMD host (no NVIDIA driver present) nvidia-smi
        // failing is the normal case, not a user-facing problem.
        const QString err = QString::fromUtf8(m_smi.readAllStandardError()).trimmed();
        if (m_amdRows.isEmpty())
            setStatus(tr("nvidia-smi failed: %1").arg(err));
        mergeAndEmit();
        return;
    }
    const QString out = QString::fromUtf8(m_smi.readAllStandardOutput());
    for (const QString &line : out.split('\n', Qt::SkipEmptyParts)) {
        const QStringList parts = line.split(',');
        if (parts.size() < 4)
            continue;
        const int idx = parts[0].trimmed().toInt();
        const QString name = parts[1].trimmed();
        const QString fan = parts[2].trimmed();
        const QString temp = parts[3].trimmed();
        const QString key = QStringLiteral("nvidia:%1").arg(idx);
        QVariantMap row;
        row[QStringLiteral("index")] = idx;
        row[QStringLiteral("vendor")] = QStringLiteral("nvidia");
        row[QStringLiteral("name")] = name;
        row[QStringLiteral("fanPct")] = fan == "[N/A]" ? -1 : qRound(fan.toDouble());
        row[QStringLiteral("tempC")] = temp == "[N/A]" ? -1 : qRound(temp.toDouble());
        row[QStringLiteral("manual")] = m_manual.value(key, false);
        row[QStringLiteral("target")] = m_target.value(key, 0);
        // NVIDIA cards always have a controllable fan when they are on
        // the proprietary driver + headless Xorg on :1; the GUI treats
        // hasFan/hasPwm uniformly regardless of vendor.
        row[QStringLiteral("hasFan")] = true;
        row[QStringLiteral("hasPwm")] = true;
        m_nvidiaRows << row;
    }
    mergeAndEmit();
}

QVariantList Backend::parseAmdListJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    QVariantList rows;
    for (const QJsonValue &cv : doc.object().value(QStringLiteral("cards")).toArray()) {
        if (!cv.isObject()) continue;
        const QJsonObject c = cv.toObject();
        QVariantMap row;
        row[QStringLiteral("index")] = c.value(QStringLiteral("index")).toInt();
        row[QStringLiteral("vendor")] = QStringLiteral("amd");
        row[QStringLiteral("name")] = c.value(QStringLiteral("name")).toString();
        row[QStringLiteral("pci")] = c.value(QStringLiteral("pci")).toString();
        row[QStringLiteral("renderNode")] = c.value(QStringLiteral("renderNode")).toString();
        // amdgpu temp is already in °C integer in list-amd output.
        const QJsonValue t = c.value(QStringLiteral("tempC"));
        row[QStringLiteral("tempC")] = t.isDouble() ? int(t.toDouble()) : -1;
        const QJsonValue pwmPct = c.value(QStringLiteral("pwmPct"));
        row[QStringLiteral("fanPct")] = pwmPct.isDouble() ? int(pwmPct.toDouble()) : -1;
        const QJsonValue fanRpm = c.value(QStringLiteral("fanRpm"));
        row[QStringLiteral("fanRpm")] = fanRpm.isDouble() ? int(fanRpm.toDouble()) : -1;
        // pwm1_enable: 1 manual, 2 firmware auto, 0 no control. The
        // parser seeds `manual` from the hardware state; onAmdFinished
        // layers our in-process override on top so a user's action
        // doesn't flicker back in the single-poll gap.
        const int pwmEnable = c.value(QStringLiteral("pwmEnable")).toInt(-1);
        row[QStringLiteral("manual")] = (pwmEnable == 1);
        row[QStringLiteral("target")] = 0;
        row[QStringLiteral("hasFan")] = c.value(QStringLiteral("hasFan")).toBool();
        row[QStringLiteral("hasPwm")] = c.value(QStringLiteral("hasPwm")).toBool();
        rows << row;
    }
    return rows;
}

void Backend::onAmdFinished(int exitCode, QProcess::ExitStatus status) {
    m_amdRows.clear();
    if (status != QProcess::NormalExit || exitCode != 0) {
        // set-fan missing on an all-NVIDIA host (fresh install without
        // gpufancontrol set-fan on the target) must not spam errors —
        // leave the AMD section empty and let the NVIDIA rows render.
        mergeAndEmit();
        return;
    }
    const QByteArray out = m_amd.readAllStandardOutput();
    m_amdRows = parseAmdListJson(out);
    // Layer our in-process cache over the hardware-reported state so a
    // user's recent setFan/setAuto doesn't flicker back during the
    // single poll it takes for pwm1_enable to settle.
    for (int i = 0; i < m_amdRows.size(); ++i) {
        QVariantMap r = m_amdRows[i].toMap();
        const QString key = QStringLiteral("amd:%1").arg(r.value("index").toInt());
        if (m_manual.contains(key)) r["manual"] = m_manual.value(key);
        if (m_target.contains(key)) r["target"] = m_target.value(key);
        m_amdRows[i] = r;
    }
    mergeAndEmit();
}

void Backend::mergeAndEmit() {
    QVariantList merged = m_nvidiaRows;
    merged.append(m_amdRows);
    if (merged != m_gpus) {
        m_gpus = merged;
        emit gpusChanged();
    }
}

// v0.3.0 — look up the currently-shown row for (vendor, index). Row
// positions can drift as cards hot-plug, so we match on content, not
// list position. Returns an empty map (`isEmpty()` true) when no such
// row is in m_gpus.
static QVariantMap rowFor(const QVariantList &gpus, const QString &vendor, int index) {
    for (const QVariant &v : gpus) {
        const QVariantMap r = v.toMap();
        if (r.value("vendor").toString() == vendor && r.value("index").toInt() == index)
            return r;
    }
    return {};
}

// Build the set-fan argv for one target row. amd uses `set-fan amd
// <idx> <pct|auto>`; nvidia uses the legacy `set-fan <idx> <pct|auto>`.
// The caller still wraps with sudo via Host::commandAndArgs.
static QStringList setFanArgsFor(const QString &vendor, int index, const QString &arg) {
    if (vendor == QStringLiteral("amd"))
        return {QStringLiteral("amd"), QString::number(index), arg};
    return {QString::number(index), arg};
}

void Backend::setFan(int gpuIndex, int percent) {
    // v0.3.0 — gpuIndex alone is ambiguous on a mixed host, so match
    // (vendor, index) from the current rows. If somehow the QML asks
    // for an index we don't know, fall back to NVIDIA (the legacy
    // path pre-v0.3) so pre-v0.3 QML bindings still work.
    percent = qBound(0, percent, 100);
    QString vendor = QStringLiteral("nvidia");
    QVariantMap row = rowFor(m_gpus, QStringLiteral("nvidia"), gpuIndex);
    if (row.isEmpty()) {
        row = rowFor(m_gpus, QStringLiteral("amd"), gpuIndex);
        if (!row.isEmpty()) vendor = QStringLiteral("amd");
    }
    // Refuse writes on a card with no controllable fan node. AMD
    // passive cards (RX 550 LP with no fan header) land here — the
    // GUI slider is disabled for such rows, but a scripted call via
    // the Q_INVOKABLE path could still try; this is the backstop.
    if (!row.isEmpty() && vendor == QStringLiteral("amd")) {
        if (!row.value("hasPwm").toBool() && !row.value("hasFan").toBool()) {
            setStatus(tr("amd card %1: passive / no controllable fan").arg(gpuIndex));
            return;
        }
    }

    const QString key = QStringLiteral("%1:%2").arg(vendor).arg(gpuIndex);
    m_manual[key] = true;
    m_target[key] = percent;

    QStringList argv = active().commandAndArgs(
        QStringLiteral("set-fan"), setFanArgsFor(vendor, gpuIndex, QString::number(percent)));
    const QString program = argv.takeFirst();
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this,
            [this, p, vendor, gpuIndex, percent](int code, QProcess::ExitStatus st) {
        if (st != QProcess::NormalExit || code != 0)
            setStatus(tr("set-fan %1 %2 %3%% failed: %4")
                          .arg(vendor).arg(gpuIndex).arg(percent)
                          .arg(QString::fromUtf8(p->readAllStandardError()).trimmed()));
        else
            setStatus(tr("%1 %2: fan at %3%%").arg(vendor).arg(gpuIndex).arg(percent));
        p->deleteLater();
    });
    p->start(program, argv);

    // Optimistic UI update so the slider doesn't snap back to the old
    // value between the write and the next poll.
    for (int i = 0; i < m_gpus.size(); ++i) {
        QVariantMap r = m_gpus[i].toMap();
        if (r.value("vendor").toString() == vendor && r.value("index").toInt() == gpuIndex) {
            r["manual"] = true;
            r["target"] = percent;
            m_gpus[i] = r;
        }
    }
    emit gpusChanged();
}

void Backend::setAuto(int gpuIndex) {
    QString vendor = QStringLiteral("nvidia");
    if (rowFor(m_gpus, QStringLiteral("nvidia"), gpuIndex).isEmpty()
        && !rowFor(m_gpus, QStringLiteral("amd"), gpuIndex).isEmpty())
        vendor = QStringLiteral("amd");
    const QString key = QStringLiteral("%1:%2").arg(vendor).arg(gpuIndex);
    m_manual[key] = false;
    QStringList argv = active().commandAndArgs(
        QStringLiteral("set-fan"), setFanArgsFor(vendor, gpuIndex, QStringLiteral("auto")));
    const QString program = argv.takeFirst();
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this,
            [this, p, vendor, gpuIndex](int code, QProcess::ExitStatus st) {
        if (st != QProcess::NormalExit || code != 0)
            setStatus(tr("set-fan %1 %2 auto failed: %3")
                          .arg(vendor).arg(gpuIndex)
                          .arg(QString::fromUtf8(p->readAllStandardError()).trimmed()));
        else
            setStatus(tr("%1 %2: firmware auto").arg(vendor).arg(gpuIndex));
        p->deleteLater();
    });
    p->start(program, argv);
    for (int i = 0; i < m_gpus.size(); ++i) {
        QVariantMap row = m_gpus[i].toMap();
        if (row.value("vendor").toString() == vendor && row.value("index").toInt() == gpuIndex) {
            row["manual"] = false;
            m_gpus[i] = row;
        }
    }
    emit gpusChanged();
}

void Backend::setStatus(const QString &s) {
    if (s == m_status)
        return;
    m_status = s;
    emit statusChanged();
}
