pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// An AI app asks to be let in (AI control): Allow at a level, or Deny.
// Opens by itself while one is asking; nothing is let in without a click.
StageDialog {
    id: ask
    objectName: "aiAskDialog"

    required property AiControl aiControl
    property int level: 0 // 0 watch, 1 suggest, 2 change

    title: qsTr("An AI app wants to connect")
    width: 520
    closePolicy: Popup.NoAutoClose

    onAboutToShow: level = 0 // (the least, every time)

    // The name is the AI app's own say: shown as text, never as markup.
    function plain(text) {
        return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    }

    ColumnLayout {
        width: ask.width
        spacing: Theme.spacing

        Label {
            Layout.fillWidth: true
            Layout.margins: Theme.spacingLarge
            Layout.bottomMargin: 0
            wrapMode: Text.Wrap
            color: Theme.text
            textFormat: Text.StyledText
            text: qsTr("<b>%1</b>, an AI app on this computer, asks to connect to %2. If you didn't just ask your AI to "
                       + "connect, press Deny.").arg(ask.plain(ask.aiControl.askingName)).arg(ask.plain(Branding.name))
        }
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spacingLarge
            Layout.rightMargin: Theme.spacingLarge
            text: qsTr("What may it do?")
            color: Theme.textDim
        }
        ColumnLayout {
            Layout.leftMargin: Theme.spacingLarge
            Layout.rightMargin: Theme.spacingLarge
            spacing: 2
            Repeater {
                model: [
                    qsTr("Watch: see the setlist, the sounds and the meters"),
                    qsTr("Suggest: watch, and suggest changes you apply with a click"),
                    qsTr("Change: watch, and make changes (while a song plays, only small level and knob moves)")
                ]
                delegate: RadioButton {
                    required property int index
                    required property string modelData
                    objectName: "aiLevel" + index
                    text: modelData
                    checked: ask.level === index
                    onClicked: ask.level = index
                    focusPolicy: Qt.NoFocus
                }
            }
        }
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spacingLarge
            Layout.rightMargin: Theme.spacingLarge
            wrapMode: Text.Wrap
            color: Theme.textDim
            font.pixelSize: Theme.smallFontSize
            text: qsTr("You can change this, or remove it, any time in AI control. Every change it makes can be undone.")
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.spacingLarge
            spacing: Theme.spacing
            Item { Layout.fillWidth: true }
            StageButton {
                objectName: "aiDeny"
                text: qsTr("Deny")
                onClicked: { ask.aiControl.deny(); ask.close() }
            }
            StageButton {
                objectName: "aiAllow"
                text: qsTr("Allow")
                tone: "accent"
                onClicked: { ask.aiControl.allow(ask.level); ask.close() }
            }
        }
    }
}
