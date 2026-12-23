import QtQuick

// Flat text button; `primary` uses the accent colour.
Item {
    id: root

    property string text
    property string icon
    property bool primary: false
    property bool compact: false // no room for the text: the icon alone
    property string compactIcon: icon // which can be another one then
    // Dimmed, and a click does nothing: as a disabled one, but the pointer
    // is still seen over it, for a tooltip. A click counts from its press on.
    property bool waiting: false
    readonly property bool hovered: mouse.containsMouse
    // As wide as it is with its text on show, compact or not
    readonly property real fullWidth: label.implicitWidth + (icon.length > 0 ? 24 : 0) + 28

    signal clicked()

    implicitWidth: compact ? 36 : fullWidth
    implicitHeight: 34
    opacity: enabled ? (waiting ? 0.6 : 1) : 0.4

    Rectangle {
        anchors.fill: parent
        radius: Theme.radiusSmall
        color: root.primary ? (mouse.pressed ? Theme.accent : mouse.containsMouse ? Theme.accentHi : Theme.accent)
                            : (mouse.containsMouse && !root.waiting ? Theme.pressed : Theme.hover)
        scale: mouse.pressed && !root.waiting ? 0.97 : 1
        Behavior on color { ColorAnimation { duration: Theme.fast } }
        Behavior on scale { NumberAnimation { duration: Theme.fast; easing.type: Easing.OutCubic } }
    }

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 8
        Icon {
            visible: path.length > 0
            anchors.verticalCenter: parent.verticalCenter
            path: root.compact ? root.compactIcon : root.icon
            size: 16
            color: root.primary ? Theme.accentInk : Theme.text
        }
        Text {
            id: label
            visible: !root.compact
            anchors.verticalCenter: parent.verticalCenter
            text: root.text
            color: root.primary ? Theme.accentInk : Theme.text
            font.pixelSize: 13
            font.weight: Font.DemiBold
        }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: root.waiting ? Qt.ArrowCursor : Qt.PointingHandCursor
        property bool counts: false
        onPressed: counts = !root.waiting
        onClicked: if (counts && !root.waiting) root.clicked()
    }
}
