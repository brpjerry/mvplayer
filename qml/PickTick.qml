import QtQuick

// The tick on a card that is picked for a batch edit of tags.
Rectangle {
    property bool shown: false

    width: 24
    height: 24
    radius: 12
    color: Theme.accent
    opacity: shown ? 1 : 0
    scale: shown ? 1 : 0.6
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Theme.fast } }
    Behavior on scale { NumberAnimation { duration: Theme.normal; easing.type: Easing.OutBack } }
    Icon {
        anchors.centerIn: parent
        path: Icons.check
        size: 16
        color: Theme.accentInk
    }
}
