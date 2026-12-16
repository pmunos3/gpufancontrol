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
      m_nvidiaSmiOverride(nvidiaSmiOverride) {
    loadHosts();
    connect(&m_smi, &QProcess::finished, this, &Backend::onSmiFinished);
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
    if (m_smi.state() != QProcess::NotRunning)
        return;
    QStringList argv;
    if (!m_nvidiaSmiOverride.isEmpty()) {
        argv = QStringList{m_nvidiaSmiOverride} + smiArgs();
    } else {
        argv = active().commandAndArgs(QStringLiteral("nvidia-smi"), smiArgs());
    }
    const QString program = argv.takeFirst();
    m_smi.start(program, argv);
}

void Backend::onSmiFinished(int exitCode, QProcess::ExitStatus status) {
    if (status != QProcess::NormalExit || exitCode != 0) {
        setStatus(tr("nvidia-smi failed: %1").arg(QString::fromUtf8(m_smi.readAllStandardError()).trimmed()));
        return;
    }
    const QString out = QString::fromUtf8(m_smi.readAllStandardOutput());
    QVariantList rows;
    for (const QString &line : out.split('\n', Qt::SkipEmptyParts)) {
        const QStringList parts = line.split(',');
        if (parts.size() < 4)
            continue;
        const int idx = parts[0].trimmed().toInt();
        const QString name = parts[1].trimmed();
        const QString fan = parts[2].trimmed();
        const QString temp = parts[3].trimmed();
        QVariantMap row;
        row[QStringLiteral("index")] = idx;
        row[QStringLiteral("name")] = name;
        row[QStringLiteral("fanPct")] = fan == "[N/A]" ? -1 : qRound(fan.toDouble());
        row[QStringLiteral("tempC")] = temp == "[N/A]" ? -1 : qRound(temp.toDouble());
        row[QStringLiteral("manual")] = m_manual.value(idx, false);
        row[QStringLiteral("target")] = m_target.value(idx, 0);
        rows << row;
    }
    if (rows != m_gpus) {
        m_gpus = rows;
        emit gpusChanged();
    }
}

void Backend::setFan(int gpuIndex, int percent) {
    percent = qBound(0, percent, 100);
    m_manual[gpuIndex] = true;
    m_target[gpuIndex] = percent;
    QStringList argv = active().commandAndArgs(
        QStringLiteral("set-fan"), {QString::number(gpuIndex), QString::number(percent)});
    const QString program = argv.takeFirst();
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p, gpuIndex, percent](int code, QProcess::ExitStatus st) {
        if (st != QProcess::NormalExit || code != 0)
            setStatus(tr("set-fan gpu %1 %2%% failed: %3")
                          .arg(gpuIndex)
                          .arg(percent)
                          .arg(QString::fromUtf8(p->readAllStandardError()).trimmed()));
        else
            setStatus(tr("gpu %1: fan at %2%%").arg(gpuIndex).arg(percent));
        p->deleteLater();
    });
    p->start(program, argv);
    for (int i = 0; i < m_gpus.size(); ++i) {
        QVariantMap row = m_gpus[i].toMap();
        if (row.value("index").toInt() == gpuIndex) {
            row["manual"] = true;
            row["target"] = percent;
            m_gpus[i] = row;
        }
    }
    emit gpusChanged();
}

void Backend::setAuto(int gpuIndex) {
    m_manual[gpuIndex] = false;
    QStringList argv = active().commandAndArgs(
        QStringLiteral("set-fan"), {QString::number(gpuIndex), QStringLiteral("auto")});
    const QString program = argv.takeFirst();
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p, gpuIndex](int code, QProcess::ExitStatus st) {
        if (st != QProcess::NormalExit || code != 0)
            setStatus(tr("set-fan gpu %1 auto failed: %2")
                          .arg(gpuIndex)
                          .arg(QString::fromUtf8(p->readAllStandardError()).trimmed()));
        else
            setStatus(tr("gpu %1: firmware auto").arg(gpuIndex));
        p->deleteLater();
    });
    p->start(program, argv);
    for (int i = 0; i < m_gpus.size(); ++i) {
        QVariantMap row = m_gpus[i].toMap();
        if (row.value("index").toInt() == gpuIndex) {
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
