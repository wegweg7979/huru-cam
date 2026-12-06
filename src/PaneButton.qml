import QtQuick

// A small, theme-following button. Material's flat buttons read as plain text in
// this window (their background is the dialog's own colour), and a pane whose
// primary action does not look like a button is a pane people close with Esc.
Rectangle {
    id: button

    property string label
    property bool primary: false

    signal clicked()

    implicitWidth: Math.max(64, labelText.implicitWidth + 28)
    implicitHeight: 34
    radius: Math.min(4, theme.radius)
    color: button.primary
           ? (area.containsMouse ? theme.brightForeground : theme.accent)
           : (area.containsMouse ? theme.selection : "transparent")
    border.width: button.primary ? 0 : 1
    border.color: theme.muted

    Text {
        id: labelText
        anchors.centerIn: parent
        text: button.label
        color: button.primary ? theme.darkerBackground : theme.foreground
        font.pixelSize: 12
        font.family: theme.fontFamily
    }

    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: button.clicked()
    }
}
