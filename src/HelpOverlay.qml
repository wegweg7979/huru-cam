import QtQuick
import QtQuick.Layouts

// Every key the wall answers to, in one place. ? opens it.
Rectangle {
    id: overlay

    signal dismissed()

    color: Qt.rgba(0, 0, 0, 0.65)

    MouseArea {
        anchors.fill: parent
        onClicked: overlay.dismissed()
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 620)
        height: Math.min(parent.height - 80, 600)
        color: theme.darkBackground
        radius: Math.min(6, theme.radius)
        border.color: theme.muted
        border.width: 1

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 24
            spacing: 9

            Text {
                text: "huru-cam"
                color: theme.accent
                font.family: theme.pixelFontFamily
                font.pixelSize: 22
            }

            Text {
                text: qsTr("version %1").arg(appVersion)
                color: theme.muted
                font.pixelSize: 11
                font.family: theme.fontFamily
            }

            Text {
                text: qsTr("Keyboard")
                color: theme.accent
                font.pixelSize: 17
                font.family: theme.fontFamily
                Layout.topMargin: 6
            }

            Repeater {
                model: [
                    { "keys": "1 – 9", "what": qsTr("one camera, filling the wall") },
                    { "keys": "0 or Esc", "what": qsTr("back to the wall") },
                    { "keys": "Enter", "what": qsTr("solo the highlighted camera") },
                    { "keys": "double click", "what": qsTr("solo the camera under the cursor") },
                    { "keys": "S", "what": qsTr("save a PNG of every live camera") },
                    { "keys": "R", "what": qsTr("reconnect every camera now") },
                    { "keys": "C", "what": qsTr("the camera list — names and RTSP addresses") },
                    { "keys": "F", "what": qsTr("fullscreen, with no header or footer") },
                    { "keys": "?", "what": qsTr("this list") },
                    { "keys": "Q", "what": qsTr("quit") }
                ]

                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 16

                    Text {
                        Layout.preferredWidth: 120
                        text: modelData.keys
                        color: theme.brightForeground
                        font.pixelSize: 13
                        font.family: theme.fontFamily
                    }

                    Text {
                        Layout.fillWidth: true
                        text: modelData.what
                        color: theme.foreground
                        font.pixelSize: 13
                        font.family: theme.fontFamily
                        wrapMode: Text.Wrap
                    }
                }
            }

            Item { Layout.fillHeight: true }

            Text {
                Layout.fillWidth: true
                text: qsTr("Each camera is decoded by its own ffmpeg process over TCP. When a camera "
                           + "disappears the tile says so and reconnects on its own — roughly 2 s, "
                           + "then 4, 8, 16, and every 30 s after that (with a little jitter).")
                color: theme.muted
                font.pixelSize: 11
                font.family: theme.fontFamily
                wrapMode: Text.Wrap
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("Cameras and their addresses: C  ·  %1").arg(
                          configPath.replace(/^\/var\/home\/[^/]+|^\/home\/[^/]+/, "~"))
                color: theme.muted
                font.pixelSize: 11
                font.family: theme.fontFamily
                elide: Text.ElideMiddle
            }
        }
    }
}
