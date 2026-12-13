import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Tape

ApplicationWindow {
    id: win
    width: 1100
    height: 560
    minimumWidth: 640
    minimumHeight: 360
    visible: true
    title: backend.fileName ? backend.fileName + " — Tape" : "Tape"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property color mutedColor: theme.colors.muted || theme.foreground
    readonly property color errorColor: theme.colors.red || "#f7768e"
    // Single-key shortcuts rest while a popup takes the keyboard.
    readonly property bool asking: exportPopup.opened || quitDialog.opened || pauseRule.opened || continueDialog.opened
    readonly property bool keys: !asking && !help.opened
    // While recording, only R (to stop) works.
    readonly property bool edit: keys && !backend.recording
    // Set once the user chose to quit without exporting.
    property bool leaving: false

    // The visible part of the waveform, in output frames; 0 shows it all.
    property real viewStart: 0
    property real viewLength: 0
    readonly property real shownLength: viewLength > 0 ? viewLength : backend.length

    // m:ss, with tenths when asked, in the language's digits.
    function clock(frames, tenths) {
        return backend.rate > 0 ? clockSeconds(frames / backend.rate, tenths) : ""
    }
    function clockSeconds(time, tenths) {
        // Omarchy's format locale for the language (ar uses ar-AE: Western digits), the
        // same one the ruler uses; reading translator.language re-renders on a switch.
        const locale = Qt.locale(translator.language === "" ? "" : Qt.locale().name)
        const total = Math.max(0, time)
        const minutes = Math.floor(total / 60)
        const rest = tenths ? Math.floor((total - minutes * 60) * 10) / 10 : Math.floor(total - minutes * 60)
        const seconds = rest.toLocaleString(locale, 'f', tenths ? 1 : 0)
        return minutes.toLocaleString(locale, 'f', 0) + ":" + (rest < 10 ? locale.zeroDigit : "") + seconds
    }

    function quit() {
        pending = ""
        if (backend.unexported && !leaving)
            quitDialog.open()
        else
            Qt.quit()
    }

    // Opening another file or recording drops the edits, so each asks first
    // like quitting. `pending` says which: "open", "record", or "" to quit.
    property string pending: ""
    function openFile() {
        pending = "open"
        if (backend.unexported)
            quitDialog.open()
        else
            backend.openDialog()
    }
    function record() {
        pending = "record"
        if (backend.unexported && !backend.recording)
            quitDialog.open()
        else
            backend.record()
    }

    function zoom(factor, atX) {
        if (backend.length <= 0)
            return
        const anchor = viewStart + atX / wave.width * shownLength
        const length = Math.max(backend.rate * 0.5, shownLength * factor)
        if (length >= backend.length) {
            viewStart = 0
            viewLength = 0
            return
        }
        viewLength = length
        viewStart = Math.max(0, Math.min(backend.length - length, anchor - atX / wave.width * length))
    }

    onClosing: close => {
        // Closing while recording saves the recording first, and opens it.
        if (backend.recording) {
            close.accepted = false
            backend.record()
        } else if (backend.unexported && !leaving) {
            close.accepted = false
            quitDialog.open()
        }
    }

    // A zoomed-in view follows the playhead.
    Connections {
        target: backend
        function onPositionChanged() {
            if (win.viewLength > 0 && (backend.position < win.viewStart || backend.position > win.viewStart + win.viewLength))
                win.viewStart = Math.max(0, Math.min(backend.length - win.viewLength, backend.position - win.viewLength * 0.1))
        }
        function onChanged() {
            if (win.viewLength > 0 && win.viewLength >= backend.length) {
                win.viewStart = 0
                win.viewLength = 0
            }
            if (backend.canContinue && !continueDialog.opened)
                continueDialog.open()
        }
    }

    Shortcut { sequence: "?"; enabled: !win.asking; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: win.edit; onActivated: win.quit() }
    Shortcut { sequence: "Space"; enabled: win.edit; onActivated: backend.togglePlay() }
    Shortcut { sequence: "J"; enabled: win.edit; onActivated: backend.shuttle(-1) }
    Shortcut { sequence: "K"; enabled: win.edit; onActivated: backend.stop() }
    Shortcut { sequence: "L"; enabled: win.edit; onActivated: backend.shuttle(1) }
    Shortcut { sequence: "Left"; enabled: win.edit; onActivated: backend.move(-1) }
    Shortcut { sequence: "Right"; enabled: win.edit; onActivated: backend.move(1) }
    Shortcut { sequence: "Alt+Left"; enabled: win.edit; onActivated: backend.move(-0.1) }
    Shortcut { sequence: "Alt+Right"; enabled: win.edit; onActivated: backend.move(0.1) }
    Shortcut { sequence: "Shift+Left"; enabled: win.edit; onActivated: backend.extend(-0.1) }
    Shortcut { sequence: "Shift+Right"; enabled: win.edit; onActivated: backend.extend(0.1) }
    Shortcut { sequence: "Ctrl+Left"; enabled: win.edit; onActivated: backend.jump(-1) }
    Shortcut { sequence: "Ctrl+Right"; enabled: win.edit; onActivated: backend.jump(1) }
    Shortcut { sequence: "I"; enabled: win.edit; onActivated: backend.markIn() }
    Shortcut { sequence: "O"; enabled: win.edit; onActivated: backend.markOut() }
    Shortcut { sequence: "Esc"; enabled: win.edit; onActivated: backend.clearSelection() }
    Shortcut { sequence: "X"; enabled: win.edit; onActivated: backend.cut() }
    Shortcut { sequence: "Del"; enabled: win.edit; onActivated: backend.cut() }
    Shortcut { sequence: "T"; enabled: win.edit; onActivated: backend.trim() }
    Shortcut { sequence: "S"; enabled: win.edit; onActivated: backend.silence() }
    Shortcut { sequence: "+"; enabled: win.edit; onActivated: backend.volume(1) }
    Shortcut { sequence: "="; enabled: win.edit; onActivated: backend.volume(1) }
    Shortcut { sequence: "-"; enabled: win.edit; onActivated: backend.volume(-1) }
    Shortcut { sequence: "Ctrl+E"; enabled: win.edit && backend.ready; onActivated: exportPopup.open() }
    Shortcut { sequence: "Ctrl+O"; enabled: win.edit; onActivated: win.openFile() }
    Shortcut { sequence: "Ctrl+Z"; enabled: win.edit; onActivated: backend.undo() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: win.edit; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl++"; enabled: win.edit; onActivated: win.zoom(0.5, wave.width / 2) }
    Shortcut { sequence: "Ctrl+="; enabled: win.edit; onActivated: win.zoom(0.5, wave.width / 2) }
    Shortcut { sequence: "Ctrl+-"; enabled: win.edit; onActivated: win.zoom(2, wave.width / 2) }
    Shortcut { sequence: "F"; enabled: win.edit; onActivated: backend.fade() }
    Shortcut { sequence: "C"; enabled: win.edit; onActivated: backend.toggleClean() }
    Shortcut { sequence: "P"; enabled: win.edit; onActivated: backend.pauses() }
    Shortcut { sequence: "Shift+P"; enabled: win.edit && backend.ready; onActivated: pauseRule.open() }
    Shortcut { sequence: "R"; enabled: win.keys; onActivated: win.record() }

    // Right-to-left languages mirror the window; the waveform itself keeps
    // time running left to right, like a ruler.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 20
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 16

                Label {
                    objectName: "fileName"
                    Layout.fillWidth: true
                    text: backend.fileName || "Tape"
                    // Set, so the mirrored layout turns it to the right; left
                    // to itself it would follow the file name's own direction.
                    horizontalAlignment: Text.AlignLeft
                    font.pixelSize: 18
                    font.bold: true
                    elide: Text.ElideMiddle
                }
                Label {
                    objectName: "activity"
                    visible: text !== ""
                    color: win.mutedColor
                    text: backend.exporting
                          ? qsTr("Exporting… %1%").arg(Math.round(backend.exportProgress * 100).toLocaleString(Qt.locale(), 'f', 0))
                          : backend.hasFile && !backend.ready && backend.error === ""
                            ? qsTr("Reading the file… %1%").arg(Math.round(backend.loadProgress * 100).toLocaleString(Qt.locale(), 'f', 0))
                            : backend.playing ? qsTr("Playing") : ""
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Rectangle {
                    anchors.fill: parent
                    radius: theme.radius
                    color: theme.colors.lighter_background || Qt.lighter(theme.background, theme.light ? 0.97 : 1.25)
                }

                WaveformView {
                    id: wave
                    objectName: "wave"
                    anchors.fill: parent
                    anchors.margins: 8
                    visible: backend.hasFile && backend.error === "" && !backend.recording
                    // Time runs left to right in every language.
                    LayoutMirroring.enabled: false
                    tape: backend
                    viewStart: win.viewStart
                    viewLength: win.viewLength
                    waveColor: theme.accent
                    mutedColor: win.mutedColor
                    selectionColor: Qt.alpha(theme.accent, 0.22)
                    playheadColor: theme.foreground
                    rulerColor: win.mutedColor
                    pauseColor: Qt.alpha(theme.colors.blue, 0.22)

                    // Click to place the playhead, drag to select, scroll to zoom.
                    MouseArea {
                        anchors.fill: parent
                        enabled: backend.ready
                        preventStealing: true
                        property real pressFrame: 0
                        function frameAt(x) {
                            return Math.round(win.viewStart + Math.max(0, Math.min(width, x)) / width * win.shownLength)
                        }
                        onPressed: mouse => {
                            pressFrame = frameAt(mouse.x)
                            backend.clearSelection()
                            backend.seek(pressFrame)
                        }
                        onPositionChanged: mouse => {
                            if (pressed && Math.abs(frameAt(mouse.x) - pressFrame) > win.shownLength / width * 3)
                                backend.select(pressFrame, frameAt(mouse.x))
                        }
                        onWheel: wheel => win.zoom(wheel.angleDelta.y > 0 ? 0.8 : 1.25, wheel.x)
                    }
                }

                // Recording: the time so far and a level meter, in dB from -60.
                ColumnLayout {
                    objectName: "recorder"
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 48, 480)
                    visible: backend.recording
                    spacing: 14

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Recording %1").arg(win.clockSeconds(backend.recordSeconds, false))
                        font.pixelSize: 20
                        font.bold: true
                        font.features: { "tnum": 1 }
                    }
                    Rectangle {
                        objectName: "meter"
                        Layout.fillWidth: true
                        Layout.preferredHeight: 10
                        radius: Math.min(5, theme.radius)
                        color: theme.colors.selection
                        // Time and level run left to right in every language.
                        LayoutMirroring.enabled: false
                        Rectangle {
                            readonly property real db: backend.recordLevel > 0 ? 20 * Math.log10(backend.recordLevel) : -60
                            width: parent.width * Math.max(0, Math.min(1, 1 + db / 60))
                            height: parent.height
                            radius: parent.radius
                            color: db > -1 ? win.errorColor : theme.accent
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        color: win.mutedColor
                        text: qsTr("R stops and opens the recording. It is kept in ~/Music/Tape.")
                        wrapMode: Text.Wrap
                    }
                }

                // The empty state, or what went wrong, said plainly.
                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 48, 560)
                    visible: !wave.visible && !backend.recording
                    spacing: 10

                    Label {
                        objectName: "problem"
                        Layout.fillWidth: true
                        visible: backend.error !== ""
                        text: backend.error
                        color: win.errorColor
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                        font.pixelSize: 16
                    }
                    Label {
                        objectName: "empty"
                        Layout.fillWidth: true
                        text: qsTr("Open a recording with Ctrl+O, or record one with R")
                        color: win.mutedColor
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                        font.pixelSize: 16
                    }
                }
            }

            // The status line.
            RowLayout {
                Layout.fillWidth: true
                spacing: 20

                Label {
                    objectName: "time"
                    visible: backend.ready
                    text: win.clock(backend.position, true) + " / " + win.clock(backend.length, false)
                    font.features: { "tnum": 1 }
                }
                Label {
                    objectName: "selection"
                    visible: backend.hasSelection
                    color: win.mutedColor
                    text: qsTr("Selected %1–%2").arg(win.clock(backend.selStart, true)).arg(win.clock(backend.selEnd, true))
                }
                Label {
                    objectName: "removed"
                    visible: backend.removed > 0
                    color: win.mutedColor
                    text: qsTr("−%1 cut").arg(win.clock(backend.removed, false))
                }
                Label {
                    objectName: "cleanState"
                    visible: backend.ready && backend.clean
                    color: backend.cleanHeard ? theme.accent : win.mutedColor
                    text: backend.cleanHeard ? qsTr("Clean voice")
                                             : qsTr("Cleaning the voice… %1%").arg(Math.round(backend.cleanProgress * 100).toLocaleString(Qt.locale(), 'f', 0))
                }
                Label {
                    objectName: "pauses"
                    visible: backend.ready && (backend.pauseCount > 0 || backend.findingPauses)
                    color: theme.colors.blue
                    text: backend.findingPauses ? qsTr("Finding pauses…") : qsTr("%n pauses marked", "", backend.pauseCount)
                }
                Label {
                    objectName: "message"
                    Layout.fillWidth: true
                    text: backend.message
                    color: backend.messageIsProblem ? win.errorColor : win.mutedColor
                    elide: Text.ElideRight
                }
                Label {
                    text: qsTr("? shortcuts")
                    color: win.mutedColor
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        GridLayout {
            columns: 4
            columnSpacing: 20
            rowSpacing: 6
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Space", action: qsTr("Play or pause (the selection, if any)") },
                    { keys: "J  K  L", action: qsTr("Back, stop, forward; again to go further") },
                    { keys: "←  →", action: qsTr("Move 1 second") },
                    { keys: "Alt+←  →", action: qsTr("Move 0.1 second") },
                    { keys: "Shift+←  →", action: qsTr("Select while moving") },
                    { keys: "Ctrl+←  →", action: qsTr("Previous or next cut or pause") },
                    { keys: "I  O", action: qsTr("Selection starts or ends here") },
                    { keys: "Esc", action: qsTr("Clear the selection") },
                    { keys: "X  Delete", action: qsTr("Cut the selection") },
                    { keys: "T", action: qsTr("Keep only the selection") },
                    { keys: "S", action: qsTr("Silence the selection") },
                    { keys: "+  −", action: qsTr("1 dB louder or quieter") },
                    { keys: "F", action: qsTr("Fade the selection: in if it starts in the first half of the recording, out if in the second") },
                    { keys: "C", action: qsTr("Clean voice on or off: less noise, even loudness") },
                    { keys: "P", action: qsTr("Mark long pauses; again to shorten them") },
                    { keys: "Shift+P", action: qsTr("How long a pause is, and what it shortens to") },
                    { keys: "R", action: qsTr("Record from the microphone; again to stop") },
                    { keys: "Ctrl+Z", action: qsTr("Undo") },
                    { keys: "Ctrl+Shift+Z", action: qsTr("Redo") },
                    { keys: "Ctrl+E", action: qsTr("Export") },
                    { keys: "Ctrl+O", action: qsTr("Open a recording") },
                    { keys: "Ctrl+  +  −", action: qsTr("Zoom in or out") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    Layout.columnSpan: 2
                    spacing: 16

                    Label {
                        Layout.preferredWidth: 104
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label {
                        Layout.preferredWidth: 270
                        text: modelData.action
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }

    // Export: pick a format; the file goes next to the original.
    Popup {
        id: exportPopup
        objectName: "exportPopup"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onOpened: {
            formatList.currentIndex = Math.max(0, backend.formats.indexOf(backend.defaultFormat))
            formatList.forceActiveFocus()
        }

        ColumnLayout {
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                text: qsTr("Export")
                font.pixelSize: 18
                font.bold: true
            }
            ListView {
                id: formatList
                objectName: "formatList"
                Layout.preferredWidth: 360
                Layout.preferredHeight: contentHeight
                interactive: false
                keyNavigationEnabled: true
                model: backend.formats
                keyNavigationWraps: true
                Keys.onReturnPressed: win.exportFormat(backend.formats[currentIndex])
                Keys.onEnterPressed: win.exportFormat(backend.formats[currentIndex])
                delegate: Rectangle {
                    id: row
                    required property int index
                    required property string modelData
                    width: ListView.view.width
                    height: 36
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem ? theme.colors.selection : "transparent"

                    Label {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        verticalAlignment: Text.AlignVCenter
                        text: ({ wav: qsTr("WAV, uncompressed"), flac: qsTr("FLAC, lossless"), mp3: qsTr("MP3"),
                                 opus: qsTr("Opus, small for speech"), m4a: qsTr("M4A (AAC)") })[row.modelData]
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: win.exportFormat(row.modelData)
                    }
                }
            }
            Label {
                Layout.preferredWidth: 360
                wrapMode: Text.Wrap
                color: win.mutedColor
                text: qsTr("Saved next to the original as “%1”. The original is never changed.")
                      .arg(backend.fileName.replace(/\.[^.]*$/, "") + " (edited)." + (backend.formats[formatList.currentIndex] || ""))
            }
        }
    }

    function exportFormat(format) {
        exportPopup.close()
        backend.exportAs(format)
    }

    Dialog {
        id: quitDialog
        objectName: "quitDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: win.pending === "open" ? qsTr("Open another recording without exporting?")
               : win.pending === "record" ? qsTr("Record without exporting?") : qsTr("Quit without exporting?")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                Layout.preferredWidth: 380
                wrapMode: Text.Wrap
                text: qsTr("Your edits to %1 haven't been exported yet.").arg(backend.fileName)
            }
        }

        footer: DialogButtonBox {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            background: null
            Button {
                text: qsTr("Export first")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    quitDialog.close()
                    exportPopup.open()
                }
            }
            Button {
                objectName: "quitAnyway"
                text: win.pending === "open" ? qsTr("Open anyway") : win.pending === "record" ? qsTr("Record anyway") : qsTr("Quit anyway")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    quitDialog.close()
                    if (win.pending === "open") {
                        backend.openDialog()
                    } else if (win.pending === "record") {
                        backend.record()
                    } else {
                        win.leaving = true
                        Qt.quit()
                    }
                }
            }
            Button {
                text: qsTr("Cancel")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: quitDialog.close()
            }
        }
    }

    // Shift+P: how long a pause must be to be marked, and what P shortens it to.
    Dialog {
        id: pauseRule
        objectName: "pauseRule"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Pauses")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onOpened: {
            longer.value = Math.round(backend.pauseLonger * 10)
            target.value = Math.round(backend.pauseTarget * 10)
            longer.forceActiveFocus()
        }
        onAccepted: backend.setPauseRule(longer.value / 10, target.value / 10)

        GridLayout {
            columns: 2
            columnSpacing: 16
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            component Seconds: SpinBox {
                editable: true
                stepSize: 1
                textFromValue: (value, locale) => Number(value / 10).toLocaleString(locale, 'f', 1)
                valueFromText: (text, locale) => Math.round(Number.fromLocaleString(locale, text) * 10)
                Keys.onReturnPressed: pauseRule.accept()
                Keys.onEnterPressed: pauseRule.accept()
            }

            Label { text: qsTr("Mark pauses longer than (s)") }
            Seconds { id: longer; objectName: "pauseLonger"; from: 2; to: 600 }
            Label { text: qsTr("Shorten them to (s)") }
            Seconds { id: target; objectName: "pauseTarget"; from: 0; to: Math.max(0, longer.value - 1) }
        }

        footer: DialogButtonBox {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            background: null
            Button {
                text: qsTr("Mark pauses")
                flat: true
                Material.roundedScale: theme.radius
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Cancel")
                flat: true
                Material.roundedScale: theme.radius
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
    }

    // Edits kept from an earlier session of this same file.
    Dialog {
        id: continueDialog
        objectName: "continueDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        closePolicy: Popup.NoAutoClose
        title: qsTr("Continue where you left off?")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                Layout.preferredWidth: 380
                wrapMode: Text.Wrap
                text: qsTr("Tape kept your earlier edits to %1.").arg(backend.fileName)
            }
        }

        footer: DialogButtonBox {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            background: null
            Button {
                objectName: "continueSaved"
                text: qsTr("Continue")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    continueDialog.close()
                    backend.continueSaved()
                }
            }
            Button {
                text: qsTr("Start over")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    continueDialog.close()
                    backend.discardSaved()
                }
            }
        }
    }
}
