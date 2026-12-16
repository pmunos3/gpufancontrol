import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Add / Edit / Remove / Test for the host list. Loaded on demand from
// Main.qml; its "Save" writes hosts.json through backend.saveHosts.
Dialog {
    id: root
    objectName: "hostsDialog"
    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(parent ? parent.width - 48 : 640, 720)
    padding: 20
    title: qsTr("Hosts")

    // Local working copy; backend.hostRecords is the source of truth until Save.
    property var workingHosts: []
    property int workingActive: 0
    property int selectedRow: -1
    property var testResults: ({})

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection
        radius: theme.radius
    }

    function reload() {
        workingHosts = backend.hostRecords();
        workingActive = backend.activeHost;
        selectedRow = workingHosts.length > 0 ? 0 : -1;
        testResults = ({});
    }
    onOpened: reload()

    Connections {
        target: backend
        function onTestResult(index, ok, message) {
            var r = Object.assign({}, root.testResults);
            r[index] = { ok: ok, message: message };
            root.testResults = r;
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 12
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ListView {
            id: list
            Layout.fillWidth: true
            Layout.preferredHeight: 240
            model: root.workingHosts
            clip: true
            spacing: 4
            boundsBehavior: Flickable.StopAtBounds

            delegate: Rectangle {
                required property var modelData
                required property int index
                width: list.width
                height: 44
                color: index === root.selectedRow
                       ? Qt.alpha(theme.accent, 0.25)
                       : (index % 2 ? Qt.darker(theme.background, 1.1) : "transparent")
                border.color: index === root.workingActive ? theme.accent : "transparent"
                border.width: 2
                radius: Math.min(4, theme.radius)

                MouseArea {
                    anchors.fill: parent
                    onClicked: root.selectedRow = index
                    onDoubleClicked: { root.workingActive = index; root.selectedRow = index; }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 10

                    Label {
                        text: modelData.name
                        color: theme.foreground
                        font.bold: index === root.workingActive
                        Layout.preferredWidth: 140
                        elide: Text.ElideRight
                    }
                    Label {
                        text: modelData.kind === "ssh"
                              ? qsTr("ssh → %1").arg(modelData.target)
                              : qsTr("local")
                        color: theme.foreground
                        opacity: 0.8
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                    }
                    Label {
                        property var r: root.testResults[index]
                        visible: r !== undefined
                        text: r ? (r.ok ? qsTr("✓ %1").arg(r.message)
                                        : qsTr("✗ %1").arg(r.message))
                                : ""
                        color: r && r.ok ? theme.accent : theme.colors.red
                        opacity: 0.9
                        Layout.preferredWidth: 180
                        elide: Text.ElideRight
                    }
                }
            }
        }

        // Edit fields for the selected row.
        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 10
            rowSpacing: 6
            enabled: root.selectedRow >= 0
            opacity: enabled ? 1 : 0.4

            Label { text: qsTr("Name"); color: theme.foreground }
            TextField {
                objectName: "hostName"
                Layout.fillWidth: true
                text: root.selectedRow >= 0 ? root.workingHosts[root.selectedRow].name : ""
                onTextEdited: root.updateField("name", text)
                Material.accent: theme.accent
            }

            Label { text: qsTr("Kind"); color: theme.foreground }
            ComboBox {
                id: kindBox
                Layout.preferredWidth: 160
                model: ["local", "ssh"]
                currentIndex: root.selectedRow >= 0
                              ? (root.workingHosts[root.selectedRow].kind === "ssh" ? 1 : 0)
                              : 0
                onActivated: root.updateField("kind", model[index])
                Material.accent: theme.accent
            }

            Label { text: qsTr("SSH target"); color: theme.foreground }
            TextField {
                Layout.fillWidth: true
                placeholderText: "user@host"
                text: root.selectedRow >= 0 ? (root.workingHosts[root.selectedRow].target || "") : ""
                enabled: root.selectedRow >= 0 && root.workingHosts[root.selectedRow].kind === "ssh"
                onTextEdited: root.updateField("target", text)
                Material.accent: theme.accent
            }

            Label { text: qsTr("set-fan path"); color: theme.foreground }
            TextField {
                Layout.fillWidth: true
                placeholderText: "/usr/local/bin/set-fan"
                text: root.selectedRow >= 0 ? (root.workingHosts[root.selectedRow].setFan || "") : ""
                onTextEdited: root.updateField("setFan", text)
                Material.accent: theme.accent
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Button {
                objectName: "addHost"
                text: qsTr("Add")
                Material.accent: theme.accent
                onClicked: {
                    var h = [].concat(root.workingHosts);
                    h.push({ name: "new host", kind: "local", target: "", setFan: "" });
                    root.workingHosts = h;
                    root.selectedRow = h.length - 1;
                }
            }
            Button {
                text: qsTr("Remove")
                enabled: root.selectedRow >= 0 && root.workingHosts.length > 1
                onClicked: {
                    var h = [].concat(root.workingHosts);
                    h.splice(root.selectedRow, 1);
                    root.workingHosts = h;
                    if (root.workingActive >= h.length) root.workingActive = h.length - 1;
                    root.selectedRow = Math.min(root.selectedRow, h.length - 1);
                }
            }
            Button {
                text: qsTr("Set active")
                enabled: root.selectedRow >= 0 && root.selectedRow !== root.workingActive
                onClicked: root.workingActive = root.selectedRow
            }
            Button {
                text: qsTr("Test")
                enabled: root.selectedRow >= 0
                onClicked: {
                    // Save first so backend uses the latest edits for the probe.
                    backend.saveHosts(root.workingHosts, root.workingActive);
                    backend.testHost(root.selectedRow);
                }
            }
            Item { Layout.fillWidth: true }
            Button {
                text: qsTr("Close")
                onClicked: root.close()
            }
            Button {
                id: saveButton
                text: qsTr("Save")
                highlighted: true
                Material.accent: theme.accent
                Material.roundedScale: Math.min(4, theme.radius)
                onClicked: {
                    backend.saveHosts(root.workingHosts, root.workingActive);
                    root.close();
                }
                contentItem: Label {
                    text: saveButton.text
                    font: saveButton.font
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }

    // Immutable-update helper: QML's array/object properties don't repaint on
    // in-place mutation, so build a replacement and reassign.
    function updateField(key, value) {
        if (selectedRow < 0) return;
        var h = [].concat(workingHosts);
        var row = Object.assign({}, h[selectedRow]);
        row[key] = value;
        h[selectedRow] = row;
        workingHosts = h;
    }
}
