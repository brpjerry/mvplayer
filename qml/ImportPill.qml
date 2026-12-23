import QtQuick
import MvPlayer.Core

// Import activity indicator in the top bar. Expands to show progress text
// while the library is being scanned or videos are being fetched.
Item {
    id: root

    property bool open: false
    property bool compact: false // no room for the text: it is in the tooltip then
    signal clicked()

    // A change that could not be saved comes first: the panel says more.
    readonly property bool unsaved: App.saveProblem.length > 0
    readonly property bool busy: App.busy || unsaved
    readonly property bool warns: App.importPaused || unsaved
    readonly property string label: unsaved ? "Library not saved" : App.statusText

    // As wide as it is with its text on show, compact or not
    readonly property real fullWidth: busy && label.length > 0 ? text.implicitWidth + 50 : 36

    implicitHeight: 36
    opacity: enabled ? 1 : 0.4
    readonly property real wanted: compact ? 36 : fullWidth // where a change of its width ends
    implicitWidth: wanted
    clip: true

    Behavior on implicitWidth {
        NumberAnimation { duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
    }

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: root.open ? Theme.accentSoft : mouse.containsMouse ? Theme.hover : root.busy ? Theme.raised : "transparent"
        Behavior on color { ColorAnimation { duration: Theme.fast } }
    }

    Spinner {
        x: 10
        anchors.verticalCenter: parent.verticalCenter
        size: 16
        opacity: root.busy && !root.warns ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
    }
    // Waiting out a block by YouTube, or a library that cannot be saved
    Icon {
        x: 8
        anchors.verticalCenter: parent.verticalCenter
        path: root.unsaved ? Icons.info : Icons.pause
        size: 20
        color: Theme.warn
        opacity: root.warns ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
    }
    Icon {
        x: 8
        anchors.verticalCenter: parent.verticalCenter
        path: Icons.download
        size: 20
        color: root.open ? Theme.accent : mouse.containsMouse ? Theme.text : Theme.textDim
        opacity: root.busy ? 0 : 1
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
        Behavior on color { ColorAnimation { duration: Theme.fast } }
    }

    Text {
        id: text
        x: 36
        anchors.verticalCenter: parent.verticalCenter
        text: root.label
        color: root.warns ? Theme.warn : Theme.textDim
        font.pixelSize: 12
        font.features: { "tnum": 1 }
        opacity: root.busy && !root.compact ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: root.clicked()
    }

    Tooltip {
        text: root.compact && root.busy && root.label.length > 0 ? root.label : "Import activity"
        shown: mouse.containsMouse && !root.open
        below: true
    }
}
