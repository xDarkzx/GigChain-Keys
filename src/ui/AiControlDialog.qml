pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// AI control: the AI apps let in (each one's level, or remove it), what they
// suggest (Apply / Dismiss), what they did, the setup to copy into an AI app,
// and Stop all AI, which cuts every AI off and switches the MCP server off.
StageDialog {
    id: window
    objectName: "aiControlDialog"

    required property AiControl aiControl
    signal settingsRequested()
    signal helpRequested()

    title: qsTr("AI control")
    width: Math.min(720, (parent ? parent.width : 720) - 32)

    ColumnLayout {
        width: window.width
        height: Math.min(implicitHeight, (window.parent ? window.parent.height : 720) - 44 - 32)
        spacing: 0

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.preferredHeight: page.implicitHeight
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                id: page
                width: parent.width
                spacing: Theme.spacing

                // ---- on or off
                RowLayout {
                    Layout.fillWidth: true
                    Layout.margins: Theme.spacingLarge
                    Layout.bottomMargin: 0
                    spacing: Theme.spacing
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: window.aiControl.problem !== "" ? Theme.danger : Theme.text
                        text: window.aiControl.problem !== ""
                              ? window.aiControl.problem
                              : window.aiControl.enabled
                                ? qsTr("The MCP server is on: AI apps on this computer can ask to connect. Nothing reaches the "
                                       + "internet, and nothing gets in without your Allow.")
                                : qsTr("The MCP server is off. Tick Enable MCP server in Settings > General to let AI apps ask to connect.")
                    }
                    StageButton {
                        objectName: "aiStopAll"
                        visible: window.aiControl.enabled
                        text: qsTr("Stop all AI")
                        tone: "danger"
                        tip: qsTr("Cuts every AI app off at once and switches the MCP server off")
                        onClicked: window.aiControl.stopAll()
                    }
                    StageButton {
                        visible: !window.aiControl.enabled
                        text: qsTr("Settings…")
                        onClicked: { window.close(); window.settingsRequested() }
                    }
                }

                // ---- the AI apps let in
                SettingsSection { title: qsTr("AI apps let in") }
                Label {
                    visible: window.aiControl.clients.length === 0
                    Layout.leftMargin: 20
                    color: Theme.textDim
                    text: qsTr("None yet.")
                }
                Repeater {
                    model: window.aiControl.clients
                    delegate: RowLayout {
                        id: client
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.leftMargin: 20
                        Layout.rightMargin: 20
                        spacing: Theme.spacing
                        Rectangle {
                            implicitWidth: 8; implicitHeight: 8; radius: 4
                            color: client.modelData.connected ? Theme.ledGreen : Theme.ledOff
                        }
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            color: Theme.text
                            text: client.modelData.connected ? qsTr("%1 (connected)").arg(client.modelData.name)
                                  : client.modelData.lastSeen !== "" ? qsTr("%1 (last seen %2)").arg(client.modelData.name).arg(client.modelData.lastSeen)
                                  : client.modelData.name
                        }
                        StageComboBox {
                            implicitWidth: 150
                            model: [qsTr("Watch"), qsTr("Suggest"), qsTr("Change")]
                            currentIndex: client.modelData.level
                            onActivated: (i) => window.aiControl.setClientLevel(client.modelData.key, i)
                        }
                        StageButton {
                            text: qsTr("Remove")
                            tip: qsTr("Its key stops working: to come back, it has to ask again")
                            onClicked: window.aiControl.removeClient(client.modelData.key)
                        }
                    }
                }

                // ---- suggestions
                SettingsSection {
                    visible: window.aiControl.suggestions.length > 0
                    title: qsTr("Suggestions")
                }
                Repeater {
                    model: window.aiControl.suggestions
                    delegate: ColumnLayout {
                        id: suggestion
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.leftMargin: 20
                        Layout.rightMargin: 20
                        spacing: 2
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: Theme.text
                            text: qsTr("%1: %2").arg(suggestion.modelData.client).arg(suggestion.modelData.reason)
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: Theme.textDim
                            font.pixelSize: Theme.smallFontSize
                            text: suggestion.modelData.changes.join("\n")
                        }
                        RowLayout {
                            spacing: Theme.spacing
                            StageButton {
                                text: qsTr("Apply")
                                tone: "accent"
                                onClicked: window.aiControl.applySuggestion(suggestion.modelData.id)
                            }
                            StageButton {
                                text: qsTr("Dismiss")
                                onClicked: window.aiControl.dismissSuggestion(suggestion.modelData.id)
                            }
                        }
                    }
                }

                // ---- what they did
                SettingsSection { title: qsTr("Activity") }
                Label {
                    visible: window.aiControl.activity.length === 0
                    Layout.leftMargin: 20
                    color: Theme.textDim
                    text: qsTr("Nothing yet. Every change an AI makes shows here, and can be undone like your own (%1).").arg(Theme.keys("Ctrl+Z"))
                }
                Repeater {
                    model: window.aiControl.activity.slice(0, 50)
                    delegate: RowLayout {
                        id: entry
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.leftMargin: 20
                        Layout.rightMargin: 20
                        spacing: Theme.spacing
                        Label { text: entry.modelData.time; color: Theme.textDim; font.pixelSize: Theme.smallFontSize }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: Theme.smallFontSize
                            color: entry.modelData.ok ? Theme.text : Theme.danger
                            text: qsTr("%1: %2").arg(entry.modelData.client).arg(entry.modelData.text)
                        }
                    }
                }

                // ---- connecting an AI app
                SettingsSection { title: qsTr("Connecting an AI app") }
                Label {
                    Layout.fillWidth: true
                    Layout.leftMargin: 20
                    Layout.rightMargin: 20
                    wrapMode: Text.Wrap
                    color: Theme.textDim
                    text: qsTr("Add this to your AI app's MCP settings (Claude Desktop: Settings > Developer > Edit Config). "
                               + "The AI app starts %1's bridge itself; when the AI first uses it, you are asked to allow it here.").arg(Branding.name)
                }
                TextArea {
                    objectName: "aiSetup"
                    Layout.fillWidth: true
                    Layout.leftMargin: 20
                    Layout.rightMargin: 20
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.WrapAnywhere
                    font.family: "monospace"
                    font.pixelSize: Theme.smallFontSize
                    color: Theme.text
                    text: window.aiControl.setupJson
                    background: Rectangle { color: Theme.wellTop; border.color: Theme.outline; radius: Theme.radiusSmall }
                }
                RowLayout {
                    Layout.leftMargin: 20
                    Layout.rightMargin: 20
                    Layout.bottomMargin: Theme.spacing
                    spacing: Theme.spacing
                    StageButton {
                        objectName: "aiCopySetup"
                        text: qsTr("Copy")
                        onClicked: window.aiControl.copySetup()
                    }
                    StageButton {
                        text: qsTr("How it works")
                        onClicked: window.helpRequested()
                    }
                }
            }
        }

        StageDivider { Layout.fillWidth: true }
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.spacing
            Item { Layout.fillWidth: true }
            StageButton { text: qsTr("Close"); onClicked: window.close() }
        }
    }
}
