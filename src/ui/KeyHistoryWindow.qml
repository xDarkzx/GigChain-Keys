pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

// History: everything played, a phrase at a time (the keys drawn, played
// again, saved as a MIDI file), and the gig log (the songs and sounds
// switched to, and the warnings shown), a day at a time. Kept only on this
// computer.
StageDialog {
    id: dialog
    objectName: "keyHistoryWindow"

    required property KeyHistory history

    property string day: ""
    property int chosen: -1 // the phrase shown (its index in the day)
    readonly property bool showing: dialog.opened || dialog.visible

    // (Read again whenever the history changes: the binding names `days`.)
    readonly property var days: dialog.showing ? dialog.history.days : []
    readonly property var phraseList: {
        void dialog.days
        return dialog.showing && dialog.day !== "" ? dialog.history.phrases(dialog.day, search.text) : []
    }
    readonly property var logList: {
        void dialog.days
        return dialog.showing && dialog.day !== "" ? dialog.history.gigLog(dialog.day) : []
    }
    readonly property var shown: {
        void dialog.days
        return dialog.showing && dialog.chosen >= 0 ? dialog.history.phrase(dialog.day, dialog.chosen) : ({})
    }
    readonly property var shownSummary: dialog.phraseList.find(p => p.index === dialog.chosen) ?? null

    function dayName(day) {
        const date = new Date(day + "T00:00:00")
        const today = new Date()
        if (date.toDateString() === today.toDateString()) return qsTr("Today")
        return date.toLocaleDateString(Qt.locale(), Locale.LongFormat)
    }
    // A day shown, its newest phrase chosen (the list is read again at once).
    function showDay(day) {
        dialog.day = day
        dialog.chosen = dialog.phraseList.length > 0 ? dialog.phraseList[0].index : -1
    }
    function timeOf(ms) { return new Date(ms).toLocaleTimeString(Qt.locale(), "HH:mm:ss") }

    onAboutToShow: {
        const list = dialog.history.days
        dialog.showDay(list.length > 0 ? list[0] : "")
    }
    onClosed: dialog.history.stopPlayBack()
    // A first day kept while open (or the day shown cleared or gone): the newest.
    onDaysChanged: {
        if (dialog.days.indexOf(dialog.day) < 0) dialog.showDay(dialog.days.length > 0 ? dialog.days[0] : "")
    }
    onPhraseListChanged: {
        if (dialog.chosen >= 0 && dialog.phraseList.some(p => p.index === dialog.chosen)) return
        dialog.chosen = dialog.phraseList.length > 0 ? dialog.phraseList[0].index : -1
    }

    title: qsTr("History")
    width: Math.min(1000, Overlay.overlay ? Overlay.overlay.width - 40 : 1000)
    height: Math.min(680, Overlay.overlay ? Overlay.overlay.height - 40 : 680)

    ColumnLayout {
        width: dialog.width
        height: dialog.height - 46
        spacing: 0

        // The day, and what is kept.
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.spacingLarge
            spacing: Theme.spacing
            TabBar {
                id: tabs
                spacing: 0
                background: Rectangle { color: "transparent" }
                StageTabButton { text: qsTr("What you played"); width: implicitWidth + 32 }
                StageTabButton { text: qsTr("Gig log"); width: implicitWidth + 32 }
            }
            Item { Layout.fillWidth: true }
            StageComboBox {
                objectName: "historyDay"
                implicitWidth: 230
                Layout.preferredHeight: Theme.touchTarget
                rowHeight: Theme.touchTarget
                enabled: dialog.days.length > 0
                model: dialog.days.map(d => dialog.dayName(d))
                currentIndex: dialog.days.indexOf(dialog.day)
                onActivated: (i) => dialog.showDay(dialog.days[i])
            }
        }

        Label {
            visible: dialog.history.problem !== ""
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spacingLarge
            Layout.rightMargin: Theme.spacingLarge
            wrapMode: Text.Wrap
            color: Theme.ledRed
            text: dialog.history.problem
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabs.currentIndex

            // ------------------------------------------------ what was played
            RowLayout {
                spacing: 0
                ColumnLayout {
                    Layout.preferredWidth: 330
                    Layout.fillHeight: true
                    Layout.leftMargin: Theme.spacingLarge
                    spacing: Theme.spacing
                    StageTextField {
                        id: search
                        objectName: "historySearch"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Find a song, sound or chord")
                    }
                    ListView {
                        id: phraseView
                        objectName: "historyPhrases"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        model: dialog.phraseList
                        ScrollBar.vertical: ScrollBar {}
                        delegate: Rectangle {
                            id: row
                            required property var modelData
                            required property int index
                            width: phraseView.width
                            height: 56
                            color: row.modelData.index === dialog.chosen ? Theme.listRowHover
                                                                         : (row.index % 2 ? Theme.listRowOdd : Theme.listRowEven)
                            border.color: row.modelData.index === dialog.chosen ? Theme.accent : "transparent"
                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 6
                                spacing: 2
                                Label {
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    font.bold: true
                                    color: Theme.text
                                    text: dialog.timeOf(row.modelData.start) + "  " + (row.modelData.song !== "" ? row.modelData.song : row.modelData.sound)
                                }
                                Label {
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    color: Theme.textDim
                                    text: (row.modelData.chords !== "" ? row.modelData.chords + "  ·  " : "")
                                          + qsTr("%n note(s)", "", row.modelData.notes) + "  ·  "
                                          + qsTr("%1 s").arg(Math.round(row.modelData.seconds))
                                }
                            }
                            TapHandler { onTapped: dialog.chosen = row.modelData.index }
                        }
                        Label {
                            anchors.centerIn: parent
                            width: parent.width - 20
                            visible: phraseView.count === 0
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            color: Theme.textDim
                            text: !dialog.history.recording ? qsTr("Nothing is kept: tick Keep what I play below.")
                                  : search.text !== "" ? qsTr("Nothing played matches.")
                                  : qsTr("Nothing played yet. Play something: it shows here a few seconds after you stop.")
                        }
                    }
                }

                // The phrase chosen.
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.margins: Theme.spacingLarge
                    Layout.topMargin: 0
                    spacing: Theme.spacing
                    visible: dialog.shownSummary !== null

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: Theme.titleFontSize
                        font.bold: true
                        color: Theme.text
                        text: dialog.shownSummary === null ? ""
                              : dialog.dayName(dialog.day) + ", " + dialog.timeOf(dialog.shownSummary.start)
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Theme.textDim
                        text: dialog.shownSummary === null ? ""
                              : qsTr("Song: %1  ·  Sound: %2  ·  %3 BPM")
                                    .arg(dialog.shownSummary.song !== "" ? dialog.shownSummary.song : "-")
                                    .arg(dialog.shownSummary.sound !== "" ? dialog.shownSummary.sound : "-")
                                    .arg(Math.round(dialog.shownSummary.tempo))
                    }
                    Label {
                        objectName: "historyChords"
                        Layout.fillWidth: true
                        visible: dialog.shownSummary !== null && dialog.shownSummary.chords !== ""
                        wrapMode: Text.Wrap
                        color: Theme.chord
                        font.bold: true
                        font.family: "Consolas"
                        text: dialog.shownSummary === null ? "" : dialog.shownSummary.chords
                    }

                    // The keys, as a piano roll: low to high, left to right in time; the pedal under it.
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: Theme.wellTop
                        border.color: Theme.wellBorder
                        radius: Theme.radiusSmall
                        Canvas {
                            id: roll
                            objectName: "historyRoll"
                            anchors.fill: parent
                            anchors.margins: 6
                            readonly property var phraseData: dialog.shown
                            onPhraseDataChanged: requestPaint()
                            onWidthChanged: requestPaint()
                            onHeightChanged: requestPaint()
                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.reset()
                                const d = roll.phraseData
                                if (!d || !d.notes || d.notes.length === 0) return
                                const low = d.lowest - 1
                                const high = d.highest + 1
                                const rows = high - low + 1
                                const pedalHeight = 8
                                const area = height - pedalHeight - 4
                                const rowHeight = area / rows
                                const length = Math.max(1, d.length)
                                // The C rows, as guides.
                                ctx.fillStyle = "#1affffff"
                                for (let n = low; n <= high; ++n) {
                                    if (n % 12 === 0) ctx.fillRect(0, area - (n - low + 1) * rowHeight, width, rowHeight)
                                }
                                for (const note of d.notes) {
                                    const x = note.start / length * width
                                    const w = Math.max(2, note.length / length * width)
                                    const y = area - (note.note - low + 1) * rowHeight
                                    ctx.globalAlpha = 0.45 + 0.55 * note.velocity / 127
                                    ctx.fillStyle = Theme.accent
                                    ctx.fillRect(x, y + 0.5, w, Math.max(1, rowHeight - 1))
                                }
                                ctx.globalAlpha = 1
                                ctx.fillStyle = Theme.ledAmber
                                for (const pedal of d.pedals) {
                                    ctx.fillRect(pedal.start / length * width, height - pedalHeight, Math.max(2, pedal.length / length * width), pedalHeight)
                                }
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing
                        StageButton {
                            objectName: "historyPlay"
                            Layout.preferredHeight: Theme.touchTarget
                            tone: "accent"
                            text: dialog.history.playing ? qsTr("Stop") : qsTr("Play it back")
                            tip: qsTr("Plays it through the sound chosen now")
                            onClicked: dialog.history.playing ? dialog.history.stopPlayBack()
                                                              : dialog.history.playBack(dialog.day, dialog.chosen)
                        }
                        StageButton {
                            objectName: "historyExport"
                            Layout.preferredHeight: Theme.touchTarget
                            text: qsTr("Save as MIDI…")
                            tip: qsTr("A MIDI file to open in a DAW or notation app")
                            onClicked: {
                                midiDialog.selectedFile = dialog.history.suggestedMidiFile(dialog.day, dialog.chosen)
                                midiDialog.open()
                            }
                        }
                        Item { Layout.fillWidth: true }
                        StageButton {
                            objectName: "historyRemove"
                            Layout.preferredHeight: Theme.touchTarget
                            tone: "danger"
                            text: qsTr("Remove…")
                            // Asked first (a tap by mistake never loses a phrase); the phrase
                            // shown now is the one asked about, whatever comes in meanwhile.
                            onClicked: {
                                confirmRemove.day = dialog.day
                                confirmRemove.index = dialog.chosen
                                confirmRemove.start = dialog.shownSummary.start
                                confirmRemove.open()
                            }
                        }
                    }
                    Label {
                        id: exported
                        Layout.fillWidth: true
                        visible: text !== ""
                        wrapMode: Text.Wrap
                        color: Theme.textDim
                    }
                }
            }

            // ------------------------------------------------ the gig log
            ListView {
                id: logView
                objectName: "historyGigLog"
                Layout.margins: Theme.spacingLarge
                clip: true
                model: dialog.logList
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    id: line
                    required property var modelData
                    required property int index
                    width: logView.width
                    height: Math.max(30, logText.implicitHeight + 10)
                    color: line.index % 2 ? Theme.listRowOdd : Theme.listRowEven
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: Theme.spacing
                        Rectangle {
                            implicitWidth: 8
                            implicitHeight: 8
                            radius: 4
                            color: line.modelData.level === 2 ? Theme.ledRed : line.modelData.level === 1 ? Theme.ledAmber : Theme.ledBlue
                        }
                        Label {
                            text: dialog.timeOf(line.modelData.time)
                            color: Theme.textDim
                            font.family: "Consolas"
                        }
                        Label {
                            id: logText
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: Theme.text
                            text: line.modelData.text
                        }
                    }
                }
                Label {
                    anchors.centerIn: parent
                    width: parent.width - 20
                    visible: logView.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: Theme.textDim
                    text: qsTr("Nothing logged this day. The songs and sounds you switch to, and any warnings, show here with their times.")
                }
            }
        }

        StageDivider { Layout.fillWidth: true }

        // What is kept, and for how long.
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.spacingLarge
            spacing: Theme.spacing
            CheckBox {
                objectName: "historyRecording"
                Layout.preferredHeight: Theme.touchTarget
                text: qsTr("Keep what I play")
                checked: dialog.history.recording
                onToggled: dialog.history.recording = checked
            }
            Label { text: qsTr("for"); color: Theme.textDim }
            StageComboBox {
                id: keep
                objectName: "historyKeepDays"
                readonly property var choices: [7, 30, 90, 365, 0]
                implicitWidth: 150
                Layout.preferredHeight: Theme.touchTarget
                rowHeight: Theme.touchTarget
                model: keep.choices.map(d => d === 0 ? qsTr("Always") : qsTr("%n day(s)", "", d))
                currentIndex: Math.max(0, keep.choices.indexOf(dialog.history.keepDays))
                onActivated: (i) => dialog.history.keepDays = keep.choices[i]
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: Theme.textDim
                text: qsTr("Only ever on this computer.")
            }
            StageButton {
                objectName: "historyClear"
                Layout.preferredHeight: Theme.touchTarget
                tone: "danger"
                text: qsTr("Clear all…")
                onClicked: confirmClear.open()
            }
            StageButton {
                Layout.preferredHeight: Theme.touchTarget
                text: qsTr("Close")
                onClicked: dialog.close()
            }
        }
    }

    FileDialog {
        id: midiDialog
        title: qsTr("Save as MIDI")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "mid"
        nameFilters: [qsTr("MIDI files (*.mid)")]
        onAccepted: {
            const problem = dialog.history.exportMidi(dialog.day, dialog.chosen, selectedFile)
            exported.text = problem !== "" ? problem : qsTr("Saved: %1").arg(decodeURIComponent(selectedFile.toString().replace(/^file:\/{2,3}/, "")))
        }
    }

    StageDialog {
        id: confirmClear
        objectName: "historyConfirmClear"
        title: qsTr("Clear all history?")
        width: 440
        ColumnLayout {
            width: confirmClear.width
            spacing: Theme.spacing
            Label {
                Layout.fillWidth: true
                Layout.margins: Theme.spacingLarge
                wrapMode: Text.Wrap
                color: Theme.text
                text: qsTr("Everything you played and the whole gig log, every day, is removed. This cannot be undone.")
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: Theme.spacingLarge
                Item { Layout.fillWidth: true }
                StageButton { Layout.preferredHeight: Theme.touchTarget; text: qsTr("Cancel"); onClicked: confirmClear.close() }
                StageButton {
                    objectName: "historyClearConfirmed"
                    Layout.preferredHeight: Theme.touchTarget
                    tone: "danger"
                    text: qsTr("Clear all")
                    onClicked: {
                        dialog.history.clearAll()
                        confirmClear.close()
                    }
                }
            }
        }
    }

    // Removing one phrase, asked first: the one shown when Remove was pressed
    // (by its start too: never the one after it, if the list changed meanwhile).
    StageDialog {
        id: confirmRemove
        objectName: "historyConfirmRemove"
        property string day: ""
        property int index: -1
        property real start: 0
        title: qsTr("Remove this phrase?")
        width: 440
        ColumnLayout {
            width: confirmRemove.width
            spacing: Theme.spacing
            Label {
                Layout.fillWidth: true
                Layout.margins: Theme.spacingLarge
                wrapMode: Text.Wrap
                color: Theme.text
                text: qsTr("The phrase played at %1 is removed from your history. This cannot be undone.")
                          .arg(dialog.timeOf(confirmRemove.start))
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: Theme.spacingLarge
                Item { Layout.fillWidth: true }
                StageButton { Layout.preferredHeight: Theme.touchTarget; text: qsTr("Cancel"); onClicked: confirmRemove.close() }
                StageButton {
                    objectName: "historyRemoveConfirmed"
                    Layout.preferredHeight: Theme.touchTarget
                    tone: "danger"
                    text: qsTr("Remove")
                    onClicked: {
                        if (dialog.history.removePhrase(confirmRemove.day, confirmRemove.index, confirmRemove.start)
                                && confirmRemove.day === dialog.day && dialog.chosen === confirmRemove.index)
                            dialog.chosen = dialog.phraseList.length > 0 ? dialog.phraseList[0].index : -1
                        confirmRemove.close()
                    }
                }
            }
        }
    }
}
