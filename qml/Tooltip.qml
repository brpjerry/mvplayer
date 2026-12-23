import QtQuick
import QtQuick.Controls.Basic

// Small label that fades in above (or below) its parent after a short hover.
Item {
    id: root

    property string text
    property bool shown: false
    property bool below: false
    property int delay: 500

    anchors.horizontalCenter: parent.horizontalCenter
    y: below ? parent.height + 8 : -height - 8
    // (No wider than the window: a search can be of any length.)
    width: Math.min(label.implicitWidth + 16, bubble.parent === root ? 1e9 : bubble.parent.width - 16)
    height: label.implicitHeight + 10
    z: 1000
    opacity: 0
    visible: opacity > 0

    states: State {
        name: "shown"
        when: root.shown && root.text.length > 0
        PropertyChanges { root.opacity: 1 }
    }
    transitions: [
        Transition {
            to: "shown"
            SequentialAnimation {
                PauseAnimation { duration: root.delay }
                NumberAnimation { property: "opacity"; duration: Theme.fast }
            }
        },
        Transition {
            NumberAnimation { property: "opacity"; duration: Theme.fast }
        }
    ]

    // Drawn in the window's overlay, above everything: a tooltip of the top
    // bar reaches down over the video, which is a later sibling of the bar.
    property point origin: Qt.point(0, 0)
    onShownChanged: if (shown) origin = root.mapToItem(bubble.parent, 0, 0)
    // A click that changes the text (the play mode, mute) changes the width
    // and so the centered position: taken again, not kept from the old text.
    onWidthChanged: if (shown) origin = root.mapToItem(bubble.parent, 0, 0)

    Item {
        id: bubble
        parent: root.Overlay.overlay ? root.Overlay.overlay : root
        // Kept inside the window: one at the right edge was cut off.
        x: parent === root ? root.origin.x : Math.max(8, Math.min(root.origin.x, parent.width - root.width - 8))
        y: root.origin.y
        z: 1000
        width: root.width
        height: root.height
        opacity: root.opacity
        visible: root.opacity > 0 && root.visible

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusSmall
            color: Theme.pressed
        }
        Text {
            id: label
            anchors.centerIn: parent
            width: root.width - 16
            text: root.text
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: Theme.text
            font.pixelSize: 12
        }
    }
}
