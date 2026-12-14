import QtQuick

// A finger (or a pen) held still on its item: what a right-click does there,
// as on Windows, Android and iOS touch screens (#120). Touch only: the mouse
// keeps its right button, and a slow click stays a click.
//
// `held(at)`: held long enough, at `at` in its item. A finger that slides
// first (a fader moved, a list scrolled) is no long press.
// `fired`: this press was a long press, so its release is not also a tap or
// a click; a click handler on the same item checks it.
TapHandler {
    id: hold

    signal held(point at)
    property bool fired: false

    acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus
    gesturePolicy: TapHandler.DragThreshold
    onPressedChanged: if (hold.pressed) hold.fired = false
    onLongPressed: {
        hold.fired = true
        hold.held(hold.point.position)
    }
}
