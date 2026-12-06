import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts

// The camera list as an editor. It is a pane over the wall rather than a second
// window: the streams keep running behind it, so saving and looking is one step.
Rectangle {
    id: pane

    color: Qt.rgba(0, 0, 0, 0.62)

    signal closed()
    signal submitted(var rows)

    ListModel { id: draft }

    function openPane() {
        draft.clear()
        const list = cameras.cameraList()
        for (let i = 0; i < list.length; ++i)
            draft.append({ "name": list[i].name, "url": list[i].url, "transport": list[i].transport })
        if (draft.count === 0)
            draft.append({ "name": qsTr("Camera 1"), "url": "", "transport": "tcp" })
    }

    function save() {
        const rows = []
        for (let i = 0; i < draft.count; ++i) {
            const row = draft.get(i)
            rows.push({ "name": row.name, "url": row.url, "transport": row.transport })
        }
        pane.submitted(rows)
        pane.closePane()
    }

    function closePane() {
        pane.closed()
    }

    MouseArea {
        anchors.fill: parent
        onClicked: pane.closePane()
    }

    Rectangle {
        id: dialog
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 860)
        // The dialog is as tall as its list needs (two cameras fit without a
        // scroll) and never taller than the window.
        height: Math.min(parent.height - 80, 232 + draft.count * 86)
        color: theme.darkBackground
        border.color: theme.muted
        border.width: 1
        radius: Math.min(6, theme.radius)

        MouseArea { anchors.fill: parent }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 24
            spacing: 14

            Text {
                text: qsTr("Cameras")
                color: theme.accent
                font.pixelSize: 20
                font.family: theme.fontFamily
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("Paste each camera's RTSP address. TCP is the right transport for Wi-Fi; "
                           + "switch to UDP only if the camera insists on it. A camera left without "
                           + "an address keeps its place on the wall, waiting.")
                color: theme.muted
                font.pixelSize: 12
                font.family: theme.fontFamily
                wrapMode: Text.Wrap
            }

            ListView {
                id: list
                Layout.fillWidth: true
                Layout.fillHeight: true
                model: draft
                clip: true
                spacing: 8

                delegate: Rectangle {
                    required property int index
                    required property string name
                    required property string url
                    required property string transport

                    width: list.width
                    height: 78
                    color: theme.background
                    radius: Math.min(4, theme.radius)
                    border.color: theme.muted
                    border.width: 1

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 10

                        TextField {
                            Layout.preferredWidth: 170
                            Layout.preferredHeight: 44
                            text: name
                            placeholderText: qsTr("Name")
                            selectByMouse: true
                            font.pixelSize: 13
                            // Opening the pane puts the caret in the first name, so
                            // the list can be fixed without reaching for the mouse.
                            focus: pane.visible && index === 0
                            onTextEdited: draft.setProperty(index, "name", text)
                        }

                        TextField {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 44
                            text: url
                            placeholderText: "rtsp://user:password@host:554/stream1"
                            selectByMouse: true
                            font.pixelSize: 13
                            onTextEdited: draft.setProperty(index, "url", text)
                        }

                        // Transport is a two-state button rather than a combo box:
                        // there are exactly two choices, and the current one is the
                        // label.
                        PaneButton {
                            label: transport
                            implicitWidth: 64
                            implicitHeight: 44
                            onClicked: draft.setProperty(index, "transport",
                                                         transport === "tcp" ? "udp" : "tcp")
                        }

                        PaneButton {
                            label: "×"
                            implicitWidth: 44
                            implicitHeight: 44
                            onClicked: draft.remove(index)
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                PaneButton {
                    label: qsTr("Add camera")
                    implicitWidth: 116
                    onClicked: {
                        draft.append({ "name": qsTr("Camera %1").arg(draft.count + 1),
                                       "url": "", "transport": "tcp" })
                        list.positionViewAtEnd()
                    }
                }

                Item { Layout.fillWidth: true }

                Text {
                    Layout.maximumWidth: 240
                    text: configPath.replace(/^\/var\/home\/[^/]+|^\/home\/[^/]+/, "~")
                    color: theme.muted
                    font.pixelSize: 11
                    font.family: theme.fontFamily
                    elide: Text.ElideMiddle
                    Layout.alignment: Qt.AlignVCenter
                }

                PaneButton {
                    label: qsTr("Cancel")
                    implicitWidth: 82
                    onClicked: pane.closePane()
                }

                PaneButton {
                    label: qsTr("Save")
                    primary: true
                    implicitWidth: 74
                    onClicked: pane.save()
                }
            }
        }
    }

    onVisibleChanged: if (visible) openPane()
}
