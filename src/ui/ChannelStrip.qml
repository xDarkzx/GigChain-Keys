pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One MainStage/Logic-style channel strip. Right-click anywhere (or, on a
// touch screen, hold a finger there) for the channel menu; ✕ (on hover, or
// after a finger's tap) removes the channel.
Rectangle {
    id: strip

    required property int index
    required property string name
    required property string instrumentName
    required property var effectNames
    required property var effectBypassed
    required property var midiPluginNames // its MIDI FX (#132), before the instrument
    required property var midiPluginBypassed
    required property double volumeDb
    required property double pan
    required property bool mute
    required property bool solo
    required property real peak
    required property bool selected
    required property string icon
    required property bool officialIcon
    required property string color
    required property int keyLow
    required property int keyHigh
    required property int transpose
    required property int velocityLow
    required property int velocityHigh
    required property int inputLeft
    required property int inputRight
    required property int outputPair // 0 the mix; n the interface's outputs 2n+1-2n+2
    required property double auxSendDb // to the aux effects; -96 = none
    required property string midiOutPort // the hardware synth it plays ("" none)
    required property int midiOutChannel
    required property string keyboard // the keyboard it listens to ("" every keyboard)
    required property int mappingCount
    required property DocumentController doc
    required property PluginListModel pluginModel
    // Clicking an effect opens its own window (floating, as in a DAW).
    property EffectWindows effectWindows: null
    property InstrumentWindows instrumentWindows: null
    // Audio input channels open now (for "Play Audio Input").
    property int inputChannels: 0
    property int outputChannels: 2 // the interface's outputs open
    // Renamed here (not on stage).
    property bool editable: true
    // For learning keyboard knobs (right-click on the fader or the pan).
    property EngineStatus engineStatus: null

    // The channel's name: the sound it plays ("Classic American Piano", "Juno
    // Pad"), where the plugin alone would say "Analog Lab V" twice. Typed
    // into its name plate.
    function startRename() {
        if (!strip.editable) return
        nameField.text = strip.name
        nameField.visible = true
        nameField.forceActiveFocus()
        nameField.selectAll()
    }

    function noteName(n) { return Theme.noteName(n) }
    // What the strip plays when it is not the whole keyboard: "C2–B3 +12 · vel 1–64".
    readonly property string zoneText: {
        const parts = []
        if (keyboard !== "") parts.push(keyboard)
        if (inputLeft > 0) parts.push(inputRight > 0 ? qsTr("In %1+%2").arg(inputLeft).arg(inputRight) : qsTr("In %1").arg(inputLeft))
        if (keyLow > 0 || keyHigh < 127) parts.push(noteName(keyLow) + "–" + noteName(keyHigh))
        if (transpose !== 0) parts.push((transpose > 0 ? "+" : "") + transpose)
        if (velocityLow > 1 || velocityHigh < 127) parts.push(qsTr("vel %1–%2").arg(velocityLow).arg(velocityHigh))
        if (mappingCount > 0) parts.push(mappingCount === 1 ? qsTr("1 knob") : qsTr("%1 knobs").arg(mappingCount))
        if (outputPair > 0) parts.push(qsTr("Out %1-%2").arg(2 * outputPair + 1).arg(2 * outputPair + 2))
        if (midiOutPort !== "") parts.push(qsTr("→ %1 ch %2").arg(midiOutPort).arg(midiOutChannel))
        return parts.join(" · ")
    }

    // The strip clicked: the mixer takes the computer keyboard (Delete removes it).
    signal keysWanted()
    // Save as group… chosen in its menu: the mixer's dialog opens (#127).
    signal saveGroupWanted()
    function takeKeys() { strip.keysWanted() }

    // Dragged by its grip to another place (#94): the mixer follows the
    // pointer (scene x) and moves the channel where it is let go.
    signal gripPressed(real sceneX)
    signal gripMoved(real sceneX)
    signal gripReleased()
    // Lifted while dragged: drawn over the others, `liftOffset` from its place.
    property bool lifted: false
    property real liftOffset: 0
    z: lifted ? 10 : 0
    transform: Translate { x: strip.lifted ? strip.liftOffset : 0 }

    readonly property real peakDb: peak > 0 ? 20 * Math.log10(peak) : -200
    // Shorter than a whole strip (a 1080p screen's mixer under the chart, the
    // loop station over it): the sections' labels and the instrument's icon
    // go, so the fader keeps room to ride a level (it was squeezed to 83 pixels).
    readonly property bool compact: height > 0 && height < Theme.stripHeight - 40
    property int menuEffect: -1 // effect the effect menu acts on
    property int menuMidi: -1   // MIDI FX the MIDI FX menu acts on

    width: Theme.stripWidth
    radius: Theme.radiusCard
    border.color: selected ? Theme.accent : Theme.stripBorder
    border.width: selected ? 2 : 1
    gradient: Gradient {
        GradientStop { position: 0.0; color: strip.selected ? Qt.lighter(Theme.stripSelected, 1.15) : Theme.stripTop }
        GradientStop { position: 1.0; color: strip.selected ? Theme.stripSelected : Theme.stripBottom }
    }

    // The lit top edge of the strip.
    Rectangle { x: 3; y: strip.border.width; width: parent.width - 6; height: 1; color: Theme.bevelLight }

    HoverHandler { id: stripHover }

    // Why it would not sound if played now ("" = it plays): dimmed, the
    // reason on hover (muted, another soloed, not in this section, another
    // selected in a one-at-a-time sound).
    property int songSection: -1 // the section in force (the mixer passes it)
    property string silentReason: ""
    function refreshSilent() { strip.silentReason = strip.doc.silentReason(strip.index) }
    onSongSectionChanged: refreshSilent()
    onIndexChanged: refreshSilent()
    Component.onCompleted: refreshSilent()
    Connections {
        target: strip.doc
        function onChannelUpdated() { strip.refreshSilent() }
        function onChannelsChanged() { strip.refreshSilent() }
        function onSectionsChanged() { strip.refreshSilent() }
        function onSelectedChannelChanged() { strip.refreshSilent() }
        function onPlayModeChanged() { strip.refreshSilent() }
        function onCurrentChanged() { strip.refreshSilent() }
    }
    opacity: lifted ? 0.85 : (silentReason !== "" ? 0.55 : 1)
    ToolTip.visible: stripHover.hovered && silentReason !== ""
    ToolTip.delay: 400
    ToolTip.text: qsTr("Silent now: %1").arg(silentReason)

    // Background: left click selects, right click opens the channel menu.
    MouseArea {
        id: background
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: (mouse) => {
            strip.doc.selectedChannel = strip.index
            strip.takeKeys()
            if (mouse.button === Qt.RightButton) strip.menu(channelMenuComponent).popup(mouse.x, mouse.y)
        }
        // A finger held: the channel menu, as a right-click (#120), and the
        // press is then not also a click. A mouse: the click goes on as ever.
        LongPress {
            id: backgroundFinger
            onTapped: strip.fingerTapped = true // (its ✕ kept: see fingerTapped)
        }
        onPressAndHold: (mouse) => {
            if (!backgroundFinger.pressed) {
                mouse.accepted = false
                return
            }
            // The fader and the pan take no finger press, so it reaches here
            // too: there their own menu answers, alone.
            if (strip.holdsItsOwn(channelFader, mouse) || strip.holdsItsOwn(panKnob, mouse)) return
            strip.doc.selectedChannel = strip.index
            strip.takeKeys()
            strip.menu(channelMenuComponent).popup(mouse.x, mouse.y)
        }
    }

    // A finger cannot hover, so a finger's tap on the strip's background keeps
    // its ✕ shown while the strip stays chosen: a second tap on it removes the
    // channel (#120). Never shown by itself: one brush on stage removes nothing.
    property bool fingerTapped: false
    onSelectedChanged: if (!strip.selected) strip.fingerTapped = false
    // Whether a press on the background at (at.x, at.y) is on this part (shown).
    function holdsItsOwn(part: Item, at): bool {
        if (!part.visible) return false
        const p = background.mapToItem(part, at.x, at.y)
        return part.contains(p)
    }

    PayloadDropArea {
        anchors.fill: parent
        keys: ["effect"]
        onPayloadDropped: (payload) => strip.doc.addEffect(strip.index, payload.pluginId, payload.name)
    }

    // ---------------------------------------------------------------- menus
    // Each menu lists every installed plugin, so it is built the first time
    // it is opened, not when the strip is created: switching songs rebuilds
    // the strips and must stay instant.
    property var builtMenus: ({})
    function menu(component) {
        const key = component.toString()
        if (!builtMenus[key]) builtMenus[key] = component.createObject(strip)
        return builtMenus[key]
    }

    // A strip's knob slots (DocumentController.setMixerKnob): the first 16 strips have them.
    readonly property int volumeKnobSlot: strip.index < 16 ? 1 + strip.index : -1
    readonly property int panKnobSlot: strip.index < 16 ? 17 + strip.index : -1
    Component {
        id: volumeKnobMenuComponent
        KnobLearnMenu {
            objectName: "volumeKnobMenu"
            doc: strip.doc
            engineStatus: strip.engineStatus
            slot: strip.volumeKnobSlot
            what: qsTr("the volume")
        }
    }
    Component {
        id: panKnobMenuComponent
        KnobLearnMenu {
            objectName: "panKnobMenu"
            doc: strip.doc
            engineStatus: strip.engineStatus
            slot: strip.panKnobSlot
            what: qsTr("the pan")
        }
    }

    Component {
        id: channelMenuComponent
        StageMenu {
            objectName: "channelMenu"
            StageMenuItem { text: qsTr("Open %1").arg(strip.instrumentName || qsTr("instrument")); onTriggered: strip.doc.selectedChannel = strip.index }
            // As Gig Performer's plugin windows: this instrument on a screen of its own.
            StageMenuItem {
                objectName: "openInOwnWindow"
                text: qsTr("Open %1 in its own window").arg(strip.instrumentName || qsTr("instrument"))
                enabled: strip.instrumentWindows !== null && strip.instrumentName !== ""
                onTriggered: strip.instrumentWindows.openFor(strip.index)
            }
            StageMenuItem {
                text: qsTr("Rename…")
                enabled: strip.editable
                onTriggered: strip.startRename()
            }
            StageMenuItem {
                objectName: "saveAsGroup"
                text: qsTr("Save as group…")
                enabled: strip.editable
                onTriggered: strip.saveGroupWanted()
            }
            StageMenuItem { text: strip.mute ? qsTr("Unmute") : qsTr("Mute"); onTriggered: strip.doc.setChannelMute(strip.index, !strip.mute) }
            StageMenuItem { text: strip.solo ? qsTr("Unsolo") : qsTr("Solo"); onTriggered: strip.doc.setChannelSolo(strip.index, !strip.solo) }
            StageMenuItem { text: qsTr("Keyboard Zone…"); onTriggered: strip.doc.editChannel(strip.index, "zone") }
            StageMenuItem { text: qsTr("Knobs…"); onTriggered: strip.doc.editChannel(strip.index, "knobs") }
            StageMenuItem {
                objectName: "learnPluginKnob"
                text: qsTr("MIDI Learn a knob of %1…").arg(strip.instrumentName || qsTr("the instrument"))
                enabled: strip.instrumentName !== ""
                onTriggered: strip.doc.editChannel(strip.index, "plugin-learn")
            }
            StageMenuItem {
                text: qsTr("MIDI Learn the volume…")
                enabled: strip.engineStatus !== null && strip.volumeKnobSlot >= 0
                onTriggered: strip.engineStatus.learnMixerKnob(strip.volumeKnobSlot)
            }
            // Where it plays: the mix, or outputs of its own (the desk, the in-ears).
            StageMenu {
                id: outputMenu
                objectName: "outputMenu"
                title: qsTr("Output")
                Instantiator {
                    model: {
                        const list = [{ pair: 0, text: qsTr("Main mix (1-2)") }]
                        for (let p = 1; 2 * p + 2 <= strip.outputChannels && p <= 7; ++p)
                            list.push({ pair: p, text: qsTr("Outputs %1-%2").arg(2 * p + 1).arg(2 * p + 2) })
                        if (strip.outputPair > 0 && 2 * strip.outputPair + 2 > strip.outputChannels)
                            list.push({ pair: strip.outputPair,
                                        text: qsTr("Outputs %1-%2 (not on this interface)").arg(2 * strip.outputPair + 1).arg(2 * strip.outputPair + 2) })
                        return list
                    }
                    delegate: StageMenuItem {
                        id: outputItem
                        required property var modelData
                        objectName: "outputChoice"
                        text: outputItem.modelData.text
                        checkable: true
                        checked: strip.outputPair === outputItem.modelData.pair
                        onTriggered: strip.doc.setChannelOutput(strip.index, outputItem.modelData.pair)
                    }
                    onObjectAdded: (index, object) => outputMenu.insertItem(index, object)
                    onObjectRemoved: (index, object) => outputMenu.removeItem(object)
                }
            }
            StageMenu {
                id: inputMenu
                title: qsTr("Play Audio Input")
                StageMenuItem {
                    text: qsTr("None (the instrument)")
                    enabled: strip.inputLeft > 0
                    onTriggered: strip.doc.setChannelInput(strip.index, 0, 0)
                }
                Instantiator {
                    // Mono inputs, then stereo pairs.
                    model: {
                        const list = []
                        for (let i = 1; i <= strip.inputChannels; ++i) list.push({ l: i, r: 0 })
                        for (let i = 1; i + 1 <= strip.inputChannels; i += 2) list.push({ l: i, r: i + 1 })
                        return list
                    }
                    delegate: StageMenuItem {
                        required property var modelData
                        text: modelData.r > 0 ? qsTr("Input %1+%2 (stereo)").arg(modelData.l).arg(modelData.r) : qsTr("Input %1").arg(modelData.l)
                        onTriggered: strip.doc.setChannelInput(strip.index, modelData.l, modelData.r)
                    }
                    onObjectAdded: (i, object) => inputMenu.insertItem(i + 1, object)
                    onObjectRemoved: (i, object) => inputMenu.removeItem(object)
                }
                StageMenuItem {
                    visible: strip.inputChannels === 0
                    text: qsTr("No inputs open: choose an input device in Settings > Audio")
                    enabled: false
                }
            }
            // A hardware synth it plays: its keys out on a MIDI output (give
            // the channel the synth's audio input above to hear it).
            StageMenu {
                id: midiOutMenu
                objectName: "midiOutMenu"
                title: qsTr("Play Hardware Synth")
                property var ports: []
                onAboutToShow: {
                    const list = strip.doc.midiOutputs()
                    if (strip.midiOutPort !== "" && list.indexOf(strip.midiOutPort) < 0) list.push(strip.midiOutPort)
                    ports = list
                }
                StageMenuItem {
                    text: qsTr("None")
                    checkable: true
                    checked: strip.midiOutPort === ""
                    onTriggered: strip.doc.setChannelMidiOut(strip.index, "", strip.midiOutChannel)
                }
                Instantiator {
                    model: midiOutMenu.ports
                    delegate: StageMenuItem {
                        required property string modelData
                        text: modelData
                        checkable: true
                        checked: strip.midiOutPort === modelData
                        onTriggered: strip.doc.setChannelMidiOut(strip.index, modelData, strip.midiOutChannel)
                    }
                    onObjectAdded: (i, object) => midiOutMenu.insertItem(i + 1, object)
                    onObjectRemoved: (i, object) => midiOutMenu.removeItem(object)
                }
                StageMenuItem {
                    visible: midiOutMenu.ports.length === 0
                    text: qsTr("No MIDI outputs: plug the synth in (USB or a MIDI interface)")
                    enabled: false
                }
                StageMenu {
                    id: midiOutChannelMenu
                    title: qsTr("On MIDI Channel")
                    enabled: strip.midiOutPort !== ""
                    Instantiator {
                        model: 16
                        delegate: StageMenuItem {
                            required property int index
                            text: index + 1
                            checkable: true
                            checked: strip.midiOutChannel === index + 1
                            onTriggered: strip.doc.setChannelMidiOut(strip.index, strip.midiOutPort, index + 1)
                        }
                        onObjectAdded: (i, object) => midiOutChannelMenu.insertItem(i, object)
                        onObjectRemoved: (i, object) => midiOutChannelMenu.removeItem(object)
                    }
                }
            }
            EffectPickerMenu {
                title: qsTr("Add Effect")
                pluginModel: strip.pluginModel
                onPicked: (pluginId, name) => strip.doc.addEffect(strip.index, pluginId, name)
            }
            // (A short strip shows no empty MIDI FX slot: its fader keeps the room.)
            StageMenu {
                title: qsTr("Add MIDI FX")
                enabled: strip.inputLeft <= 0 && strip.midiPluginNames.length < 4
                InstrumentPickerMenu {
                    title: qsTr("Instruments")
                    pluginModel: strip.pluginModel
                    onPicked: (pluginId, name) => strip.doc.addMidiPlugin(strip.index, pluginId, name)
                }
                EffectPickerMenu {
                    title: qsTr("Effects")
                    pluginModel: strip.pluginModel
                    onPicked: (pluginId, name) => strip.doc.addMidiPlugin(strip.index, pluginId, name)
                }
            }
            InstrumentPickerMenu {
                title: qsTr("Replace Instrument")
                pluginModel: strip.pluginModel
                onPicked: (pluginId, name) => strip.doc.setChannelInstrument(strip.index, pluginId, name)
            }
            MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
            StageMenuItem { text: qsTr("Remove Channel"); onTriggered: strip.doc.removeChannel(strip.index) }
        }
    }

    Component {
        id: effectMenuComponent
        StageMenu {
            objectName: "effectMenu"
            StageMenuItem {
                text: strip.menuEffect >= 0 && strip.effectBypassed[strip.menuEffect] ? qsTr("Turn On") : qsTr("Bypass")
                onTriggered: strip.doc.setEffectBypass(strip.index, strip.menuEffect, !strip.effectBypassed[strip.menuEffect])
            }
            EffectPickerMenu {
                title: qsTr("Replace With")
                pluginModel: strip.pluginModel
                onPicked: (pluginId, name) => strip.doc.replaceEffect(strip.index, strip.menuEffect, pluginId, name)
            }
            MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
            StageMenuItem { text: qsTr("Remove Effect"); onTriggered: strip.doc.removeEffect(strip.index, strip.menuEffect) }
        }
    }

    Component {
        id: addEffectMenuComponent
        EffectPickerMenu {
            pluginModel: strip.pluginModel
            onPicked: (pluginId, name) => strip.doc.addEffect(strip.index, pluginId, name)
        }
    }

    // MIDI FX (#132): any plugin that plays MIDI out (an arpeggiator, a
    // strummer, a chord plugin); most list as instruments, some as effects.
    // One that sends no MIDI is said when it loads.
    Component {
        id: midiMenuComponent
        StageMenu {
            StageMenuItem {
                text: strip.menuMidi >= 0 && strip.midiPluginBypassed[strip.menuMidi] ? qsTr("Turn On") : qsTr("Bypass")
                onTriggered: strip.doc.setMidiPluginBypass(strip.index, strip.menuMidi, !strip.midiPluginBypassed[strip.menuMidi])
            }
            StageMenu {
                title: qsTr("Replace With")
                InstrumentPickerMenu {
                    title: qsTr("Instruments")
                    pluginModel: strip.pluginModel
                    onPicked: (pluginId, name) => strip.doc.replaceMidiPlugin(strip.index, strip.menuMidi, pluginId, name)
                }
                EffectPickerMenu {
                    title: qsTr("Effects")
                    pluginModel: strip.pluginModel
                    onPicked: (pluginId, name) => strip.doc.replaceMidiPlugin(strip.index, strip.menuMidi, pluginId, name)
                }
            }
            MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
            StageMenuItem { text: qsTr("Remove MIDI FX"); onTriggered: strip.doc.removeMidiPlugin(strip.index, strip.menuMidi) }
        }
    }

    Component {
        id: addMidiMenuComponent
        StageMenu {
            InstrumentPickerMenu {
                title: qsTr("Instruments")
                pluginModel: strip.pluginModel
                onPicked: (pluginId, name) => strip.doc.addMidiPlugin(strip.index, pluginId, name)
            }
            EffectPickerMenu {
                title: qsTr("Effects")
                pluginModel: strip.pluginModel
                onPicked: (pluginId, name) => strip.doc.addMidiPlugin(strip.index, pluginId, name)
            }
        }
    }

    Component {
        id: instrumentPickerComponent
        InstrumentPickerMenu {
            pluginModel: strip.pluginModel
            onPicked: (pluginId, name) => strip.doc.setChannelInstrument(strip.index, pluginId, name)
        }
    }

    // ---------------------------------------------------------------- layout
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 4
        spacing: 3

        // the grip, the colour tag and the ✕ remove button
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: strip.editable ? 20 : 12 // (room for the grip's finger-sized area)
            // Drag it to put the strip somewhere else (#94): a handle of its
            // own, so a finger sliding over the strips still scrolls them.
            // Not on stage: nothing is moved by accident in a song.
            Item {
                id: grip
                objectName: "stripGrip"
                visible: strip.editable
                anchors.left: parent.left
                anchors.leftMargin: -4
                anchors.verticalCenter: parent.verticalCenter
                width: 40 // (far bigger than its dots: a fingertip finds it; the ✕ stays clear at the right)
                height: 32
                Grid {
                    anchors.centerIn: parent
                    columns: 3
                    spacing: 2
                    Repeater {
                        model: 6
                        Rectangle {
                            width: 2.5
                            height: 2.5
                            radius: 1.25
                            color: gripHover.hovered || gripDrag.active ? Theme.text : Theme.textDim
                        }
                    }
                }
                HoverHandler {
                    id: gripHover
                    cursorShape: gripDrag.active ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                }
                DragHandler {
                    id: gripDrag
                    target: null
                    // The strips' list must not take the drag for a scroll.
                    grabPermissions: PointerHandler.CanTakeOverFromAnything
                    onActiveChanged: {
                        if (active) strip.gripPressed(centroid.scenePosition.x)
                        else strip.gripReleased()
                    }
                    onCentroidChanged: if (active) strip.gripMoved(centroid.scenePosition.x)
                }
                ToolTip.visible: gripHover.hovered && !gripDrag.active
                ToolTip.delay: 600
                ToolTip.text: qsTr("Drag to move this channel")
            }
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                x: grip.visible ? 24 : 0
                width: parent.width - 16 - x
                height: 3
                radius: 1.5
                color: strip.color
            }
            Text {
                objectName: "removeChannelButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                visible: stripHover.hovered || (strip.selected && strip.fingerTapped)
                text: "✕"
                color: closeArea.containsMouse ? Theme.danger : Theme.textDim
                font.pixelSize: 11
                MouseArea {
                    id: closeArea
                    anchors.fill: parent
                    anchors.margins: -8 // (a fingertip's room around a small sign)
                    hoverEnabled: true
                    onClicked: strip.doc.removeChannel(strip.index)
                }
                ToolTip.visible: closeArea.containsMouse
                ToolTip.text: qsTr("Remove this channel")
            }
        }

        // Its MIDI FX (#132), MainStage's place for them: above the
        // instrument, its keys going through them in order to it. Then one
        // empty slot to add another (none for an audio input: no keys). A
        // short strip (a 1080p screen's mixer) shows it only once it has
        // some, so its fader keeps its room; the channel menu adds one there.
        StripSection {
            objectName: "midiFxSection"
            Layout.fillWidth: true
            visible: strip.inputLeft <= 0 && (!strip.compact || strip.midiPluginNames.length > 0)
            label: strip.compact ? "" : qsTr("MIDI FX")
            Repeater {
                model: strip.midiPluginNames
                delegate: EffectSlot {
                    id: midiSlot
                    required property int index
                    required property string modelData
                    objectName: "midiFxSlot"
                    Layout.fillWidth: true
                    implicitHeight: 20
                    text: modelData
                    bypassed: strip.midiPluginBypassed[index] === true
                    onClicked: {
                        strip.doc.selectedChannel = strip.index
                        if (strip.effectWindows) strip.effectWindows.openMidi(strip.index, index, midiSlot.Window.window)
                    }
                    onPowerToggled: strip.doc.setMidiPluginBypass(strip.index, index, !bypassed)
                    onMenuRequested: {
                        strip.menuMidi = index
                        strip.menu(midiMenuComponent).popup(midiSlot, 0, midiSlot.height)
                    }
                }
            }
            EffectSlot {
                id: addMidiSlot
                objectName: "addMidiFxSlot"
                Layout.fillWidth: true
                implicitHeight: 20
                // (Four: a channel's most, core limits. A short strip: the channel menu adds one.)
                visible: !strip.compact && strip.midiPluginNames.length < 4
                text: ""
                onClicked: strip.menu(addMidiMenuComponent).popup(addMidiSlot, 0, addMidiSlot.height)
            }
        }

        // The sound: its icon and the instrument (or audio input) it plays.
        StripSection {
            Layout.fillWidth: true
            // (A short strip keeps INPUT: its slot names no instrument for an audio input.)
            label: strip.inputLeft > 0 ? qsTr("INPUT") : strip.compact ? "" : qsTr("INSTRUMENT")
        // instrument icon
        Rectangle {
            visible: !strip.compact // (the slot below names the instrument)
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 34
            Layout.preferredHeight: 34
            radius: 17
            color: Qt.darker(strip.color, 2.2)
            border.color: strip.color
            clip: true
            Image {
                anchors.centerIn: parent
                source: strip.icon
                width: strip.officialIcon ? 32 : 20
                height: width
                sourceSize: Qt.size(64, 64)
                fillMode: Image.PreserveAspectCrop
                smooth: true
            }
        }

        // instrument slot
        EffectSlot {
            id: instrumentSlot
            objectName: "instrumentSlot"
            Layout.fillWidth: true
            implicitHeight: 22
            text: strip.instrumentName
            showPower: false
            loadedColor: Theme.slotInstrument
            onClicked: {
                strip.doc.selectedChannel = strip.index
                strip.takeKeys()
                if (!loaded) strip.menu(instrumentPickerComponent).popup(instrumentSlot, 0, instrumentSlot.height)
            }
            onMenuRequested: strip.menu(channelMenuComponent).popup(instrumentSlot, 0, instrumentSlot.height)
        }
        }

        StripSection {
            Layout.fillWidth: true
            label: strip.compact ? "" : qsTr("AUDIO FX")
        // effect slots, then one empty slot to add another. The list grows
        // with each effect; past four it scrolls, so the fader keeps its room.
        ListView {
            id: effectList
            objectName: "effectList"
            readonly property int slotHeight: 20
            readonly property int maxVisible: 4
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(count, maxVisible) * (slotHeight + spacing) - (count > 0 ? spacing : 0)
            visible: count > 0
            spacing: 3
            clip: true
            interactive: count > maxVisible
            boundsBehavior: Flickable.StopAtBounds
            model: strip.effectNames
            // A new effect is added at the end: show it.
            onCountChanged: positionViewAtEnd()
            ScrollBar.vertical: ScrollBar {
                policy: effectList.count > effectList.maxVisible ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                width: 3
            }
            delegate: EffectSlot {
                id: fxSlot
                objectName: "effectSlot"
                required property int index
                required property string modelData
                width: ListView.view.width - (effectList.count > effectList.maxVisible ? 4 : 0)
                height: effectList.slotHeight
                text: modelData
                bypassed: strip.effectBypassed[index] === true
                onClicked: {
                    strip.doc.selectedChannel = strip.index
                    if (strip.effectWindows) strip.effectWindows.open(strip.index, index, fxSlot.Window.window)
                }
                onPowerToggled: strip.doc.setEffectBypass(strip.index, index, !bypassed)
                onMenuRequested: {
                    strip.menuEffect = index
                    strip.menu(effectMenuComponent).popup(fxSlot, 0, fxSlot.height)
                }
            }
        }
        EffectSlot {
            id: addSlot
            objectName: "addEffectSlot"
            Layout.fillWidth: true
            text: ""
            onClicked: strip.menu(addEffectMenuComponent).popup(addSlot, 0, addSlot.height)
        }
        }

        // The send to the aux effects (the Aux strip's reverb or delay) and the pan, side by side.
        StripSection {
            Layout.fillWidth: true
            label: strip.compact ? "" : qsTr("SEND · PAN")
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            spacing: 2
        SendKnob {
            objectName: "sendKnob"
            Layout.alignment: Qt.AlignVCenter
            sendDb: strip.auxSendDb
            onSendMoved: (db) => strip.doc.setChannelSend(strip.index, db)
        }

        PanKnob {
            id: panKnob
            objectName: "panKnob"
            Layout.alignment: Qt.AlignVCenter
            pan: strip.pan
            onPanMoved: (v) => strip.doc.setChannelPan(strip.index, v)
            // Right-click: learn the keyboard knob that turns it.
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                enabled: strip.engineStatus !== null
                onClicked: (mouse) => {
                    const at = mapToItem(strip, mouse.x, mouse.y) // (the menu opens where it was clicked)
                    strip.menu(panKnobMenuComponent).popup(at.x, at.y)
                }
            }
            // A finger held still on it: the same (no right button on a touch screen, #120).
            onHeld: (at) => {
                if (strip.engineStatus === null) return
                const where = panKnob.mapToItem(strip, at.x, at.y)
                strip.menu(panKnobMenuComponent).popup(where.x, where.y)
            }
        }
        }
        }

        // The level: its readouts, the fader with its meter, mute and solo.
        StripSection {
            Layout.fillWidth: true
            Layout.fillHeight: true
        RowLayout {
            Layout.fillWidth: true
            spacing: 2
            Readout {
                objectName: "volumeReadout"
                Layout.fillWidth: true
                text: strip.volumeDb.toFixed(1)
                editable: true
                onVolumeTyped: (db) => strip.doc.setChannelVolume(strip.index, db)
            }
            Readout {
                Layout.fillWidth: true
                text: strip.peakDb < -99 ? "-∞" : strip.peakDb.toFixed(1)
                alarm: strip.peakDb > 0
            }
        }

        VolumeFader {
            id: channelFader
            objectName: "channelFader"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 60 // (a short mixer squeezes the fader, never the mute, solo and name below it)
            volumeDb: strip.volumeDb
            level: strip.peak
            // One at a time: a strip not selected is selected first (below), with
            // any finger (#86).
            movable: !(strip.doc.playMode === 1 && !strip.selected)
            onVolumeMoved: (db) => strip.doc.setChannelVolume(strip.index, db)
            // Right-click: learn the keyboard knob or fader that moves it.
            MouseArea {
                objectName: "faderKnobArea"
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                enabled: strip.engineStatus !== null
                onClicked: (mouse) => {
                    const at = mapToItem(strip, mouse.x, mouse.y) // (the menu opens where it was clicked)
                    strip.menu(volumeKnobMenuComponent).popup(at.x, at.y)
                }
            }
            // A finger held still on it (no right button on a touch screen, #120);
            // a finger that slides moves the fader, as ever.
            LongPress {
                enabled: strip.engineStatus !== null
                onHeld: (at) => {
                    const where = channelFader.mapToItem(strip, at.x, at.y)
                    strip.menu(volumeKnobMenuComponent).popup(where.x, where.y)
                }
            }
            // One at a time: touching a strip picks the instrument that plays,
            // so the first touch only selects it; the fader moves once it is
            // selected (#86). (Left button only: right-click still learns a knob.)
            MouseArea {
                objectName: "faderSelectFirst"
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                enabled: strip.doc.playMode === 1 && !strip.selected
                onPressed: {
                    strip.doc.selectedChannel = strip.index
                    strip.takeKeys()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 3
            ToggleChip {
                Layout.fillWidth: true
                text: "M"
                active: strip.mute
                activeColor: Theme.muteColor
                onClicked: strip.doc.setChannelMute(strip.index, !strip.mute)
            }
            ToggleChip {
                Layout.fillWidth: true
                text: "S"
                active: strip.solo
                activeColor: Theme.soloColor
                onClicked: strip.doc.setChannelSolo(strip.index, !strip.solo)
            }
        }
        }

        // where it plays, when not the whole keyboard (click to change)
        Text {
            objectName: "zoneText"
            Layout.fillWidth: true
            visible: strip.zoneText !== ""
            text: strip.zoneText
            color: Theme.textDim
            font.pixelSize: Theme.tinyFontSize
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            MouseArea {
                anchors.fill: parent
                onClicked: strip.doc.editChannel(strip.index, "zone")
            }
        }

        // name tag: a coloured plate, lit from above; double-click to rename
        Rectangle {
            objectName: "stripNamePlate"
            Layout.fillWidth: true
            Layout.preferredHeight: 22
            radius: Theme.radiusSmall
            border.color: Theme.outline
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.lighter(strip.color, 1.2) }
                GradientStop { position: 1.0; color: Qt.darker(strip.color, 1.3) }
            }
            Rectangle { x: 1; y: 1; width: parent.width - 2; height: 1; color: "#40ffffff" }
            Text {
                objectName: "stripName"
                anchors.fill: parent
                anchors.margins: 3
                visible: !nameField.visible
                text: strip.name
                color: "white"
                font.pixelSize: Theme.smallFontSize
                font.bold: true
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            HoverHandler { id: plateHover; enabled: strip.editable }
            ToolTip.visible: plateHover.hovered && !nameField.visible
            ToolTip.delay: 600
            ToolTip.text: strip.instrumentName !== "" && strip.instrumentName !== strip.name
                          ? qsTr("%1 · %2 (double-click to rename)").arg(strip.name).arg(strip.instrumentName)
                          : qsTr("%1 (double-click to rename it after the sound it plays)").arg(strip.name)
            TapHandler {
                onTapped: {
                    strip.doc.selectedChannel = strip.index
                    strip.takeKeys()
                }
                onDoubleTapped: strip.startRename()
            }
            StageTextField {
                id: nameField
                objectName: "stripNameField"
                anchors.fill: parent
                visible: false
                font.pixelSize: Theme.smallFontSize
                // Return or Enter saves it. The key stops here: on a Mac, Return
                // is also the mixer's "rename", which would open the field again.
                function commit() {
                    if (text.trim() !== "" && text.trim() !== strip.name) strip.doc.setChannelName(strip.index, text.trim())
                    visible = false
                    strip.takeKeys()
                }
                Keys.onReturnPressed: (event) => {
                    event.accepted = true
                    nameField.commit()
                }
                Keys.onEnterPressed: (event) => {
                    event.accepted = true
                    nameField.commit()
                }
                onActiveFocusChanged: if (!activeFocus) visible = false
                Keys.onEscapePressed: {
                    visible = false
                    strip.takeKeys()
                }
            }
        }
    }
}
