import QtQuick
import QtQuick.Controls

// Makes its parent draggable. While dragging, a label follows the pointer on
// the window overlay; on release the PayloadDropArea underneath (if any)
// gets the payload. Plain clicks pass through as the
// chosen / doubleClicked / rightClicked signals.
MouseArea {
    id: source

    required property var payload
    required property string label
    required property string dragKey
    property bool dragEnabled: true
    // A finger held on it does what a right-click does (#120). Off where a
    // right-click does nothing (a song in the setlist on stage): the finger's
    // press then stays a click.
    property bool holdIsRightClick: true

    // `at`: where a finger held it (in this item), for its menu to open
    // there; undefined for a right-click (its menu opens at the mouse).
    signal rightClicked(var at)
    // A left click or a finger's tap; not a finger held for the menu.
    signal chosen()

    anchors.fill: parent
    acceptedButtons: Qt.LeftButton | Qt.RightButton
    // A mouse drags; a finger scrolls the list it is in. A mouse is over the
    // row before it presses (a finger never is), so the drag is kept from the
    // list only then: decided before the press, as it must be.
    HoverHandler {
        id: mouseOver
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
    }
    preventStealing: mouseOver.hovered
    drag.target: dragEnabled && mouseOver.hovered ? ghost : null
    drag.threshold: 8

    onPressed: (mouse) => {
        // A real mouse's press is its own: a finger's hold before it (whose
        // release this is not) no longer stops its click.
        if (mouse.source === Qt.MouseEventNotSynthesized) finger.fired = false
        if (mouse.button === Qt.RightButton) return
        const p = source.mapToItem(ghost.parent, mouse.x, mouse.y)
        ghost.x = p.x - 10
        ghost.y = p.y - 10
    }
    onReleased: (mouse) => {
        if (mouse.button === Qt.RightButton) {
            source.rightClicked(undefined)
            return
        }
        const target = ghost.Drag.target as PayloadDropArea
        if (target !== null)
            target.acceptDrop(source.payload)
    }
    // A finger held: a right-click, and its release is then not also chosen.
    // (Not the MouseArea's pressAndHold: the HoverHandler above makes it take
    // hover, and with the mouse elsewhere a finger's press is never "over" it,
    // so pressAndHold never comes.)
    LongPress {
        id: finger
        onHeld: (at) => { if (source.holdIsRightClick) source.rightClicked(at) }
    }
    onClicked: (mouse) => {
        if (mouse.button !== Qt.LeftButton) return
        if (finger.fired && source.holdIsRightClick) return // (the menu was its answer)
        source.chosen()
    }

    Rectangle {
        id: ghost
        parent: Overlay.overlay
        visible: source.drag.active
        width: ghostLabel.implicitWidth + 20
        height: 28
        radius: Theme.radius
        color: Theme.accent
        opacity: 0.9
        Drag.active: source.drag.active
        Drag.keys: [source.dragKey]
        Drag.hotSpot.x: 10
        Drag.hotSpot.y: 10
        Label {
            id: ghostLabel
            anchors.centerIn: parent
            text: source.label
            color: Theme.accentText
        }
    }
}
