pragma ComponentBehavior: Bound
import QtQuick

// A small keyboard with the keys `notes` (MIDI notes) lit: what was played,
// at a glance. It spans whole octaves round the notes (two when there are none).
Item {
    id: picture

    property var notes: []
    property real keyWidth: 14

    function isBlack(note) { return [1, 3, 6, 8, 10].indexOf(((note % 12) + 12) % 12) >= 0 }
    readonly property int lowest: {
        const low = picture.notes.length > 0 ? Math.min(...picture.notes) : 48
        return low - (low % 12)
    }
    readonly property int highest: {
        const high = picture.notes.length > 0 ? Math.max(...picture.notes) : 71
        return Math.max(high + (11 - high % 12), picture.lowest + 23)
    }
    readonly property var whites: {
        const list = []
        for (let n = picture.lowest; n <= picture.highest; ++n) if (!picture.isBlack(n)) list.push(n)
        return list
    }
    readonly property var blacks: {
        const list = []
        for (let n = picture.lowest; n <= picture.highest; ++n) if (picture.isBlack(n)) list.push(n)
        return list
    }
    readonly property real keyHeight: picture.keyWidth * 4.2
    function keyX(note) {
        if (!picture.isBlack(note)) return picture.whites.indexOf(note) * picture.keyWidth
        return (picture.whites.indexOf(note - 1) + 1) * picture.keyWidth - picture.keyWidth * 0.31
    }
    function lit(note) { return picture.notes.indexOf(note) >= 0 }

    implicitWidth: picture.whites.length * picture.keyWidth
    implicitHeight: picture.keyHeight

    Repeater {
        model: picture.whites
        delegate: Rectangle {
            id: white
            required property int modelData
            objectName: picture.lit(white.modelData) ? "keysPictureLit" : ""
            x: picture.keyX(white.modelData)
            width: picture.keyWidth - 1
            height: picture.keyHeight
            radius: 2
            color: picture.lit(white.modelData) ? Theme.accent : "#f4f4f4"
            border.color: "#555"
            Text {
                visible: white.modelData % 12 === 0
                anchors.bottom: parent.bottom
                anchors.horizontalCenter: parent.horizontalCenter
                bottomPadding: 2
                text: "C" + Theme.octaveOf(white.modelData) // (middle C as the player numbers it, as the keyboard does)
                color: picture.lit(white.modelData) ? "white" : "#888"
                font.pixelSize: 8
            }
        }
    }
    Repeater {
        model: picture.blacks
        delegate: Rectangle {
            id: black
            required property int modelData
            objectName: picture.lit(black.modelData) ? "keysPictureLit" : ""
            x: picture.keyX(black.modelData)
            z: 1
            width: picture.keyWidth * 0.62
            height: picture.keyHeight * 0.62
            radius: 2
            color: picture.lit(black.modelData) ? Qt.lighter(Theme.accent, 1.15) : "#15171b"
            border.color: "#000"
        }
    }
}
