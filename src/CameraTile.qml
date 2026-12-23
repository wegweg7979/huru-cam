import QtQuick
import QtQuick.Controls.Material
import HuruCam 1.0

// One camera: the picture, a name, and the state of the stream. Everything here
// is either live data from CameraStream or a hint for what to do next -- a tile
// with no signal is the normal state of a camera that is rebooting, not an error
// page.
Item {
    id: tile

    property var stream: null
    property int cameraIndex: -1
    property bool current: false
    property bool soloed: false
    property bool fullscreen: false

    signal picked()
    signal soloRequested()

    // Deliberately sharp-ish and black: video against the theme background should
    // read as a window onto the camera, not as a card floating in the app.
    Rectangle {
        id: frame
        anchors.fill: parent
        color: "#000000"
        radius: Math.min(4, theme.radius)
        // A live picture is its own edge; an empty tile needs one to read as a
        // tile at all against the window's own dark background.
        border.width: tile.current && !tile.soloed ? 2 : (tile.live ? 0 : 1)
        border.color: tile.current && !tile.soloed ? theme.accent : theme.muted
    }

    CameraView {
        id: view
        anchors.fill: parent
        anchors.margins: 2
    }

    Connections {
        target: tile.stream
        ignoreUnknownSignals: true

        function onFrameReady(frame) {
            view.setFrame(frame)
        }
    }

    // A reused stream (unchanged across a pane save) already holds its last
    // frame; seed the fresh delegate with it instead of blanking until the
    // next frame arrives.
    Component.onCompleted: {
        if (tile.stream) {
            const frame = tile.stream.lastFrame()
            if (frame && frame.width > 0)
                view.setFrame(frame)
        }
    }

    MouseArea {
        anchors.fill: parent
        preventStealing: true
        hoverEnabled: true
        // A fullscreen wall is for looking at, not pointing at.
        cursorShape: tile.fullscreen ? Qt.BlankCursor : Qt.ArrowCursor
        onClicked: tile.picked()
        onDoubleClicked: tile.soloRequested()
    }

    // Name and live stats, top corners. Only over a picture: over the no-signal
    // pane the name is already the heading.
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 8
        width: nameRow.implicitWidth + 16
        height: 26
        radius: Math.min(3, theme.radius)
        color: Qt.rgba(0, 0, 0, 0.62)
        visible: tile.live

        Row {
            id: nameRow
            anchors.centerIn: parent
            spacing: 7

            Rectangle {
                width: 7
                height: 7
                radius: 3.5
                anchors.verticalCenter: parent.verticalCenter
                color: theme.green

                SequentialAnimation on opacity {
                    running: tile.live
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.35; duration: 900; easing.type: Easing.InOutQuad }
                    NumberAnimation { to: 1.0; duration: 900; easing.type: Easing.InOutQuad }
                }
            }

            Text {
                text: tile.stream ? tile.stream.name : ""
                color: theme.brightForeground
                font.pixelSize: 12
                font.family: theme.fontFamily
            }
        }
    }

    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 8
        width: statsRow.implicitWidth + 14
        height: 26
        radius: Math.min(3, theme.radius)
        color: Qt.rgba(0, 0, 0, 0.62)
        visible: tile.live

        Row {
            id: statsRow
            anchors.centerIn: parent
            spacing: 8

            Text {
                text: tile.stream ? tile.stream.resolution : ""
                color: theme.muted
                font.pixelSize: 11
                font.family: theme.fontFamily
            }
            Text {
                text: tile.stream ? Math.round(tile.stream.fps) + " fps" : ""
                color: theme.muted
                font.pixelSize: 11
                font.family: theme.fontFamily
            }
        }
    }

    // What the tile is doing while there is no picture. One card, one sentence,
    // and the key that changes it.
    Item {
        anchors.fill: parent
        visible: !tile.live

        Column {
            anchors.centerIn: parent
            width: Math.min(parent.width - 48, 420)
            spacing: 10

            Text {
                width: parent.width
                text: tile.stream ? tile.stream.name : qsTr("No camera")
                color: theme.brightForeground
                font.pixelSize: 19
                font.family: theme.fontFamily
                horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight
            }

            Text {
                width: parent.width
                text: tile.stateText
                color: tile.needsUrl ? theme.yellow : theme.accent
                font.pixelSize: 13
                font.family: theme.fontFamily
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }

            Text {
                width: parent.width
                visible: text.length > 0
                text: tile.detailText
                color: theme.muted
                font.pixelSize: 12
                font.family: theme.fontFamily
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }

            Text {
                width: parent.width
                text: tile.needsUrl
                      ? qsTr("Press C to add this camera's RTSP address")
                      : qsTr("R reconnects it now")
                color: theme.muted
                font.pixelSize: 11
                font.family: theme.fontFamily
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }

    readonly property bool live: stream ? stream.live === true : false
    readonly property bool needsUrl: stream ? stream.url.trim().length === 0 : true

    readonly property string stateText: {
        if (!stream)
            return qsTr("no camera")
        const state = stream.state
        if (state === "idle" && needsUrl)
            return qsTr("No stream URL")
        if (state === "idle")
            return qsTr("idle")
        if (state === "connecting")
            return qsTr("Connecting…")
        if (state === "retrying")
            return qsTr("No signal")
        if (state === "stopped")
            return qsTr("Stopped")
        return ""
    }

    readonly property string detailText: {
        if (!stream)
            return ""
        // With no address, the hint below already says what to press; a second
        // sentence saying the same thing is noise.
        if (needsUrl)
            return ""
        return stream.detail
    }
}
