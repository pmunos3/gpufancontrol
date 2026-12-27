import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 720
    height: 520
    minimumWidth: 560
    minimumHeight: 360
    visible: true
    title: qsTr("GPU Fan Control")
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft

    Shortcut { sequence: "?"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; onActivated: Qt.quit() }
    Shortcut { sequence: "Space"; onActivated: backend.refresh() }
    Shortcut { sequence: "H"; onActivated: hostsDialog.opened ? hostsDialog.close() : hostsDialog.open() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Label {
                    text: qsTr("GPU Fan Control")
                    font.pixelSize: 22
                    color: theme.foreground
                    Layout.fillWidth: true
                }
                ComboBox {
                    id: hostPicker
                    objectName: "hostPicker"
                    model: backend.hosts
                    currentIndex: backend.activeHost
                    visible: backend.hosts.length > 1
                    Material.accent: theme.accent
                    Material.roundedScale: Math.min(4, theme.radius)
                    onActivated: backend.setActiveHost(index)
                }
                Button {
                    objectName: "openHosts"
                    text: qsTr("Hosts…")
                    flat: true
                    Material.accent: theme.accent
                    onClicked: hostsDialog.open()
                }
            }

            Label {
                objectName: "empty"
                visible: backend.gpus.length === 0
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignHCenter
                text: qsTr("No NVIDIA GPUs detected.")
                color: theme.foreground
                opacity: 0.6
                horizontalAlignment: Text.AlignHCenter
            }

            ListView {
                id: list
                objectName: "gpuList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                model: backend.gpus
                clip: true
                spacing: 8
                interactive: true
                boundsBehavior: Flickable.StopAtBounds

                delegate: Rectangle {
                    required property var modelData
                    width: list.width
                    implicitHeight: row.implicitHeight + 24
                    color: Qt.darker(theme.background, theme.light ? 1.05 : 0.85)
                    border.color: theme.colors.selection
                    radius: theme.radius

                    ColumnLayout {
                        id: row
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 6

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            Label {
                                // v0.3.0 — show the vendor alongside the
                                // index since a mixed host has an AMD 0 and
                                // an NVIDIA 0 that share nothing but a UI.
                                text: {
                                    var v = (modelData.vendor || "nvidia").toUpperCase();
                                    return qsTr("%1 %2").arg(v).arg(modelData.index);
                                }
                                color: theme.accent
                                font.bold: true
                                Layout.preferredWidth: 100
                            }
                            Label {
                                text: modelData.name
                                color: theme.foreground
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Label {
                                text: modelData.tempC < 0
                                      ? qsTr("— °C")
                                      : qsTr("%1 °C").arg(modelData.tempC)
                                color: theme.foreground
                            }
                            Label {
                                text: modelData.fanPct < 0
                                      ? qsTr("fan —")
                                      : qsTr("fan %1%").arg(modelData.fanPct)
                                color: theme.foreground
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            Slider {
                                id: slider
                                Layout.fillWidth: true
                                from: 0
                                to: 100
                                stepSize: 1
                                // v0.3.0 — passive AMD cards (no fan
                                // header, no writable PWM node) must
                                // not expose a slider that silently
                                // fails. Treat `hasPwm === undefined`
                                // as true so pre-v0.3 NVIDIA bindings
                                // still work.
                                enabled: modelData.manual
                                         && (modelData.hasPwm === undefined
                                             ? true : modelData.hasPwm)
                                // Follow the live fan% when on auto, and the
                                // target we last set when on manual, so the
                                // slider reflects the current state without
                                // fighting the user's drag.
                                value: pressed || moved
                                       ? value
                                       : (modelData.manual
                                          ? modelData.target
                                          : Math.max(0, modelData.fanPct))
                                property bool moved: false
                                onPressedChanged: if (!pressed && moved) {
                                    backend.setFan(modelData.index, Math.round(value));
                                    moved = false;
                                }
                                onMoved: moved = true
                                Material.accent: theme.accent
                            }

                            Label {
                                text: modelData.manual
                                      ? qsTr("%1%").arg(Math.round(slider.value))
                                      : qsTr("auto")
                                color: theme.foreground
                                Layout.preferredWidth: 56
                                horizontalAlignment: Text.AlignRight
                            }

                            Switch {
                                objectName: "autoSwitch_" + modelData.index
                                text: qsTr("Auto")
                                checked: !modelData.manual
                                // Same gate as the slider — passive
                                // cards have no writable node, so the
                                // toggle just lies.
                                enabled: (modelData.hasPwm === undefined
                                          ? true : modelData.hasPwm)
                                         || (modelData.hasFan === undefined
                                             ? false : modelData.hasFan)
                                Material.accent: theme.accent
                                onToggled: {
                                    if (checked)
                                        backend.setAuto(modelData.index);
                                    else
                                        backend.setFan(modelData.index, Math.round(slider.value));
                                }
                            }
                        }
                    }
                }
            }

            Label {
                objectName: "status"
                Layout.fillWidth: true
                text: backend.status
                color: theme.foreground
                opacity: 0.7
                elide: Text.ElideRight
            }
        }
    }

    HostsDialog {
        id: hostsDialog
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Space", action: qsTr("Refresh readings") },
                    { keys: "H", action: qsTr("Hosts: add, edit, test") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24
                    Label {
                        Layout.preferredWidth: 96
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action; color: theme.foreground }
                }
            }
        }
    }
}
