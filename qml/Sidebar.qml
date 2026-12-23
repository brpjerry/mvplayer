import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Shapes
import MvPlayer.Core

// Library navigation: fixed entries, then the values of one tag at a time.
// A selector picks which tag is listed and a filter box narrows the list.
// In the review queue and among the orphans the same entries narrow those,
// and the tags listed are those of the videos there.
Rectangle {
    id: root

    signal settingsRequested()
    signal navigated()

    // A library is on show to be narrowed here. Beside the welcome page only
    // Settings does anything.
    property bool browsing: true

    // Where its rows and fields are in the window, for clicks on them (tests):
    // the first row of the list is "row".
    function places() {
        const at = {}
        for (const item of [allRow, recentRow, selector, filter, list.itemAtIndex(0), settingsRow]) {
            if (!item) // (nothing is listed)
                continue
            const p = item.mapToItem(null, item.width / 2, item.height / 2)
            at[item.objectName] = [Math.round(p.x), Math.round(p.y)]
        }
        return at
    }

    color: Theme.surface

    // Which library's rows are listed: the albums in music mode, else the
    // videos. A facet picked stays when the mode changes.
    readonly property var shownModel: App.mode === "music" ? App.albums : App.videos
    readonly property bool music: App.mode === "music"

    // Both libraries take the facet; one that has nothing under it shows
    // everything instead (a video-only artist left the albums at "0 albums"
    // with nothing to click).
    function select(type, value) {
        App.videos.setFacet(type, value)
        App.albums.setFacet(type, value)
        if (value !== "" && App.albums.count === 0)
            App.albums.setFacet("all", "")
        if (value !== "" && App.videos.count === 0)
            App.videos.setFacet("all", "")
        root.navigated()
    }

    // A right click on a row: its videos looked up again by today's rules
    // (H), each kept, sent to review or replaced as they decide. Not in music
    // mode: the rows count albums there, whose cards have a menu of their own.
    function askReimport(item, type, value, count) {
        if (root.music)
            return
        const p = item ? item.mapToItem(root, 0, item.height) : Qt.point(0, fixed.y + fixed.height)
        rowMenu.facetType = type
        rowMenu.facetValue = value
        rowMenu.count = count
        rowMenu.x = Math.min(p.x + 20, root.width - rowMenu.width - 8)
        rowMenu.y = p.y - 4
        rowMenu.open()
    }

    readonly property alias menuOpen: rowMenu.visible
    readonly property alias tagsOpen: menu.visible
    // Closes it, its entry off: it can be clicked until it has faded out.
    function closeMenu() {
        rowMenu.count = 0
        rowMenu.close()
    }
    Popup {
        id: rowMenu
        property string facetType: "all"
        property string facetValue: ""
        property int count: 0
        width: 232
        padding: 6
        // Any press outside closes it and goes no further: nothing under
        // it is activated until it is gone.
        modal: true
        focus: true // Escape closes it only while it has the focus
        dim: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        transformOrigin: Popup.TopLeft
        enter: Transition {
            ParallelAnimation {
                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.normal }
                NumberAnimation { property: "scale"; from: 0.95; to: 1; duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
            }
        }
        exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Theme.fast } }
        background: Rectangle {
            radius: Theme.radius
            color: Theme.raised
            border.width: 1
            border.color: Theme.line
        }
        contentItem: Column {
            Item {
                width: rowMenu.availableWidth
                height: 34
                enabled: App.configured && rowMenu.count > 0
                opacity: enabled ? 1 : 0.4
                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radiusSmall
                    color: Theme.hover
                    opacity: reimportMouse.containsMouse ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: Theme.fast } }
                }
                Icon {
                    x: 10
                    anchors.verticalCenter: parent.verticalCenter
                    path: Icons.refresh
                    size: 16
                    color: Theme.textDim
                }
                Text {
                    x: 34
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Re-import " + rowMenu.count + (rowMenu.count === 1 ? " video" : " videos")
                    color: Theme.text
                    font.pixelSize: 13
                }
                MouseArea {
                    id: reimportMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        App.reimportFacet(rowMenu.facetType, rowMenu.facetValue)
                        rowMenu.close()
                    }
                }
            }
        }
    }

    // The tag whose values are listed. Follows App.sidebarFacet, but only
    // switches in the middle of the cross-fade below.
    // Set once, not bound: as bindings they already held the new value when
    // the change was looked for, so the swap (with the filter cleared and
    // the list scrolled to the top) never ran.
    property string shownKey
    // Likewise the section of the grid whose values are listed. The music
    // library has no sections: its lists are the library's.
    property string shownSection
    readonly property string currentSection: music ? "library" : App.videos.section
    onCurrentSectionChanged: {
        // (Not as the window is made: there is no list to swap yet.)
        if (shownSection !== "" && currentSection !== shownSection)
            swap.restart()
    }
    Component.onCompleted: {
        shownKey = App.sidebarFacet
        shownSection = currentSection
    }
    readonly property var facet: {
        const all = App.facets
        for (let i = 0; i < all.length; ++i) {
            if (all[i].key === shownKey)
                return all[i]
        }
        return all.length > 0 ? all[0] : { key: "", title: "", items: {} }
    }
    readonly property var visibleItems: {
        const q = fold(filter.text.trim())
        const items = facet.items[shownSection] || []
        if (q.length === 0)
            return items
        return items.filter((item) => fold(item.name).indexOf(q) >= 0)
    }
    function fold(s) {
        return s.normalize("NFKC").toLowerCase()
    }

    Connections {
        target: App
        function onAppearanceChanged() {
            if (App.sidebarFacet !== root.shownKey)
                swap.restart()
        }
        // The list is rebuilt whenever a video is imported; stay where we were.
        function onFacetsChanged() {
            const y = list.contentY
            Qt.callLater(() => { list.contentY = Math.max(0, Math.min(y, list.contentHeight - list.height)) })
        }
    }
    SequentialAnimation {
        id: swap
        NumberAnimation { target: listArea; property: "opacity"; to: 0; duration: 90 }
        ScriptAction {
            script: {
                if (root.shownKey !== App.sidebarFacet)
                    filter.clear()
                root.shownKey = App.sidebarFacet
                root.shownSection = root.currentSection
                list.contentY = 0
            }
        }
        ParallelAnimation {
            NumberAnimation { target: listArea; property: "opacity"; to: 1; duration: Theme.normal }
            NumberAnimation { target: listShift; property: "y"; from: 10; to: 0; duration: Theme.slow; easing.type: Easing.OutCubic }
        }
    }

    // Wordmark
    Item {
        id: header
        width: parent.width
        height: 64

        WindowDrag { anchors.fill: parent }

        // The app icon (data/mvplayer.svg) without its tile, in the accent:
        // a play button sending out a ring. The ring, with its stroke, is
        // about 44 of the icon's 64 units tall, and fills the logo's height.
        Item {
            id: logo
            x: 20
            anchors.verticalCenter: parent.verticalCenter
            width: 28
            height: 28
            Shape {
                anchors.centerIn: parent
                anchors.horizontalCenterOffset: -1
                width: 64
                height: 64
                scale: logo.height / 44
                preferredRendererType: Shape.CurveRenderer

                ShapePath {
                    fillColor: "transparent"
                    strokeColor: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.3)
                    strokeWidth: 3
                    joinStyle: ShapePath.RoundJoin
                    PathSvg { path: "M16.33 12v40l35-20z" }
                }
                ShapePath {
                    fillColor: Theme.accent
                    strokeColor: Theme.accent
                    strokeWidth: 2
                    joinStyle: ShapePath.RoundJoin
                    PathSvg { path: "M23.33 24v16l14-8z" }
                }
            }
        }
        Text {
            anchors.left: logo.right
            anchors.leftMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            text: "MV Player"
            color: Theme.text
            font.pixelSize: 16
            font.weight: Font.DemiBold
            font.letterSpacing: -0.2
        }
    }

    Column {
        id: fixed
        anchors.top: header.bottom
        width: parent.width
        enabled: root.browsing

        SidebarItem {
            id: allRow
            objectName: "all"
            label: root.music ? "All Albums" : "All Videos"
            icon: Icons.grid
            count: root.music ? App.albumCount : App.videos.section === "review" ? App.reviewCount : App.videos.section === "orphans" ? App.orphanCount : App.videoCount
            selected: root.shownModel.facetType === "all"
            onClicked: root.select("all", "")
            onRightClicked: root.askReimport(allRow, "all", "", count)
        }
        SidebarItem {
            id: recentRow
            objectName: "recent"
            label: "Recently Added"
            icon: Icons.clock
            selected: root.shownModel.facetType === "recent"
            onClicked: root.select("recent", "")
        }

        Item { width: 1; height: 14 }

        // Tag selector
        Item {
            id: selector
            objectName: "tags"
            width: parent.width
            height: 36
            opacity: enabled ? 1 : 0.4

            Rectangle {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                radius: Theme.radiusSmall
                color: menu.visible || selectorMouse.containsMouse ? Theme.hover : Theme.raised
                Behavior on color { ColorAnimation { duration: Theme.fast } }
            }
            Text {
                x: 24
                anchors.verticalCenter: parent.verticalCenter
                text: {
                    const all = App.facets
                    for (let i = 0; i < all.length; ++i) {
                        if (all[i].key === App.sidebarFacet)
                            return all[i].title
                    }
                    return ""
                }
                color: Theme.text
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            Icon {
                anchors.right: parent.right
                anchors.rightMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                path: Icons.chevronDown
                size: 18
                color: Theme.textDim
                rotation: menu.visible ? 180 : 0
                Behavior on rotation { NumberAnimation { duration: Theme.normal; easing.type: Easing.OutCubic } }
            }
            MouseArea {
                id: selectorMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: menu.visible ? menu.close() : menu.open()
            }

            Popup {
                id: menu
                x: 12
                y: selector.height + 6
                width: selector.width - 24
                padding: 6
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                focus: true // Escape closes it only while it has the focus
                transformOrigin: Popup.Top
                enter: Transition {
                    ParallelAnimation {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.normal }
                        NumberAnimation { property: "scale"; from: 0.95; to: 1; duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
                    }
                }
                exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Theme.fast } }
                background: Rectangle {
                    radius: Theme.radius
                    color: Theme.raised
                    border.width: 1
                    border.color: Theme.line
                }
                contentItem: Column {
                    Repeater {
                        model: App.facets
                        Item {
                            id: option
                            required property var modelData
                            readonly property bool current: App.sidebarFacet === modelData.key
                            width: menu.availableWidth
                            height: 34
                            Rectangle {
                                anchors.fill: parent
                                radius: Theme.radiusSmall
                                color: Theme.hover
                                opacity: optionMouse.containsMouse ? 1 : 0
                                Behavior on opacity { NumberAnimation { duration: Theme.fast } }
                            }
                            Text {
                                x: 12
                                anchors.verticalCenter: parent.verticalCenter
                                text: option.modelData.title
                                color: option.current ? Theme.accentHi : Theme.text
                                font.pixelSize: 13
                                font.weight: option.current ? Font.DemiBold : Font.Normal
                            }
                            Text {
                                anchors.right: parent.right
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                text: (option.modelData.items[root.shownSection] || []).length
                                color: option.current ? Theme.accent : Theme.textFaint
                                font.pixelSize: 11
                                font.features: { "tnum": 1 }
                            }
                            MouseArea {
                                id: optionMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    App.sidebarFacet = option.modelData.key
                                    menu.close()
                                }
                            }
                        }
                    }
                }
            }
        }

        Item { width: 1; height: 8 }

        // Filter for the listed tag values
        Item {
            width: parent.width
            height: 32
            SearchBox {
                id: filter
                objectName: "filter"
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                placeholder: "Filter " + root.facet.title.toLowerCase()
            }
        }

        Item { width: 1; height: 8 }
    }

    Item {
        id: listArea
        anchors.top: fixed.bottom
        anchors.bottom: footer.top
        width: parent.width
        enabled: root.browsing
        clip: true

        ListView {
            id: list
            width: parent.width
            height: parent.height
            transform: Translate { id: listShift }
            model: root.visibleItems
            boundsBehavior: Flickable.StopAtBounds
            bottomMargin: 10

            delegate: SidebarItem {
                id: row
                objectName: "row"
                required property var modelData
                label: modelData.name
                count: modelData.count
                selected: root.shownModel.facetType === root.shownKey && root.shownModel.facetValue === modelData.name
                onClicked: root.select(root.shownKey, modelData.name)
                onRightClicked: root.askReimport(row, root.shownKey, modelData.name, modelData.count)
            }

            KineticWheel {
                id: listWheel
                view: list
                touchpadGain: App.touchpadGain
                wheelStep: App.wheelStep * 0.6
                deceleration: App.flickDeceleration
            }
        }

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 14
            visible: list.count === 0 && filter.text.trim().length > 0
            text: "No match"
            color: Theme.textFaint
            font.pixelSize: 12
        }

        // The scroll bar, in the margin right of the rows' highlight.
        ScrollRail {
            parent: list
            anchors.right: parent.right
            width: 8
            height: list.height
            view: list
            wheel: listWheel
            inset: 2
            thickness: 3
            minLength: 24
            activeOpacity: 0.7
        }
    }

    Item {
        id: footer
        anchors.bottom: parent.bottom
        width: parent.width
        height: 50

        Rectangle { width: parent.width; height: 1; color: Theme.line }
        SidebarItem {
            id: settingsRow
            objectName: "settings"
            anchors.verticalCenter: parent.verticalCenter
            label: "Settings"
            icon: Icons.settings
            onClicked: root.settingsRequested()
        }
    }

    Rectangle {
        anchors.right: parent.right
        width: 1
        height: parent.height
        color: Theme.line
    }
}
