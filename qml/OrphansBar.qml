import QtQuick
import MvPlayer.Core

// Above the orphans' cards: Undo, once one was deleted (docs/import-rules.html,
// G11). Its room is there all along, so that no card moves from under the
// pointer when it comes or goes; until then it says what these videos are.
Item {
    id: root

    readonly property bool canUndo: App.undoAvailable
    function buttonCenter() { return undo.buttonCenter() }

    implicitHeight: undo.implicitHeight + 8

    // A video that plays in its card, scrolled up, goes under it, and no
    // click here is for that.
    Rectangle {
        anchors.fill: parent
        color: Theme.bg
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
        }
    }

    Text {
        x: 28 // in line with the cards
        width: parent.width - 2 * x
        anchors.verticalCenter: undo.verticalCenter
        text: "The tracks of these videos are gone from your music folders. Keep a video for good, or delete it."
        color: Theme.textDim
        font.pixelSize: 12
        elide: Text.ElideRight
        opacity: root.canUndo || App.orphanCount === 0 ? 0 : 1
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
    }

    UndoBar {
        id: undo
        x: 28
        y: 8
        width: Math.min(implicitWidth, parent.width - 2 * x)
        lines: 1
        enabled: root.canUndo
        opacity: root.canUndo ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
    }
}
