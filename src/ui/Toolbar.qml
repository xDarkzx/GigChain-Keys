pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The top bar: file and mode on the left, undo, where we are in the middle,
// the song's backing track, tempo and click, then the rig's state.
ToolBar {
    id: bar

    required property DocumentController doc
    required property EngineStatus engineStatus
    required property bool performMode
    required property bool practiceMode
    required property bool sidePanelOpen
    required property bool mixerOpen
    property MixerLayout mixerLayout: null // where the mixer goes (its button's menu)
    property SustainPadsController sustainPads: null // Sustain Pads (its button's menu)
    property SettingsController settings: null // the whole rig's transpose (its badge)
    required property bool keyboardOpen
    required property LoopController loops
    property AiControl aiControl: null // AI control (its button, shown while the MCP server is on)

    signal toggleKeyboard()
    signal loopControlsRequested()
    signal toggleMode()
    signal editRequested()
    signal practiceRequested()
    signal toggleSidePanel()
    signal toggleMixer()
    signal togglePanel()
    property bool panelOpen: true
    signal newRequested()
    signal openRequested()
    signal openRecentRequested(string path)
    signal saveRequested()
    signal saveAsRequested()
    signal settingsRequested()
    signal aiControlRequested()
    signal helpRequested(string topic) // "": the page for what is on screen
    signal aboutRequested()
    signal supportRequested()
    signal freeInstrumentsRequested()
    signal historyRequested() // the chord display clicked: what was played

    implicitHeight: 48
    // This bar is the window's title bar: drag it to move the window,
    // double-click it to maximise or restore (there is no Windows frame).
    background: StagePanel {
        bar: true
        DragHandler {
            target: null
            onActiveChanged: if (active) bar.Window.window.startSystemMove()
        }
        TapHandler {
            onDoubleTapped: {
                const w = bar.Window.window
                if (w.visibility === Window.Maximized) w.showNormal()
                else if (w.visibility !== Window.FullScreen) w.showMaximized()
            }
        }
    }

    // Narrow windows: the least needed parts step aside, one stage at a time,
    // until the row fits (measured, not guessed), so the buttons that matter
    // stay: 1 the CPU/RAM/MIDI display, 2 Undo/Redo, 3 Tap, 4 where the song
    // is, 5 the backing track's clock and markers, 6 Rec, 7 the Loops label
    // (its icon stays), 8 the chord held. Panic, the modes, the tempo, the
    // toggles, Settings, Help and the window's buttons never go.
    property int squeeze: 0
    property real loopsFullWidth: 0 // the Loops button with its label
    readonly property int squeezeStages: 8

    // What one stage gives back when it steps aside (0: it is not there anyway).
    function stageRoom(stage) {
        const gap = toolbarRow.spacing
        switch (stage) {
        case 1: return toolbarStats.implicitWidth + statsDivider.implicitWidth + 2 * gap
        case 2: return bar.performMode ? 0 : undoButton.implicitWidth + redoButton.implicitWidth + undoDivider.implicitWidth + 3 * gap
        case 3: return tapButton.implicitWidth - 1
        case 4: return bar.doc.canPlaySong ? songWhereLcd.width - 1 : 0
        case 5: return transport.visible ? trackClock.width + markerButton.implicitWidth - 2 : 0
        case 6: return bar.engineStatus.recording ? 0 : recordButton.implicitWidth + gap
        case 7: return Math.max(0, bar.loopsFullWidth - loopsMenuButton.implicitHeight)
        case 8: return chordLcd.width + gap
        }
        return 0
    }
    function fit() {
        if (bar.squeeze < 7) bar.loopsFullWidth = loopsMenuButton.implicitWidth
        let need = toolbarRow.implicitWidth // with what is shown now
        for (let stage = 1; stage <= bar.squeeze; ++stage) need += bar.stageRoom(stage) // everything shown
        let level = 0
        while (level < bar.squeezeStages && need > toolbarRow.width + 0.5) {
            ++level
            need -= bar.stageRoom(level)
        }
        bar.squeeze = level
    }
    // (Fitted just after a change, once the row has measured itself.)
    Timer {
        id: fitSoon
        interval: 0
        onTriggered: bar.fit()
    }
    Component.onCompleted: fitSoon.restart()

    RowLayout {
        id: toolbarRow
        objectName: "toolbarRow"
        anchors.fill: parent
        anchors.leftMargin: Theme.spacingLarge
        // (It ends before the window's buttons, and is cut there rather than run under them.)
        anchors.rightMargin: Theme.spacingLarge + (windowControls.visible ? windowControls.width + Theme.spacing : 0)
        clip: true
        spacing: Theme.spacing
        onWidthChanged: fitSoon.restart()
        onImplicitWidthChanged: fitSoon.restart()

        StageButton {
            iconSource: bar.sidePanelOpen ? "icons/chevron-left.svg" : "icons/chevron-right.svg"
            tip: bar.sidePanelOpen ? qsTr("Hide the side panel") : qsTr("Show the side panel")
            onClicked: bar.toggleSidePanel()
        }
        StageButton {
            text: qsTr("File")
            visible: !bar.performMode
            onClicked: fileMenu.popup(0, height)
            StageMenu {
                id: fileMenu
                StageMenuItem { text: qsTr("New"); onTriggered: bar.newRequested() }
                StageMenuItem { text: qsTr("Open…"); onTriggered: bar.openRequested() }
                StageMenu {
                    id: recentMenu
                    title: qsTr("Recent setlists")
                    enabled: bar.doc.recentFiles.length > 0
                    Instantiator {
                        model: bar.doc.recentFiles
                        delegate: StageMenuItem {
                            required property string modelData
                            text: modelData.split(/[\\/]/).pop()
                            ToolTip.visible: hovered
                            ToolTip.text: modelData
                            onTriggered: bar.openRecentRequested(modelData)
                        }
                        onObjectAdded: (index, object) => recentMenu.insertItem(index, object)
                        onObjectRemoved: (index, object) => recentMenu.removeItem(object)
                    }
                }
                StageMenuItem { text: qsTr("Save"); onTriggered: bar.saveRequested() }
                StageMenuItem { text: qsTr("Save As…"); onTriggered: bar.saveAsRequested() }
            }
        }

        // The loop pedal's menu: everything beyond the buttons over the mixer.
        StageButton {
            id: loopsMenuButton
            objectName: "loopsMenuButton"
            text: bar.squeeze >= 7 ? "" : qsTr("Loops")
            tip: bar.squeeze >= 7 ? qsTr("Loops") : ""
            iconSource: "icons/loop.svg"
            onClicked: loopsMenu.popup(0, height)
            StageMenu {
                id: loopsMenu
                objectName: "loopsMenu"
                StageMenuItem {
                    objectName: "loopsShowStrip"
                    text: qsTr("Show the looper strip")
                    checkable: true
                    checked: bar.loops.stripVisible
                    onTriggered: bar.loops.stripVisible = !bar.loops.stripVisible
                }
                StageMenuItem {
                    objectName: "loopsSync"
                    text: qsTr("Loops follow the tempo (bars)")
                    checkable: true
                    checked: bar.doc.songLoopSync
                    enabled: bar.doc.hasPatch
                    onTriggered: bar.doc.setSongLoopSync(bar.doc.songIndex, !bar.doc.songLoopSync)
                }
                // How long a loop is: it closes by itself at the end.
                StageMenu {
                    id: loopLengthMenu
                    objectName: "loopLengthMenu"
                    title: bar.doc.songLoopBars === 1 ? qsTr("Loop length: 1 bar")
                           : bar.doc.songLoopBars > 1 ? qsTr("Loop length: %1 bars").arg(bar.doc.songLoopBars)
                           : qsTr("Loop length: open")
                    enabled: bar.doc.hasPatch && bar.doc.songLoopSync
                    Instantiator {
                        model: [1, 2, 4, 8, 16, 0]
                        delegate: StageMenuItem {
                            id: lengthItem
                            required property int modelData
                            text: lengthItem.modelData === 1 ? qsTr("1 bar")
                                  : lengthItem.modelData > 1 ? qsTr("%1 bars").arg(lengthItem.modelData)
                                  : qsTr("Open: closes where I stop it")
                            checkable: true
                            checked: bar.doc.songLoopBars === lengthItem.modelData
                            onTriggered: bar.doc.setSongLoopBars(bar.doc.songIndex, lengthItem.modelData)
                        }
                        onObjectAdded: (index, object) => loopLengthMenu.insertItem(index, object)
                        onObjectRemoved: (index, object) => loopLengthMenu.removeItem(object)
                    }
                }
                StageMenuItem {
                    text: qsTr("Free loops: the first sets the tempo")
                    checkable: true
                    checked: bar.loops.tempoFromFirstLoop
                    enabled: !bar.doc.songLoopSync
                    onTriggered: bar.loops.tempoFromFirstLoop = !bar.loops.tempoFromFirstLoop
                }
                MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                StageMenuItem {
                    objectName: "loopsStopAll"
                    text: qsTr("Stop all loops")
                    enabled: bar.loops.loopCount > 0
                    onTriggered: bar.loops.stopAll()
                }
                StageMenuItem {
                    objectName: "loopsClearAll"
                    text: qsTr("Clear all loops")
                    enabled: bar.loops.loopCount > 0
                    onTriggered: bar.loops.clearAll()
                }
                StageMenuItem {
                    text: qsTr("Undo last layer (selected channel)")
                    enabled: bar.doc.selectedChannel >= 0
                    onTriggered: bar.loops.undo(bar.doc.selectedChannel)
                }
                MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                StageMenuItem {
                    objectName: "loopsLearn"
                    text: qsTr("Keyboard controls…")
                    onTriggered: bar.loopControlsRequested()
                }
            }
        }
        // What the loops are doing, while the looper strip is out of sight.
        LoopsPill {
            objectName: "loopsPill"
            loops: bar.loops
            visible: bar.loops.loopCount > 0 && (!bar.mixerOpen || !bar.loops.stripVisible)
        }

        StageDivider { vertical: true; Layout.fillHeight: true; Layout.topMargin: 8; Layout.bottomMargin: 8 }

        // Edit / Perform / Practice: one segmented switch.
        Row {
            spacing: -1
            StageButton {
                objectName: "editButton"
                text: qsTr("Edit")
                checked: !bar.performMode && !bar.practiceMode
                onClicked: bar.editRequested()
            }
            StageButton {
                objectName: "performButton"
                text: qsTr("Perform")
                checked: bar.performMode
                onClicked: if (!bar.performMode) bar.toggleMode()
            }
            StageButton {
                objectName: "practiceButton"
                text: qsTr("Practice")
                checked: bar.practiceMode
                tip: qsTr("Practise the song: its chords fall onto a keyboard")
                onClicked: bar.practiceRequested()
            }
        }

        StageButton {
            objectName: "panicButton"
            text: qsTr("Panic")
            iconSource: "icons/alert-octagon.svg"
            tone: "danger"
            tip: qsTr("Stop every sound now (stuck notes, runaway effects)")
            onClicked: bar.engineStatus.panic()
        }
        // Recording the performance: what the audience hears, to a WAV.
        StageButton {
            id: recordButton
            objectName: "recordButton"
            // (Stepped aside in a narrow window, but never while it records.)
            visible: bar.squeeze < 6 || bar.engineStatus.recording
            text: bar.engineStatus.recording ? qsTr("● Stop rec") : qsTr("● Rec")
            tone: bar.engineStatus.recording ? "danger" : ""
            checked: bar.engineStatus.recording
            tip: bar.engineStatus.recording ? qsTr("Stop recording (it is saved in your Music folder)")
                                            : qsTr("Record what the audience hears to a WAV file in your Music folder")
            onClicked: bar.engineStatus.toggleRecording()
        }

        StageDivider { id: undoDivider; vertical: true; Layout.fillHeight: true; Layout.topMargin: 8; Layout.bottomMargin: 8; visible: !bar.performMode && bar.squeeze < 2 }

        StageButton {
            id: undoButton
            objectName: "undoButton"
            iconSource: "icons/undo.svg"
            visible: !bar.performMode && bar.squeeze < 2
            enabled: bar.doc.canUndo
            tip: qsTr("Undo (%1)").arg(Theme.keys("Ctrl+Z"))
            onClicked: bar.doc.undo()
        }
        StageButton {
            id: redoButton
            objectName: "redoButton"
            iconSource: "icons/redo.svg"
            visible: !bar.performMode && bar.squeeze < 2
            enabled: bar.doc.canRedo
            tip: qsTr("Redo (%1)").arg(Theme.keys("Ctrl+Shift+Z"))
            onClicked: bar.doc.redo()
        }

        // The window's title, as MainStage's display: an LCD in the middle of
        // the bar with the song and patch playing, the setlist (a dot while
        // unsaved) above them.
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            LcdPanel {
                id: titleLcd
                anchors.centerIn: parent
                width: Math.min(parent.width - 4, 460)
                height: 40
                visible: bar.doc.hasSetlist && width > 80
                Text {
                    id: setlistLine
                    objectName: "windowSetlist"
                    x: 10
                    y: 3
                    width: parent.width - 20
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                    text: (bar.doc.dirty ? "● " : "") + bar.doc.displayName
                    color: Theme.lcdTextDim
                    font.pixelSize: 10
                }
                Text {
                    objectName: "windowTitle"
                    x: 10
                    anchors.top: setlistLine.bottom
                    width: parent.width - 20
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                    textFormat: Text.StyledText
                    function escaped(s) { return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;") }
                    text: bar.doc.hasPatch ? "<b>" + escaped(bar.doc.currentSongName) + "</b>  <font color='" + Theme.lcdAccent + "'>"
                                             + escaped(bar.doc.currentPatchName) + "</font>" : ""
                    color: Theme.lcdText
                    font.pixelSize: 15
                }
            }
        }

        // A song with sections: Play/Stop its count (the backing track goes
        // with it), and where it is.
        Row {
            objectName: "songTransport"
            visible: bar.doc.canPlaySong
            spacing: -1
            StageButton {
                objectName: "songPlayButton"
                iconSource: bar.engineStatus.songPlaying ? "icons/player-stop.svg" : "icons/player-play.svg"
                checked: bar.engineStatus.songPlaying
                tip: bar.engineStatus.songPlaying ? qsTr("Stop the song (Space)")
                                                  : qsTr("Play the song at its tempo along its flow (Space): its instruments change by themselves at each part. "
                                                         + "N next part, Shift+N repeat it, H hold it, Shift+Space stop at its end")
                onClicked: bar.engineStatus.songPlaying ? bar.doc.stopSong() : bar.doc.playSong()
            }
            LcdPanel {
                id: songWhereLcd
                visible: bar.squeeze < 4
                width: 160
                height: Theme.controlHeight
                readonly property var section: bar.engineStatus.songSection >= 0
                                               && bar.engineStatus.songSection < bar.doc.currentSections.length
                                               ? bar.doc.currentSections[bar.engineStatus.songSection] : null
                Text {
                    objectName: "songWhere"
                    anchors.fill: parent
                    anchors.margins: 6
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                    // (A song without section titles: one part, the whole song.)
                    text: parent.section === null && bar.engineStatus.songPlaying
                            ? qsTr("Song · %1/%2").arg(bar.engineStatus.songBar).arg(bar.engineStatus.songBars)
                              + (bar.engineStatus.songQueued !== "" ? "  " + bar.engineStatus.songQueued : "")
                          : parent.section === null ? (bar.doc.canPlaySong ? qsTr("Song") : "")
                          : bar.engineStatus.songCountingIn ? qsTr("Count-in…")
                          : bar.engineStatus.songPlaying ? qsTr("%1 · %2/%3").arg(parent.section.name).arg(bar.engineStatus.songBar).arg(bar.engineStatus.songBars)
                                                           + (bar.engineStatus.songQueued !== "" ? "  " + bar.engineStatus.songQueued : "")
                          : parent.section.name
                    color: bar.engineStatus.songPlaying ? Theme.chord : Theme.lcdText
                    font.pixelSize: Theme.smallFontSize
                    font.bold: true
                    font.family: "Consolas"
                }
            }
        }

        // The chord the keys held make ("Cmaj7", "D/F#"); let go, the last
        // one stays, dimmed, until the next is played.
        LcdPanel {
            id: chordLcd
            visible: bar.squeeze < 8
            implicitWidth: 84
            implicitHeight: Theme.controlHeight
            Text {
                objectName: "chordHeld"
                readonly property string now: bar.engineStatus.chordHeld
                readonly property bool held: now !== ""
                property string last: ""
                onNowChanged: if (now !== "") last = now
                anchors.fill: parent
                anchors.margins: 4
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                text: last
                color: held ? Theme.chord : Theme.lcdTextDim
                font.pixelSize: Theme.fontSize + 2
                font.bold: true
                font.family: "Consolas"
            }
            // Hovered: the keys it was played with; clicked: everything played (History).
            HoverHandler {
                id: chordHover
                cursorShape: Qt.PointingHandCursor
            }
            // A fingertip's height to tap (the toolbar's own), the display's look unchanged.
            Item {
                objectName: "chordHistoryTap"
                anchors.centerIn: parent
                width: parent.width
                height: Math.max(parent.height, Theme.touchTarget)
                TapHandler { onTapped: bar.historyRequested() }
            }
            ToolTip {
                objectName: "chordKeysTip"
                visible: chordHover.hovered
                delay: 300
                contentItem: Column {
                    spacing: 6
                    Label {
                        text: bar.engineStatus.lastKeys.length > 0
                              ? qsTr("The keys you played last")
                              : qsTr("The chord the keys you hold make")
                        color: Theme.text
                        font.bold: true
                    }
                    KeysPicture {
                        visible: bar.engineStatus.lastKeys.length > 0
                        notes: bar.engineStatus.lastKeys
                    }
                    Label {
                        text: qsTr("Click to see everything you played (History)")
                        color: Theme.textDim
                    }
                }
            }
        }

        // Backing track of the song: rewind, play/pause, where it is (a song
        // with sections plays it from its own Play).
        Row {
            id: transport
            visible: bar.doc.songBackingTrack !== "" || bar.doc.songStems.length > 0
            spacing: -1
            function clock(seconds) {
                const s = Math.max(0, Math.floor(seconds))
                return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0")
            }
            StageButton {
                iconSource: "icons/player-skip-back.svg"
                visible: !bar.doc.canPlaySong
                enabled: bar.engineStatus.trackLoaded
                tip: qsTr("Back to the start of the backing track")
                onClicked: bar.engineStatus.rewindTrack()
            }
            StageButton {
                objectName: "trackPlayButton"
                visible: !bar.doc.canPlaySong
                iconSource: bar.engineStatus.trackPlaying ? "icons/player-pause.svg" : "icons/player-play.svg"
                checked: bar.engineStatus.trackPlaying
                enabled: bar.engineStatus.trackLoaded
                tip: qsTr("Play or pause the backing track (%1)").arg(bar.doc.songBackingTrack)
                onClicked: bar.engineStatus.playPauseTrack()
            }
            // Where it is: a recessed display.
            LcdPanel {
                id: trackClock
                visible: bar.squeeze < 5
                width: 96
                height: Theme.controlHeight
                Text {
                    anchors.centerIn: parent
                    text: bar.engineStatus.trackLoading ? qsTr("Reading…")
                                                        : transport.clock(bar.engineStatus.trackPosition) + " / "
                                                          + transport.clock(bar.engineStatus.trackLength)
                    color: Theme.lcdText
                    font.pixelSize: Theme.smallFontSize
                    font.family: "Consolas"
                }
            }
            // Markers: jump to a marked place; mark where it is now; the song's stems.
            StageButton {
                id: markerButton
                objectName: "markerButton"
                visible: bar.squeeze < 5
                iconSource: "icons/flag.svg"
                enabled: bar.engineStatus.trackLoaded
                tip: bar.doc.songMarkers.length > 0 ? qsTr("Markers: jump to a marked place in the track")
                                                    : qsTr("Mark places in the track to jump to (Verse 2, Outro…)")
                onClicked: markerMenu.popup(markerButton, 0, markerButton.height)
            }
            StageMenu {
                id: markerMenu
                objectName: "markerMenu"
                Instantiator {
                    model: bar.doc.songMarkers
                    delegate: StageMenuItem {
                        required property var modelData
                        text: modelData.name + "  " + transport.clock(modelData.seconds)
                        onTriggered: bar.engineStatus.seekTrack(modelData.seconds)
                    }
                    onObjectAdded: (i, object) => markerMenu.insertItem(i, object)
                    onObjectRemoved: (i, object) => markerMenu.removeItem(object)
                }
                MenuSeparator {
                    visible: bar.doc.songMarkers.length > 0
                    contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder }
                }
                StageMenuItem {
                    text: qsTr("Add Marker at %1…").arg(transport.clock(bar.engineStatus.trackPosition))
                    onTriggered: {
                        markerName.at = bar.engineStatus.trackPosition
                        markerName.text = qsTr("Marker %1").arg(bar.doc.songMarkers.length + 1)
                        markerNameDialog.open()
                    }
                }
                StageMenu {
                    id: removeMarkerMenu
                    title: qsTr("Remove Marker")
                    enabled: bar.doc.songMarkers.length > 0
                    Instantiator {
                        model: bar.doc.songMarkers
                        delegate: StageMenuItem {
                            required property var modelData
                            required property int index
                            text: modelData.name + "  " + transport.clock(modelData.seconds)
                            onTriggered: bar.doc.removeSongMarker(bar.doc.songIndex, index)
                        }
                        onObjectAdded: (i, object) => removeMarkerMenu.insertItem(i, object)
                        onObjectRemoved: (i, object) => removeMarkerMenu.removeItem(object)
                    }
                }
            }
            StageDialog {
                id: markerNameDialog
                objectName: "markerNameDialog"
                title: qsTr("Marker at %1").arg(transport.clock(markerName.at))
                width: 320
                onOpened: {
                    markerName.forceActiveFocus()
                    markerName.selectAll()
                }
                function add() {
                    if (bar.doc.addSongMarker(bar.doc.songIndex, markerName.text, markerName.at)) close()
                }
                ColumnLayout {
                    width: parent.width
                    spacing: 10
                    StageTextField {
                        id: markerName
                        objectName: "markerName"
                        property real at: 0
                        Layout.fillWidth: true
                        Layout.margins: 20
                        Layout.bottomMargin: 0
                        placeholderText: qsTr("Chorus 2, Outro…")
                        onAccepted: markerNameDialog.add()
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignRight
                        Layout.margins: 20
                        Layout.topMargin: 0
                        StageButton { text: qsTr("Cancel"); onClicked: markerNameDialog.close() }
                        StageButton { text: qsTr("Add"); onClicked: markerNameDialog.add() }
                    }
                }
            }
        }

        // Tempo: the number (click to type one), TAP it in, and the click.
        Row {
            spacing: -1
            // A recessed display; click it, type a new tempo, Enter (Esc keeps it).
            LcdPanel {
                id: tempoField
                objectName: "tempoField"
                width: 74
                height: Theme.controlHeight
                border.color: tempoInput.visible ? Theme.accent : "#000000"
                readonly property string shown: bar.engineStatus.tempo.toFixed(bar.engineStatus.tempo % 1 === 0 ? 0 : 1)
                Row {
                    anchors.centerIn: parent
                    spacing: 4
                    visible: !tempoInput.visible
                    Text {
                        text: tempoField.shown
                        color: Theme.lcdText
                        font.pixelSize: Theme.fontSize
                        font.bold: true
                        font.family: "Consolas"
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("BPM")
                        color: Theme.lcdTextDim
                        font.pixelSize: Theme.tinyFontSize
                    }
                }
                TextInput {
                    id: tempoInput
                    anchors.fill: parent
                    anchors.margins: 3
                    visible: false
                    horizontalAlignment: TextInput.AlignHCenter
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.readoutText
                    selectionColor: Theme.accent
                    selectedTextColor: "white"
                    font.pixelSize: Theme.fontSize
                    font.family: "Consolas"
                    selectByMouse: true
                    validator: DoubleValidator { bottom: 20; top: 400; decimals: 1 }
                    onAccepted: {
                        visible = false
                        bar.engineStatus.setTempo(parseFloat(text))
                    }
                    Keys.onEscapePressed: visible = false
                    onActiveFocusChanged: if (!activeFocus) visible = false
                }
                HoverHandler { id: tempoHover; cursorShape: Qt.IBeamCursor }
                TapHandler {
                    enabled: !tempoInput.visible
                    onTapped: {
                        tempoInput.text = tempoField.shown
                        tempoInput.visible = true
                        tempoInput.forceActiveFocus()
                        tempoInput.selectAll()
                    }
                }
                ToolTip.visible: tempoHover.hovered && !tempoInput.visible
                ToolTip.text: qsTr("Tempo for arpeggiators, delays and the click: click to type one. Songs can have their own (right-click a song).")
            }
            // The whole rig transposed (Settings > General): never forgotten on.
            // A click opens its menu (a stray click mid-song never changes key).
            StageButton {
                id: transposeBadge
                objectName: "transposeBadge"
                visible: bar.settings !== null && bar.settings.globalTranspose !== 0
                text: bar.settings ? qsTr("Transpose %1%2").arg(bar.settings.globalTranspose > 0 ? "+" : "").arg(bar.settings.globalTranspose) : ""
                tone: "accent"
                tip: qsTr("Every keyboard is transposed. Click to change it or turn it off.")
                onClicked: transposeMenu.popup(transposeBadge, 0, transposeBadge.height)
                StageMenu {
                    id: transposeMenu
                    // (Finger-sized rows: a neighbouring row would change the key.)
                    StageMenuItem { implicitHeight: Theme.touchTarget; text: qsTr("Up a semitone"); onTriggered: bar.settings.globalTranspose += 1 }
                    StageMenuItem { implicitHeight: Theme.touchTarget; text: qsTr("Down a semitone"); onTriggered: bar.settings.globalTranspose -= 1 }
                    StageMenuItem { implicitHeight: Theme.touchTarget; text: qsTr("Off"); onTriggered: bar.settings.globalTranspose = 0 }
                }
            }
            StageButton {
                id: tapButton
                objectName: "tapButton"
                visible: bar.squeeze < 3
                text: qsTr("Tap")
                tip: qsTr("Tap along: the tempo follows your taps")
                onPressed: bar.engineStatus.tapTempo()
            }
            StageButton {
                id: clickButton
                objectName: "clickButton"
                iconSource: "icons/metronome.svg"
                checkable: true
                checked: bar.engineStatus.clickOn
                tip: qsTr("A click on every beat (right-click: its volume, when it plays, the big count-in)")
                onClicked: {
                    if (clickHold.fired) { // (its release: the menu was the answer)
                        clickHold.fired = false
                        clickButton.checked = Qt.binding(() => bar.engineStatus.clickOn)
                        return
                    }
                    bar.engineStatus.clickOn = checked
                }
                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: clickMenu.popup(clickButton, 0, clickButton.height)
                }
                // A finger held (no right button on a touch screen, #120): the
                // menu, and the click is then not switched. A mouse's slow
                // click stays a click, and its press ends any finger's hold.
                LongPress {
                    id: clickHold
                    onHeld: clickMenu.popup(clickButton, 0, clickButton.height)
                }
                TapHandler {
                    acceptedDevices: PointerDevice.Mouse
                    onPressedChanged: if (pressed) clickHold.fired = false
                }
                StageMenu {
                    id: clickMenu
                    objectName: "clickMenu"
                    StageMenuItem {
                        objectName: "clickOnItem"
                        text: qsTr("Click on")
                        checkable: true
                        checked: bar.engineStatus.clickOn
                        onTriggered: bar.engineStatus.clickOn = !bar.engineStatus.clickOn
                    }
                    StageMenuItem {
                        objectName: "clickWhilePlaying"
                        text: qsTr("Only while a song or Practice plays")
                        checkable: true
                        checked: bar.engineStatus.clickOnlyWhilePlaying
                        onTriggered: bar.engineStatus.clickOnlyWhilePlaying = !bar.engineStatus.clickOnlyWhilePlaying
                    }
                    StageMenuItem {
                        objectName: "bigCountInItem"
                        text: qsTr("Big count-in on screen")
                        checkable: true
                        checked: bar.engineStatus.bigCountIn
                        onTriggered: bar.engineStatus.bigCountIn = !bar.engineStatus.bigCountIn
                    }
                    MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                    // Its volume: a slider in the menu (dB, -40 to 0).
                    MenuItem {
                        id: clickVolumeItem
                        objectName: "clickVolumeItem"
                        hoverEnabled: false
                        background: Item {}
                        contentItem: Row {
                            spacing: 8
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                text: qsTr("Volume")
                                color: Theme.text
                            }
                            Slider {
                                id: clickVolume
                                objectName: "clickVolumeSlider"
                                anchors.verticalCenter: parent.verticalCenter
                                width: 140
                                from: -40
                                to: 0
                                stepSize: 1
                                value: bar.engineStatus.clickVolumeDb
                                onMoved: bar.engineStatus.clickVolumeDb = value
                            }
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                width: 44
                                text: qsTr("%1 dB").arg(Math.round(clickVolume.value))
                                color: Theme.textDim
                            }
                        }
                    }
                }
            }
        }

        StageDivider { id: statsDivider; vertical: true; Layout.fillHeight: true; Layout.topMargin: 8; Layout.bottomMargin: 8; visible: bar.squeeze < 1 }

        // The rig's state on one display: CPU, plugin memory, and the MIDI light
        // (a narrow window: it steps aside first).
        LcdPanel {
            id: toolbarStats
            objectName: "toolbarStats"
            visible: bar.squeeze < 1
            implicitWidth: stats.implicitWidth + 16
            implicitHeight: Theme.controlHeight
        Row {
            id: stats
            anchors.centerIn: parent
            spacing: 10
        StatBox {
            objectName: "cpuBox"
            anchors.verticalCenter: parent.verticalCenter
            label: qsTr("CPU")
            value: Math.round(bar.engineStatus.cpuLoad * 100) + "%"
            widest: "100%"
            labelColor: Theme.lcdTextDim
            valueColor: bar.engineStatus.cpuLoad > 0.8 ? Theme.ledRed : Theme.lcdText
        }
        StatBox {
            objectName: "ramBox"
            anchors.verticalCenter: parent.verticalCenter
            // plugin RAM matters live: sample libraries can take gigabytes
            label: qsTr("RAM")
            value: bar.engineStatus.memoryMb >= 1024 ? (bar.engineStatus.memoryMb / 1024).toFixed(1) + " GB"
                                                     : bar.engineStatus.memoryMb + " MB"
            widest: "1023 MB"
            labelColor: Theme.lcdTextDim
            valueColor: Theme.lcdText
        }
        // MIDI light: an LED, lit (and glowing) while notes come in.
        Row {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 5
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 9
                height: 9
                radius: 4.5
                border.color: "#000000"
                color: bar.engineStatus.midiActivity ? Theme.ledGreen : Theme.ledOff
                Rectangle {
                    visible: bar.engineStatus.midiActivity
                    anchors.centerIn: parent
                    width: 17; height: 17; radius: 8.5
                    color: "transparent"
                    border.color: Qt.rgba(0.26, 0.83, 0.42, 0.35)
                    border.width: 3
                }
            }
            Text { text: qsTr("MIDI"); color: Theme.lcdTextDim; font.pixelSize: Theme.tinyFontSize; anchors.verticalCenter: parent.verticalCenter }
        }
        }
        }

        StageDivider { vertical: true; Layout.fillHeight: true; Layout.topMargin: 8; Layout.bottomMargin: 8 }

        // AI control: shown while the MCP server is on; lit while an AI app is connected.
        StageButton {
            objectName: "aiControlButton"
            visible: bar.aiControl !== null && bar.aiControl.enabled
            iconSource: "icons/robot.svg"
            checked: bar.aiControl !== null && bar.aiControl.connectedCount > 0
            tip: checked ? qsTr("AI control: an AI app is connected. Click to see what it does, or to stop it")
                         : qsTr("AI control: AI apps may ask to be let in. Click to see them")
            onClicked: bar.aiControlRequested()
        }
        StageButton {
            objectName: "keyboardButton"
            visible: !bar.practiceMode // (Practice has its own)
            iconSource: "icons/keyboard.svg"
            checkable: true
            checked: bar.keyboardOpen
            tip: qsTr("Show or hide the keyboard: the keys light up as you play")
            onClicked: bar.toggleKeyboard()
        }
        // How the sound's instruments play: all together (layers), or the
        // selected strip alone. Lit while one at a time.
        StageButton {
            objectName: "playModeButton"
            visible: !bar.practiceMode
            readonly property bool one: bar.doc.playMode === 1
            iconSource: one ? "icons/stack-single.svg" : "icons/stack-2.svg"
            checked: one
            tip: one ? qsTr("One instrument at a time: only the selected strip plays (click a strip to switch). Click for all together")
                     : qsTr("All instruments together (layers): every strip plays on every note. Click for one at a time")
            onClicked: bar.doc.setPlayMode(one ? 0 : 1)
        }
        // The mixer: a click drops down where it goes (hidden, along the
        // bottom, down the left or right side, or a window of its own).
        StageButton {
            id: mixerButton
            objectName: "mixerButton"
            iconSource: "icons/adjustments-horizontal.svg"
            visible: !bar.performMode && !bar.practiceMode
            readonly property bool detached: bar.mixerLayout !== null && bar.mixerLayout.detached
            readonly property int place: bar.mixerLayout !== null ? bar.mixerLayout.placement : MixerLayout.Bottom
            checked: bar.mixerOpen || detached
            tip: qsTr("The mixer: hide it, or choose where it goes (%1 for its own window)").arg(Theme.keys("Ctrl+Shift+M"))
            onClicked: mixerMenu.popup(0, height)
            // Shown here, in its place in the window (from its own window, or hidden).
            function placeAt(where) {
                bar.mixerLayout.detached = false
                bar.mixerLayout.placement = where
                if (!bar.mixerOpen) bar.toggleMixer()
            }
            StageMenu {
                id: mixerMenu
                objectName: "mixerMenu"
                StageMenuItem {
                    objectName: "mixerHide"
                    text: qsTr("Hide the mixer")
                    checkable: true
                    checked: !bar.mixerOpen && !mixerButton.detached
                    onTriggered: {
                        if (bar.mixerLayout !== null) bar.mixerLayout.detached = false
                        if (bar.mixerOpen) bar.toggleMixer()
                    }
                }
                MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                StageMenuItem {
                    objectName: "mixerAtBottom"
                    text: qsTr("Along the bottom")
                    icon.source: "icons/layout-bottombar.svg"
                    checkable: true
                    checked: bar.mixerOpen && !mixerButton.detached && mixerButton.place === MixerLayout.Bottom
                    onTriggered: mixerButton.placeAt(MixerLayout.Bottom)
                }
                StageMenuItem {
                    objectName: "mixerAtLeft"
                    text: qsTr("Down the left side")
                    icon.source: "icons/layout-sidebar.svg"
                    checkable: true
                    checked: bar.mixerOpen && !mixerButton.detached && mixerButton.place === MixerLayout.Left
                    onTriggered: mixerButton.placeAt(MixerLayout.Left)
                }
                StageMenuItem {
                    objectName: "mixerAtRight"
                    text: qsTr("Down the right side")
                    icon.source: "icons/layout-sidebar-right.svg"
                    checkable: true
                    checked: bar.mixerOpen && !mixerButton.detached && mixerButton.place === MixerLayout.Right
                    onTriggered: mixerButton.placeAt(MixerLayout.Right)
                }
                StageMenuItem {
                    objectName: "mixerInWindow"
                    text: qsTr("In a window of its own")
                    icon.source: "icons/app-window.svg"
                    checkable: true
                    checked: mixerButton.detached
                    onTriggered: bar.mixerLayout.detached = true
                }
            }
        }
        StageButton {
            objectName: "panelButton"
            iconSource: "icons/layout-grid.svg"
            visible: !bar.practiceMode
            checkable: true
            checked: bar.panelOpen
            tip: qsTr("Show or hide the panel: your sounds and parts as buttons, and your keyboard's pads for them")
            onClicked: bar.togglePanel()
        }
        // Sustain Pads: a click drops down its unit's place (hidden, under the
        // main area, a window of its own) and switches the pad on or off.
        StageButton {
            id: padsButton
            objectName: "sustainPadsButton"
            visible: bar.sustainPads !== null && !bar.practiceMode
            iconSource: "icons/ripple.svg"
            readonly property bool shown: bar.sustainPads !== null && bar.sustainPads.shown
            readonly property bool detached: bar.sustainPads !== null && bar.sustainPads.detached
            checked: shown
            tone: bar.sustainPads !== null && bar.sustainPads.active ? "accent" : "normal"
            tip: bar.sustainPads !== null && bar.sustainPads.active
                 ? qsTr("Sustain Pads: playing in %1 (%2)").arg(bar.sustainPads.keyNames[bar.sustainPads.key])
                                                           .arg(bar.sustainPads.presetNames[bar.sustainPads.preset])
                 : qsTr("Sustain Pads: a pad held under the song, on one key")
            onClicked: padsMenu.popup(0, height)
            StageMenu {
                id: padsMenu
                objectName: "sustainPadsMenu"
                StageMenuItem {
                    objectName: "sustainPadsHide"
                    text: qsTr("Hide Sustain Pads")
                    checkable: true
                    checked: !padsButton.shown
                    onTriggered: bar.sustainPads.shown = false
                }
                MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                StageMenuItem {
                    objectName: "sustainPadsInBar"
                    text: qsTr("Under the main area")
                    icon.source: "icons/layout-bottombar.svg"
                    checkable: true
                    checked: padsButton.shown && !padsButton.detached
                    onTriggered: {
                        bar.sustainPads.detached = false
                        bar.sustainPads.shown = true
                    }
                }
                StageMenuItem {
                    objectName: "sustainPadsInWindow"
                    text: qsTr("In a window of its own")
                    icon.source: "icons/app-window.svg"
                    checkable: true
                    checked: padsButton.shown && padsButton.detached
                    onTriggered: {
                        bar.sustainPads.detached = true
                        bar.sustainPads.shown = true
                    }
                }
                MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                StageMenuItem {
                    objectName: "sustainPadsActivate"
                    text: bar.sustainPads !== null && bar.sustainPads.active ? qsTr("Fade the pad out") : qsTr("Fade the pad in")
                    onTriggered: bar.sustainPads.active = !bar.sustainPads.active
                }
            }
        }
        StageButton {
            objectName: "settingsButton"
            iconSource: "icons/settings.svg"
            tip: qsTr("Settings: audio, MIDI, pedals and plugins (%1)").arg(Theme.keys("Ctrl+,"))
            onClicked: bar.settingsRequested()
        }
        // Help: the user guide, the shortcuts, about the app.
        StageButton {
            objectName: "helpButton"
            iconSource: "icons/info-circle.svg"
            tip: qsTr("Help: the user guide (%1)").arg(Theme.keys("F1"))
            onClicked: helpMenu.popup(0, height)
            StageMenu {
                id: helpMenu
                StageMenuItem { text: qsTr("User guide"); onTriggered: bar.helpRequested("") }
                StageMenuItem { text: qsTr("Getting started"); onTriggered: bar.helpRequested("getting-started") }
                StageMenuItem { text: qsTr("How Practice works"); onTriggered: bar.helpRequested("practice") }
                StageMenuItem { text: qsTr("Keyboard shortcuts"); onTriggered: bar.helpRequested("shortcuts") }
                StageMenuItem { text: qsTr("Troubleshooting"); onTriggered: bar.helpRequested("troubleshooting") }
                MenuSeparator { contentItem: Rectangle { implicitHeight: 1; color: Theme.stripBorder } }
                // (Here as well as the chord display, which a narrow window hides.)
                StageMenuItem {
                    objectName: "historyItem"
                    implicitHeight: Theme.touchTarget
                    text: qsTr("History: everything you played…")
                    onTriggered: bar.historyRequested()
                }
                StageMenuItem {
                    objectName: "freeInstrumentsItem"
                    text: qsTr("Get free instruments…")
                    onTriggered: bar.freeInstrumentsRequested()
                }
                StageMenuItem {
                    objectName: "supportItem"
                    implicitHeight: Theme.touchTarget
                    text: qsTr("♥ Support %1…").arg(Branding.name)
                    onTriggered: bar.supportRequested()
                }
                StageMenuItem { text: qsTr("About %1").arg(Branding.name); onTriggered: bar.aboutRequested() }
            }
        }

    }

    // Minimise, maximise, close: at the right end, as on Windows. Pinned there,
    // out of the row of buttons: however narrow the window, they are always
    // there (the row gives way: it ends before them, its least needed parts
    // hidden first).
    WindowControls {
        id: windowControls
        objectName: "windowControls"
        visible: bar.Window.window !== null && bar.Window.window.visibility !== Window.FullScreen
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacingLarge
        anchors.verticalCenter: parent.verticalCenter
    }
}
