#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// The full contents of a file, or empty if it isn't there yet.
QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class GpuFanControlTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        // No sudo wrap during tests — fakes run as the user.
        qputenv("GPUFANCONTROL_SUDO", "");
    }

    // Re-assert the env before every test. One of the earlier tests
    // (hostCommandForLocalWrapsWithSudoByDefault) `qunsetenv`s the
    // GPUFANCONTROL_SUDO override to exercise the sudo path and never
    // restores it. On a dev box with passwordless sudo the leaked
    // state is invisible; in CI as a non-root user, the fake
    // set-fan silently refuses to run and the backend*SetFan*
    // tests time out waiting for `setfan-calls` to appear.
    void init() {
        qputenv("GPUFANCONTROL_SUDO", "");
    }

    // A shell script at `path` that writes its own arguments to `log` and
    // (for stdout) prints `stdout`. `exitCode` is what it exits with.
    static QString fakeScript(const QString &path, const QString &log, const QString &stdout_, int exitCode = 0) {
        write(path, QByteArray("#!/bin/bash\necho \"$@\" >> '" + log.toUtf8() + "'\n")
                        + "printf '%s' " + QByteArray("'") + stdout_.toUtf8() + "'\n"
                        + "exit " + QByteArray::number(exitCode) + "\n");
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        return path;
    }

    // Writes a one-host hosts.json pointing set-fan at `setFanPath`. moc can't
    // parse raw string literals containing a bare quote, so use escaped ones.
    static QString oneLocalHost(const QString &dir, const QString &setFanPath) {
        const QString path = dir + "/hosts.json";
        const QByteArray json = "{\"hosts\":[{\"name\":\"local\",\"kind\":\"local\",\"setFan\":\""
                                + setFanPath.toUtf8() + "\"}],\"activeIndex\":0}";
        write(path, json);
        return path;
    }

    void parsesAmdListAgainstB550Rx550LpFixture() {
        // v0.3.0 — fixture mirrors `set-fan list-amd` output captured on
        // omarchy-b550 (RX 550 LP, Polaris 12). This card is passive
        // (no fan header), fan1_input returns EINVAL, so hasFan /
        // hasPwm must come through false and the parser must still
        // emit a row with usable temp + power readings.
        const QByteArray json = R"JSON({"cards":[
            {"index": 4, "vendor": "amd",
             "name": "Lexa PRO [Radeon 540/540X/550/550X / RX 540X/550/550X]",
             "pci": "0000:04:00.0", "renderNode": "renderD131",
             "tempC": 56, "powerW": 15.5,
             "fanRpm": null, "pwmPct": 0, "pwmEnable": 2,
             "hasFan": false, "hasPwm": false}
        ]})JSON";
        const QVariantList rows = Backend::parseAmdListJson(json);
        QCOMPARE(rows.size(), 1);
        const QVariantMap r = rows.first().toMap();
        QCOMPARE(r.value("vendor").toString(), QString("amd"));
        QCOMPARE(r.value("index").toInt(), 4);
        QCOMPARE(r.value("tempC").toInt(), 56);
        QCOMPARE(r.value("hasFan").toBool(), false);
        QCOMPARE(r.value("hasPwm").toBool(), false);
        QCOMPARE(r.value("fanRpm").toInt(), -1);  // null → sentinel
        QCOMPARE(r.value("pci").toString(), QString("0000:04:00.0"));
        QCOMPARE(r.value("renderNode").toString(), QString("renderD131"));
    }

    void amdListMalformedYieldsEmpty() {
        QCOMPARE(Backend::parseAmdListJson(QByteArray()).size(), 0);
        QCOMPARE(Backend::parseAmdListJson("not json at all").size(), 0);
        QCOMPARE(Backend::parseAmdListJson("{\"not_cards\":[]}").size(), 0);
    }

    void amdListReflectsManualPwmState() {
        // When the card reports pwm1_enable == 1 (manual), the parser
        // should seed the row's `manual` flag to true. Our in-process
        // override (m_manual key hit) then wins across polls; this
        // test exercises the first-poll-from-cold path.
        const QByteArray json = R"JSON({"cards":[
            {"index": 0, "vendor": "amd", "name": "Vega 64",
             "pci": "0000:08:00.0", "renderNode": "renderD128",
             "tempC": 62, "powerW": 180.0, "fanRpm": 1800,
             "pwmPct": 55, "pwmEnable": 1, "hasFan": true, "hasPwm": true}
        ]})JSON";
        const QVariantList rows = Backend::parseAmdListJson(json);
        QCOMPARE(rows.size(), 1);
        const QVariantMap r = rows.first().toMap();
        QCOMPARE(r.value("manual").toBool(), true);
        QCOMPARE(r.value("fanPct").toInt(), 55);
        QCOMPARE(r.value("fanRpm").toInt(), 1800);
        QCOMPARE(r.value("hasPwm").toBool(), true);
    }

    void hostCommandForLocalIsTheProgramItself() {
        qputenv("GPUFANCONTROL_SUDO", "");  // No sudo wrap for test.
        Host h{"local", Host::Local, QString(), "/usr/local/bin/set-fan"};
        const auto cmd = h.commandAndArgs("set-fan", {"2", "85"});
        QCOMPARE(cmd, QStringList({"/usr/local/bin/set-fan", "2", "85"}));
        qunsetenv("GPUFANCONTROL_SUDO");
    }

    void hostCommandForLocalWrapsWithSudoByDefault() {
        qunsetenv("GPUFANCONTROL_SUDO");
        Host h{"local", Host::Local, QString(), "/usr/local/bin/set-fan"};
        const auto cmd = h.commandAndArgs("set-fan", {"2", "85"});
        QCOMPARE(cmd, QStringList({"sudo", "-n", "/usr/local/bin/set-fan", "2", "85"}));
    }

    void hostCommandForSshWrapsWithBatchModeAndTarget() {
        qputenv("GPUFANCONTROL_SUDO", "");
        Host h{"b550", Host::Ssh, "helix_agent@omarchy-b550", "/usr/local/bin/set-fan"};
        const auto cmd = h.commandAndArgs("set-fan", {"2", "85"});
        QCOMPARE(cmd.first(), QString("ssh"));
        QVERIFY(cmd.contains("BatchMode=yes"));
        QVERIFY(cmd.contains("ConnectTimeout=5"));
        QVERIFY(cmd.contains("helix_agent@omarchy-b550"));
        QCOMPARE(cmd.last(), QString("85"));
        QCOMPARE(cmd.at(cmd.size() - 3), QString("/usr/local/bin/set-fan"));
        qunsetenv("GPUFANCONTROL_SUDO");
    }

    void backendPollsNvidiaSmiAndExposesGpus() {
        QTemporaryDir dir;
        const QString smi = fakeScript(dir.filePath("nvidia-smi"), dir.filePath("smi-calls"),
                                       "0, NVIDIA GeForce RTX 3060, 42, 55\n"
                                       "1, NVIDIA GeForce GTX 1660 SUPER, 30, 48\n");
        const QString hosts = oneLocalHost(dir.path(), fakeScript(dir.filePath("set-fan"),
                                                                   dir.filePath("setfan-calls"), ""));

        Backend backend(nullptr, hosts, smi, /*pollMs=*/10000);
        QTRY_COMPARE(backend.gpus().size(), 2);
        const auto first = backend.gpus().at(0).toMap();
        QCOMPARE(first.value("index").toInt(), 0);
        QCOMPARE(first.value("name").toString(), QString("NVIDIA GeForce RTX 3060"));
        QCOMPARE(first.value("fanPct").toInt(), 42);
        QCOMPARE(first.value("tempC").toInt(), 55);
        QCOMPARE(first.value("manual").toBool(), false);
        QCOMPARE(backend.hosts(), QStringList({"local"}));
        QCOMPARE(backend.activeHost(), 0);
    }

    void backendDrivesSetFanWithTheGivenPercent() {
        QTemporaryDir dir;
        const QString smi = fakeScript(dir.filePath("nvidia-smi"), dir.filePath("smi-calls"),
                                       "2, NVIDIA GeForce RTX 3060, 50, 60\n");
        const QString setFan = fakeScript(dir.filePath("set-fan"), dir.filePath("setfan-calls"), "");
        const QString hosts = oneLocalHost(dir.path(), setFan);
        Backend backend(nullptr, hosts, smi, 10000);
        QTRY_COMPARE(backend.gpus().size(), 1);

        backend.setFan(2, 85);
        QTRY_VERIFY(readAll(dir.filePath("setfan-calls")).contains("2 85"));

        const auto row = backend.gpus().at(0).toMap();
        QCOMPARE(row.value("manual").toBool(), true);
        QCOMPARE(row.value("target").toInt(), 85);
    }

    void backendDrivesSetFanAuto() {
        QTemporaryDir dir;
        const QString smi = fakeScript(dir.filePath("nvidia-smi"), dir.filePath("smi-calls"),
                                       "0, GPU, 0, 40\n");
        const QString setFan = fakeScript(dir.filePath("set-fan"), dir.filePath("setfan-calls"), "");
        const QString hosts = oneLocalHost(dir.path(), setFan);
        Backend backend(nullptr, hosts, smi, 10000);
        QTRY_COMPARE(backend.gpus().size(), 1);

        backend.setFan(0, 70);
        QTRY_VERIFY(backend.gpus().at(0).toMap().value("manual").toBool());
        backend.setAuto(0);
        QTRY_VERIFY(!backend.gpus().at(0).toMap().value("manual").toBool());
        QTRY_VERIFY(readAll(dir.filePath("setfan-calls")).contains("0 auto"));
    }

    void backendReportsNvidiaSmiFailure() {
        QTemporaryDir dir;
        write(dir.filePath("nvidia-smi"),
              "#!/bin/bash\necho 'no NVIDIA devices' >&2\nexit 9\n");
        QFile::setPermissions(dir.filePath("nvidia-smi"),
                              QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString hosts = oneLocalHost(dir.path(), dir.filePath("set-fan"));
        Backend backend(nullptr, hosts, dir.filePath("nvidia-smi"), 10000);
        QTRY_VERIFY(backend.status().contains("nvidia-smi failed"));
    }

    void backendSwitchesBetweenHosts() {
        // Two "hosts", both local, each with its own fake nvidia-smi. The
        // smi-override argument shadows per-host commands, so for the
        // switching test we don't use it and instead pass nvidia-smi paths
        // through the hosts config via PATH tricks: simpler to point setFan
        // to different scripts and test that the in-flight poll flushes the
        // model when active host changes.
        QTemporaryDir dir;
        const QString smiA = fakeScript(dir.filePath("nvidia-smi-a"), dir.filePath("smi-a-calls"),
                                        "0, Host A GPU, 10, 20\n");
        const QString setFanA = fakeScript(dir.filePath("set-fan-a"), dir.filePath("setfan-a"), "");
        const QString setFanB = fakeScript(dir.filePath("set-fan-b"), dir.filePath("setfan-b"), "");
        const QByteArray json = "{\"hosts\":[{\"name\":\"A\",\"kind\":\"local\",\"setFan\":\""
                                + setFanA.toUtf8() + "\"},{\"name\":\"B\",\"kind\":\"local\",\"setFan\":\""
                                + setFanB.toUtf8() + "\"}],\"activeIndex\":0}";
        write(dir.filePath("hosts.json"), json);

        Backend backend(nullptr, dir.filePath("hosts.json"), smiA, 10000);
        QTRY_COMPARE(backend.hosts().size(), 2);
        QTRY_COMPARE(backend.gpus().size(), 1);

        // Switch active and drive set-fan — the B host's script should be invoked.
        backend.setActiveHost(1);
        QCOMPARE(backend.activeHost(), 1);
        QCOMPARE(backend.gpus().size(), 0);  // Flushed on switch.
        backend.setFan(0, 42);
        QTRY_VERIFY(readAll(dir.filePath("setfan-b")).contains("0 42"));
        // v0.3.0 — the periodic AMD poll calls `set-fan list-amd` on
        // whichever host is active, so setfan-a records a "list-amd"
        // from the brief period before we switched. The invariant we
        // actually care about is that setFan(0, 42) doesn't leak to
        // host A — assert on the args, not the file's emptiness.
        QVERIFY(!readAll(dir.filePath("setfan-a")).contains("0 42"));
    }

    void backendCreatesDefaultHostsOnFirstRun() {
        QTemporaryDir dir;
        const QString hostsFile = dir.filePath("hosts.json");
        QVERIFY(!QFile::exists(hostsFile));
        Backend backend(nullptr, hostsFile, dir.filePath("nvidia-smi-missing"), 10000);
        QVERIFY(QFile::exists(hostsFile));
        QCOMPARE(backend.hosts(), QStringList({"this machine"}));
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());

        const QString smi = fakeScript(dir.filePath("nvidia-smi"), dir.filePath("smi-calls"),
                                       "0, NVIDIA GeForce RTX 3060, 40, 50\n"
                                       "1, NVIDIA GeForce RTX 3060, 45, 55\n");
        const QString hosts = oneLocalHost(dir.path(),
                                           fakeScript(dir.filePath("set-fan"), dir.filePath("setfan-calls"), ""));
        Backend backend(nullptr, hosts, smi, 10000);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QTRY_COMPARE(backend.gpus().size(), 2);

        // Space triggers a refresh: nvidia-smi gets called again.
        const int before = lines(dir.filePath("smi-calls"));
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(lines(dir.filePath("smi-calls")) > before);

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(GpuFanControlTests)
#include "gpufancontrol_tests.moc"
