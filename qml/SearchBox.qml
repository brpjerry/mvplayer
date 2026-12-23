import QtQuick

// Search box. Grows a little while focused; Escape clears and releases focus.
Item {
    id: root

    property alias text: input.text
    property string placeholder: "Search titles, artists, albums, tags"
    readonly property bool active: input.activeFocus
    // The room there is for it. It takes no less than minWidth: with no
    // room at all (a narrow window with a panel up) it folds to its icon
    // until it is focused.
    property real maxWidth: 1e9
    readonly property real minWidth: active ? 140 : 36
    readonly property bool folded: width < 80

    function focusInput() {
        input.forceActiveFocus()
        input.selectAll()
    }
    function clear() {
        input.text = ""
    }

    // Where a change of its width ends
    readonly property real wanted: Math.max(minWidth, Math.min(active || input.text.trim().length > 0 ? 320 : 240, maxWidth))
    implicitWidth: wanted
    implicitHeight: 36
    opacity: enabled ? 1 : 0.4

    Behavior on implicitWidth {
        NumberAnimation { duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
    }

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: root.active ? Theme.hover : hover.hovered ? Theme.hover : Theme.raised
        border.width: 1
        border.color: root.active ? Theme.accent : "transparent"

        Behavior on color { ColorAnimation { duration: Theme.fast } }
        Behavior on border.color { ColorAnimation { duration: Theme.normal } }
    }

    HoverHandler { id: hover; cursorShape: Qt.IBeamCursor }
    TapHandler { onTapped: input.forceActiveFocus() }

    Icon {
        id: glass
        x: 12
        anchors.verticalCenter: parent.verticalCenter
        path: Icons.search
        size: 17
        // (Folded over a search, it says that there is one.)
        color: root.active || (root.folded && input.text.trim().length > 0) ? Theme.accent : Theme.textFaint
        Behavior on color { ColorAnimation { duration: Theme.normal } }
    }

    TextInput {
        id: input
        // A press in here leaves it the keyboard (see FocusRelease in
        // main.cpp): the box would fold, and its ✕ go, from under the pointer.
        readonly property Item focusArea: root
        anchors.left: glass.right
        anchors.leftMargin: 8
        anchors.right: clearButton.left
        anchors.rightMargin: 2
        anchors.verticalCenter: parent.verticalCenter
        color: Theme.text
        selectionColor: Theme.accent
        selectedTextColor: Theme.accentInk
        font.pixelSize: 13
        clip: true
        opacity: root.folded ? 0 : 1
        selectByMouse: true
        Keys.onEscapePressed: {
            if (text.length > 0)
                text = ""
            else
                focus = false
        }

        Text {
            anchors.verticalCenter: parent.verticalCenter
            visible: input.text.trim().length === 0 && root.width >= 120
            text: root.placeholder
            color: Theme.textFaint
            font.pixelSize: 13
            elide: Text.ElideRight
            width: parent.width
        }
    }

    IconButton {
        id: clearButton
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        size: 28
        iconSize: 15
        icon: Icons.close
        opacity: input.text.trim().length > 0 && !root.folded ? 1 : 0
        visible: opacity > 0
        onClicked: {
            input.text = ""
            input.forceActiveFocus()
        }
        Behavior on opacity { NumberAnimation { duration: Theme.fast } }
    }

    Tooltip {
        text: input.text.trim().length > 0 ? "Search: " + input.text.trim() : "Search"
        shown: root.folded && hover.hovered && !root.active
        below: true
    }
}
