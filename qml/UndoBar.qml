import QtQuick
import MvPlayer.Core

// The last verdict, or orphan deleted, which can be taken back
// (docs/import-rules.html, G10 and G11): the button, and what it takes back.
// In the review panel and above the orphans.
Rectangle {
    id: root

    property int lines: 2 // as many as the name may take

    implicitWidth: button.implicitWidth + row.spacing + label.implicitWidth + 24
    implicitHeight: row.implicitHeight + 8
    radius: Theme.radiusSmall
    color: Theme.raised

    // What it names stays while the bar goes away.
    readonly property string last: App.undoLabel
    property string named
    onLastChanged: if (last.length > 0) named = last
    Component.onCompleted: named = last

    readonly property alias text: label.text

    // Where the button is in the window, for a click on it (tests).
    function buttonCenter() { return button.mapToItem(null, button.width / 2, button.height / 2) }

    Row {
        id: row
        x: 6
        y: 4
        width: parent.width - 12
        spacing: 8
        FlatButton {
            id: button
            anchors.verticalCenter: parent.verticalCenter
            icon: Icons.undo
            text: "Undo"
            onClicked: App.undoVerdict()
        }
        Text {
            id: label
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - button.width - parent.spacing
            text: root.named
            textFormat: Text.PlainText // (a title can look like markup)
            color: Theme.textDim
            font.pixelSize: 12
            wrapMode: root.lines > 1 ? Text.Wrap : Text.NoWrap
            maximumLineCount: root.lines
            elide: Text.ElideRight
        }
    }
}
