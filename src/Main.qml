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
    readonly property bool asking: exportPopup.opened || quitDialog.opened
    readonly property bool keys: !asking && !help.opened
    // Set once the user chose to quit without exporting.
    property bool leaving: false

    // The visible part of the waveform, in output frames; 0 shows it all.
    property real viewStart: 0
    property real viewLength: 0
    readonly property real shownLength: viewLength > 0 ? viewLength : backend.length

    // m:ss, with tenths when asked, in the language's digits.
    function clock(frames, tenths) {
        if (backend.rate <= 0)
            return ""
        // Omarchy's format locale for the language (ar uses ar-AE: Western digits), the
        // same one the ruler uses; reading translator.language re-renders on a switch.
        const locale = Qt.locale(translator.language === "" ? "" : Qt.locale().name)
        const total = Math.max(0, frames) / backend.rate
        const minutes = Math.floor(total / 60)
        const rest = tenths ? Math.floor((total - minutes * 60) * 10) / 10 : Math.floor(total - minutes * 60)
        const seconds = rest.toLocaleString(locale, 'f', tenths ? 1 : 0)
        return minutes.toLocaleString(locale, 'f', 0) + ":" + (rest < 10 ? locale.zeroDigit : "") + seconds
    }

    function quit() {
        opening = false
        if (backend.unexported && !leaving)
            quitDialog.open()
        else
            Qt.quit()
    }

    // Opening another file drops the edits, so it asks first like quitting.
    property bool opening: false
    function openFile() {
        opening = true
        if (backend.unexported)
            quitDialog.open()
        else
            backend.openDialog()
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
        if (backend.unexported && !leaving) {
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
        }
    }

    Shortcut { sequence: "?"; enabled: !win.asking; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: win.keys; onActivated: win.quit() }
    Shortcut { sequence: "Space"; enabled: win.keys; onActivated: backend.togglePlay() }
    Shortcut { sequence: "J"; enabled: win.keys; onActivated: backend.shuttle(-1) }
    Shortcut { sequence: "K"; enabled: win.keys; onActivated: backend.stop() }
    Shortcut { sequence: "L"; enabled: win.keys; onActivated: backend.shuttle(1) }
    Shortcut { sequence: "Left"; enabled: win.keys; onActivated: backend.move(-1) }
    Shortcut { sequence: "Right"; enabled: win.keys; onActivated: backend.move(1) }
    Shortcut { sequence: "Alt+Left"; enabled: win.keys; onActivated: backend.move(-0.1) }
    Shortcut { sequence: "Alt+Right"; enabled: win.keys; onActivated: backend.move(0.1) }
    Shortcut { sequence: "Shift+Left"; enabled: win.keys; onActivated: backend.extend(-0.1) }
    Shortcut { sequence: "Shift+Right"; enabled: win.keys; onActivated: backend.extend(0.1) }
    Shortcut { sequence: "Ctrl+Left"; enabled: win.keys; onActivated: backend.jump(-1) }
    Shortcut { sequence: "Ctrl+Right"; enabled: win.keys; onActivated: backend.jump(1) }
    Shortcut { sequence: "I"; enabled: win.keys; onActivated: backend.markIn() }
    Shortcut { sequence: "O"; enabled: win.keys; onActivated: backend.markOut() }
    Shortcut { sequence: "Esc"; enabled: win.keys; onActivated: backend.clearSelection() }
    Shortcut { sequence: "X"; enabled: win.keys; onActivated: backend.cut() }
    Shortcut { sequence: "Del"; enabled: win.keys; onActivated: backend.cut() }
    Shortcut { sequence: "T"; enabled: win.keys; onActivated: backend.trim() }
    Shortcut { sequence: "S"; enabled: win.keys; onActivated: backend.silence() }
    Shortcut { sequence: "+"; enabled: win.keys; onActivated: backend.volume(1) }
    Shortcut { sequence: "="; enabled: win.keys; onActivated: backend.volume(1) }
    Shortcut { sequence: "-"; enabled: win.keys; onActivated: backend.volume(-1) }
    Shortcut { sequence: "Ctrl+E"; enabled: win.keys && backend.ready; onActivated: exportPopup.open() }
    Shortcut { sequence: "Ctrl+O"; enabled: win.keys; onActivated: win.openFile() }
    Shortcut { sequence: "Ctrl+Z"; enabled: win.keys; onActivated: backend.undo() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: win.keys; onActivated: backend.redo() }
    Shortcut { sequence: "Ctrl++"; enabled: win.keys; onActivated: win.zoom(0.5, wave.width / 2) }
    Shortcut { sequence: "Ctrl+="; enabled: win.keys; onActivated: win.zoom(0.5, wave.width / 2) }
    Shortcut { sequence: "Ctrl+-"; enabled: win.keys; onActivated: win.zoom(2, wave.width / 2) }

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
                    visible: backend.hasFile && backend.error === ""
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

                // The empty state, or what went wrong, said plainly.
                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 48, 560)
                    visible: !wave.visible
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
                        text: qsTr("Open a recording with Ctrl+O")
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
                    objectName: "message"
                    Layout.fillWidth: true
                    text: backend.message
                    color: win.mutedColor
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
                    { keys: "Ctrl+←  →", action: qsTr("Previous or next cut") },
                    { keys: "I  O", action: qsTr("Selection starts or ends here") },
                    { keys: "Esc", action: qsTr("Clear the selection") },
                    { keys: "X  Delete", action: qsTr("Cut the selection") },
                    { keys: "T", action: qsTr("Keep only the selection") },
                    { keys: "S", action: qsTr("Silence the selection") },
                    { keys: "+  −", action: qsTr("1 dB louder or quieter") },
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
        title: win.opening ? qsTr("Open another recording without exporting?") : qsTr("Quit without exporting?")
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
                text: win.opening ? qsTr("Open anyway") : qsTr("Quit anyway")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    quitDialog.close()
                    if (win.opening) {
                        backend.openDialog()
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
}
