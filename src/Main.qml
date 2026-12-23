import QtQuick
import QtQuick.Window
import QtQuick.Controls.Material
import QtQuick.Layouts

// The camera wall. Layout and keys live here; every camera, every frame and every
// reconnect decision lives in C++ (CameraHub / CameraStream).
ApplicationWindow {
    id: window

    width: 1220
    height: 820
    minimumWidth: 640
    minimumHeight: 380
    visible: true
    title: qsTr("huru-cam")
    color: theme.darkerBackground

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius > 0 ? Material.Medium : Material.NotRounded

    property bool helpOpen: false
    property bool camerasOpen: false
    property bool fullscreen: false
    property int soloIndex: -1
    // Nothing is "selected" until the user points at a tile: a border around the
    // first camera on launch would suggest a choice nobody made.
    property int focusIndex: -1
    property string statusLine: ""
    property bool statusIsError: false
    property string clockText: Qt.formatTime(new Date(), "HH:mm:ss")

    // Two cameras side by side would both be wide and short on a laptop screen;
    // stacking them uses 16:9 properly. Three or more need a grid.
    readonly property int columns: cameras.count <= 2 ? 1 : 2

    function setStatus(message, isError) {
        window.statusLine = message
        window.statusIsError = isError === true
        // A success is news, not a fixture: clear it after a while so the
        // footer goes back to showing the key hints instead of saying
        // "saved a snapshot" for the rest of the session. Errors stick
        // around until something else replaces them.
        if (message.length > 0 && isError !== true)
            statusTimer.restart()
        else
            statusTimer.stop()
    }

    function shortPath(path) {
        return String(path).replace(/^\/var\/home\/[^/]+|^\/home\/[^/]+/, "~")
    }

    function solo(index) {
        if (index < 0 || index >= cameras.count)
            return
        window.soloIndex = index
        window.focusIndex = index
        const stream = cameras.stream(index)
        window.setStatus(stream ? stream.name + qsTr(" — Esc returns to the wall") : "", false)
    }

    function showWall() {
        window.soloIndex = -1
        window.setStatus("", false)
    }

    // After the camera list shrinks (a camera deleted in the pane), a solo or
    // focus index past the end would hide every tile (visible: soloIndex < 0
    // || soloIndex === index) and leave a blank wall. Clamp both back.
    function clampSelection() {
        if (window.soloIndex >= cameras.count)
            window.soloIndex = -1
        if (window.focusIndex >= cameras.count)
            window.focusIndex = -1
    }

    function toggleSolo(index) {
        if (window.soloIndex === index)
            window.showWall()
        else
            window.solo(index)
    }

    function snapshot() {
        const paths = cameras.snapshotAll()
        if (!paths || paths.length === 0) {
            // "Had a picture but could not write it" is a different problem
            // from "nothing live to save" -- say which one actually happened.
            window.setStatus(cameras.snapshotError.length > 0
                                 ? cameras.snapshotError
                                 : qsTr("No live picture to save yet"), true)
            return
        }
        const directory = paths[0].substring(0, paths[0].lastIndexOf("/"))
        window.setStatus(paths.length === 1
                         ? qsTr("Saved a snapshot to %1").arg(window.shortPath(directory))
                         : qsTr("Saved %1 snapshots to %2").arg(paths.length).arg(window.shortPath(directory)),
                         false)
    }

    function applyCameras(rows) {
        const saved = cameras.apply(rows)
        window.clampSelection()
        window.setStatus(saved ? qsTr("Cameras saved — reconnecting")
                               : qsTr("Cameras applied for this session only"), !saved)
    }

    function toggleFullscreen() {
        window.fullscreen = !window.fullscreen
        window.visibility = window.fullscreen ? Window.FullScreen : Window.Windowed
    }

    Timer {
        interval: 1000
        repeat: true
        running: window.visible
        onTriggered: window.clockText = Qt.formatTime(new Date(), "HH:mm:ss")
    }

    Timer {
        id: statusTimer
        interval: 8000
        repeat: false
        onTriggered: {
            window.statusLine = ""
            window.statusIsError = false
        }
    }

    // An unreadable config file is known before the window exists (the hub
    // could not emit anything then), so surface it as the opening status.
    Component.onCompleted: {
        if (cameras.configError.length > 0)
            window.setStatus(cameras.configError, true)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Header. Hidden in fullscreen: a wall with chrome is not a wall.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 56
            color: theme.darkBackground
            visible: !window.fullscreen

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 12

                // The wordmark, in the user's own pixel face (theme falls back to
                // the shell font where HuruPixel is not installed).
                Text {
                    text: qsTr("huru-cam")
                    color: theme.accent
                    font.family: theme.pixelFontFamily
                    font.pixelSize: 22
                    Layout.alignment: Qt.AlignVCenter
                }

                Text {
                    text: qsTr("rtsp wall")
                    color: theme.muted
                    font.pixelSize: 11
                    font.family: theme.fontFamily
                    Layout.alignment: Qt.AlignVCenter
                    Layout.topMargin: 2
                    visible: window.width > 760
                }

                Item { Layout.fillWidth: true }

                // Live count. A camera wall's one honest status: how many pictures
                // are actually moving right now.
                Row {
                    spacing: 7
                    Layout.alignment: Qt.AlignVCenter

                    Rectangle {
                        width: 7
                        height: 7
                        radius: 3.5
                        anchors.verticalCenter: parent.verticalCenter
                        color: cameras.liveCount > 0 ? theme.green : theme.muted
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: cameras.liveCount === 0
                              ? qsTr("no signal")
                              : qsTr("%1 of %2 live").arg(cameras.liveCount).arg(cameras.count)
                        color: cameras.liveCount > 0 ? theme.brightForeground : theme.muted
                        font.pixelSize: 12
                        font.family: theme.fontFamily
                    }
                }

                // Cameras
                Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    width: camerasLabel.implicitWidth + 24
                    height: 30
                    radius: Math.min(4, theme.radius)
                    color: camerasArea.containsMouse ? theme.selection : "transparent"
                    border.color: theme.muted
                    border.width: 1

                    Row {
                        id: camerasLabel
                        anchors.centerIn: parent
                        spacing: 7

                        Text {
                            text: qsTr("Cameras")
                            color: theme.foreground
                            font.pixelSize: 12
                            font.family: theme.fontFamily
                        }
                        Text {
                            text: "C"
                            color: theme.muted
                            font.pixelSize: 11
                            font.family: theme.fontFamily
                        }
                    }

                    MouseArea {
                        id: camerasArea
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: window.camerasOpen = true
                    }
                }

                Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    width: 30
                    height: 30
                    radius: Math.min(4, theme.radius)
                    color: helpArea.containsMouse ? theme.selection : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: "?"
                        color: theme.brightForeground
                        font.pixelSize: 15
                        font.family: theme.fontFamily
                    }

                    MouseArea {
                        id: helpArea
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: window.helpOpen = true
                    }
                }
            }
        }

        // The wall.
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            GridLayout {
                anchors.fill: parent
                anchors.margins: 2
                columns: window.soloIndex >= 0 ? 1 : window.columns
                rowSpacing: 2
                columnSpacing: 2

                Repeater {
                    model: cameras

                    delegate: CameraTile {
                        required property int index

                        cameraIndex: index
                        stream: cameras.stream(index)
                        current: window.focusIndex === index
                        soloed: window.soloIndex === index
                        fullscreen: window.fullscreen
                        // Layouts skip invisible items, so the soloed tile simply
                        // takes the whole wall.
                        visible: window.soloIndex < 0 || window.soloIndex === index
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        onPicked: window.focusIndex = index
                        onSoloRequested: window.toggleSolo(index)
                    }
                }
            }
        }

        // Footer: what just happened, and the clock -- a wall that cannot say the
        // time is a wall you cannot date a snapshot by.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 30
            color: theme.darkBackground
            visible: !window.fullscreen

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 12

                Text {
                    Layout.fillWidth: true
                    text: window.statusLine.length > 0
                          ? window.statusLine
                          : (cameras.count === 0
                             ? qsTr("No cameras configured — press C")
                             : qsTr("S snapshot  ·  R reconnect  ·  C cameras  ·  ? keys"))
                    color: window.statusIsError ? theme.red : theme.muted
                    font.pixelSize: 11
                    font.family: theme.fontFamily
                    elide: Text.ElideRight
                }

                Text {
                    text: window.clockText
                    color: theme.muted
                    font.pixelSize: 11
                    font.family: theme.fontFamily
                }
            }
        }
    }

    Shortcut {
        sequence: "Esc"
        autoRepeat: false
        enabled: window.helpOpen
        onActivated: window.helpOpen = false
    }

    Shortcut {
        sequence: "Esc"
        autoRepeat: false
        enabled: window.camerasOpen
        onActivated: window.camerasOpen = false
    }

    Shortcut {
        sequence: "Esc"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: {
            if (window.fullscreen) {
                window.toggleFullscreen()
            } else if (window.soloIndex >= 0) {
                window.showWall()
            }
        }
    }

    Shortcut {
        sequence: "Return"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen && cameras.count > 0
        onActivated: window.toggleSolo(window.focusIndex >= 0 ? window.focusIndex : 0)
    }

    Shortcut {
        sequence: "0"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: window.showWall()
    }

    // One shortcut per camera slot. A single "1-9" sequence cannot tell which key
    // fired, so each key gets its own.
    Shortcut { sequence: "1"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(0) }
    Shortcut { sequence: "2"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(1) }
    Shortcut { sequence: "3"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(2) }
    Shortcut { sequence: "4"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(3) }
    Shortcut { sequence: "5"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(4) }
    Shortcut { sequence: "6"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(5) }
    Shortcut { sequence: "7"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(6) }
    Shortcut { sequence: "8"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(7) }
    Shortcut { sequence: "9"; autoRepeat: false; enabled: !window.helpOpen && !window.camerasOpen; onActivated: window.solo(8) }

    Shortcut {
        sequence: "S"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: window.snapshot()
    }

    Shortcut {
        sequence: "R"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: {
            cameras.restartAll()
            window.setStatus(qsTr("reconnecting every camera…"), false)
        }
    }

    Shortcut {
        sequence: "C"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: window.camerasOpen = true
    }

    Shortcut {
        sequence: "?"
        autoRepeat: false
        enabled: !window.camerasOpen
        onActivated: window.helpOpen = !window.helpOpen
    }

    Shortcut {
        sequence: "F"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: window.toggleFullscreen()
    }

    Shortcut {
        sequence: "Q"
        autoRepeat: false
        enabled: !window.helpOpen && !window.camerasOpen
        onActivated: Qt.quit()
    }

    Shortcut {
        sequences: ["Ctrl+Return"]
        autoRepeat: false
        enabled: window.camerasOpen
        onActivated: camerasPane.save()
    }

    Connections {
        target: cameras

        function onFailed(message) {
            window.setStatus(message, true)
        }

        function onCountChanged() {
            window.clampSelection()
        }
    }

    HelpOverlay {
        anchors.fill: parent
        visible: window.helpOpen
        onDismissed: window.helpOpen = false
    }

    CamerasPane {
        id: camerasPane
        anchors.fill: parent
        visible: window.camerasOpen
        onClosed: window.camerasOpen = false
        onSubmitted: function (rows) { window.applyCameras(rows) }
    }
}
