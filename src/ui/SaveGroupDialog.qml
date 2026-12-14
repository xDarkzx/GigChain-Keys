pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Save as group (#127): instruments of this sound kept together in the app's
// library (each with its plugin's settings, effects, zone and levels), to add
// to any sound of any setlist with the mixer's Group slot.
StageDialog {
    id: dialog

    required property DocumentController doc
    required property ChannelModel channelModel
    property var picked: [] // the sound's strips (indexes) to keep
    property var existing: [] // the library's group names

    readonly property string groupName: nameField.text.trim()
    readonly property bool replaces: dialog.existing.some((n) => n.toLowerCase() === dialog.groupName.toLowerCase())

    title: qsTr("Save as group")
    width: 460
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    // Every strip of the sound picked to begin with: untick the ones to leave out.
    function begin() {
        const all = []
        for (let i = 0; i < dialog.channelModel.rowCount(); ++i) all.push(i)
        dialog.picked = all
        dialog.existing = dialog.doc.instrumentGroups()
        nameField.text = ""
        dialog.open()
        nameField.forceActiveFocus()
    }
    // The picked strips are this sound's: another sound chosen while it is
    // open (a pedal's Next sound) closes it, never saving the other's strips.
    Connections {
        target: dialog.doc
        enabled: dialog.visible
        function onCurrentChanged() { dialog.close() }
    }
    function save() {
        if (dialog.groupName === "" || dialog.picked.length === 0) return
        const inOrder = dialog.picked.slice().sort((a, b) => a - b) // as in the mixer
        if (dialog.doc.saveInstrumentGroup(dialog.groupName, inOrder)) dialog.close()
    }

    ColumnLayout {
        width: parent.width
        spacing: 10

        Label {
            Layout.fillWidth: true
            Layout.margins: 20
            Layout.bottomMargin: 0
            text: qsTr("Keeps these instruments together, as they sound now, to add to any song: click Group "
                       + "at the end of the mixer.")
            color: Theme.textDim
            wrapMode: Text.Wrap
        }
        StageTextField {
            id: nameField
            objectName: "groupName"
            Layout.fillWidth: true
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            placeholderText: qsTr("Name (Strings, say)")
            maximumLength: 200
            onAccepted: dialog.save()
        }
        Label {
            Layout.leftMargin: 20
            visible: dialog.replaces
            text: qsTr("Replaces the group %1").arg(dialog.groupName)
            color: Theme.warning
        }
        // The strips scroll (a sound can have 32): the name and Save stay in
        // the window, which keeps about 300 pixels for them and the title.
        Flickable {
            id: pickList
            objectName: "groupChannels"
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.preferredHeight: Math.min(picks.implicitHeight, Math.max(120, (dialog.parent ? dialog.parent.height : 600) - 300))
            contentHeight: picks.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            Column {
                id: picks
                width: pickList.width - 14 // (room for the scroll bar)
                Repeater {
                    model: dialog.channelModel
                    // A fingertip high, the whole name shown (a long one wraps).
                    delegate: CheckBox {
                        id: pick
                        required property string name
                        required property int index
                        objectName: "groupChannel"
                        width: picks.width
                        implicitHeight: Math.max(Theme.touchTarget, implicitContentHeight + topPadding + bottomPadding)
                        text: pick.name
                        contentItem: Text {
                            leftPadding: pick.indicator.width + pick.spacing
                            text: pick.text
                            font: pick.font
                            color: Theme.text
                            wrapMode: Text.Wrap
                            verticalAlignment: Text.AlignVCenter
                        }
                        checked: dialog.picked.indexOf(pick.index) >= 0
                        onToggled: dialog.picked = pick.checked ? dialog.picked.concat([pick.index]) : dialog.picked.filter((i) => i !== pick.index)
                        focusPolicy: Qt.NoFocus
                    }
                }
            }
        }

        StageDivider { Layout.fillWidth: true; Layout.topMargin: 4 }
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            Layout.topMargin: 0
            Item { Layout.fillWidth: true }
            StageButton {
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
            StageButton {
                objectName: "saveGroup"
                text: dialog.replaces ? qsTr("Replace") : qsTr("Save")
                tone: "accent"
                enabled: dialog.groupName !== "" && dialog.picked.length > 0
                onClicked: dialog.save()
            }
        }
    }
}
