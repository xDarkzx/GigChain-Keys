import QtQuick
import QtQuick.Controls

// The grip between two resizable areas: a raised bar with three engraved
// dots in the middle, lit blue while dragged. It answers a finger beside it
// too (#130): 8 px into each area, where every area beside one leaves its
// edge empty (the mixer's margin, the side panel's, the chart's), so it takes
// nothing from them; drawn and laid out as thin as ever.
Rectangle {
    id: handle
    objectName: "splitGrip"

    property bool vertical: false // a vertical bar (areas side by side)
    readonly property int reach: 8

    implicitWidth: 9
    implicitHeight: 9
    containmentMask: Item {
        parent: handle
        x: handle.vertical ? -handle.reach : 0
        y: handle.vertical ? 0 : -handle.reach
        width: handle.width + (handle.vertical ? 2 * handle.reach : 0)
        height: handle.height + (handle.vertical ? 0 : 2 * handle.reach)
    }
    border.color: Theme.outline
    gradient: Gradient {
        orientation: handle.vertical ? Gradient.Horizontal : Gradient.Vertical
        GradientStop { position: 0.0; color: handle.SplitHandle.pressed ? Theme.accentTop : (handle.SplitHandle.hovered ? Theme.buttonHoverTop : Theme.barTop) }
        GradientStop { position: 1.0; color: handle.SplitHandle.pressed ? Theme.accentBottom : (handle.SplitHandle.hovered ? Theme.buttonHoverBottom : Theme.barBottom) }
    }

    Row {
        visible: !handle.vertical
        anchors.centerIn: parent
        spacing: 4
        Repeater {
            model: 3
            Rectangle { width: 4; height: 4; radius: 2; color: Theme.dividerDark; border.color: "#30ffffff" }
        }
    }
    Column {
        visible: handle.vertical
        anchors.centerIn: parent
        spacing: 4
        Repeater {
            model: 3
            Rectangle { width: 4; height: 4; radius: 2; color: Theme.dividerDark; border.color: "#30ffffff" }
        }
    }
}
