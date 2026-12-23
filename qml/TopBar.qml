import QtQuick
import QtQuick.Controls.Basic
import MvPlayer.Core

// Heading on the left; import activity, sort order and search on the right.
Item {
    id: root

    property bool playerView: false
    property var current: null        // video shown in the player, if any
    property alias searchText: searchField.text
    property alias importPanel: importPanel

    function focusSearch() {
        searchField.focusInput()
    }
    // Where the button of a section (review | orphans) is in the window, for a click on it (tests).
    function sectionCenter(section) {
        const b = sections.itemAt(section === "review" ? 0 : 1)
        return b.visible ? b.mapToItem(null, b.width / 2, b.height / 2) : null
    }
    signal backRequested()
    signal sectionRequested(string section) // library | review | orphans
    signal acceptJudgedRequested() // "Accept all" confirmed (import-rules-judge X4)

    implicitHeight: 64

    // The library on show: the albums in music mode, else the videos.
    readonly property bool music: App.mode === "music"
    readonly property var shownModel: music ? App.albums : App.videos

    // Narrowed to one tag's videos, the heading is the tag.
    readonly property bool tagged: shownModel.facetType !== "all" && shownModel.facetType !== "recent"
    readonly property string browseTitle: {
        const t = shownModel.facetType
        const section = music ? "library" : App.videos.section
        if (section === "review" && !tagged) return "To Review"
        if (section === "orphans" && !tagged) return "Orphaned Videos"
        if (t === "all") return music ? "All Albums" : "All Videos"
        if (t === "recent") return "Recently Added"
        return shownModel.facetValue
    }
    readonly property string browseSubtitle: {
        const n = shownModel.count
        const section = music ? "library" : App.videos.section
        const noun = music ? (n === 1 ? " album" : " albums")
                   : section === "orphans" && tagged ? (n === 1 ? " orphaned video" : " orphaned videos")
                   : (n === 1 ? " video" : " videos") + (section === "review" && tagged ? " to review" : "")
        if (searchField.text.trim().length > 0)
            return n + noun + " matching “" + searchField.text.trim() + "”"
        return n + noun
    }

    WindowDrag { anchors.fill: parent }

    // Where the bar ends and the cards scrolling up to it are cut off
    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.divider
    }

    // Back button, only in the player view
    IconButton {
        id: back
        x: 16
        anchors.verticalCenter: parent.verticalCenter
        icon: Icons.back
        tooltip: "Back to library (Esc)"
        tooltipBelow: true
        opacity: root.playerView ? 1 : 0
        visible: opacity > 0
        onClicked: root.backRequested()
        Behavior on opacity { NumberAnimation { duration: Theme.normal } }
    }

    // The two headings cross-fade and slide as the view changes.
    Item {
        id: headings
        anchors.left: parent.left
        anchors.leftMargin: root.playerView ? 62 : 28
        anchors.right: tools.left
        anchors.rightMargin: 24
        height: parent.height
        clip: true

        Behavior on anchors.leftMargin {
            NumberAnimation { duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
        }

        Column {
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: root.playerView ? -10 : 0
            width: parent.width
            spacing: 2
            opacity: root.playerView ? 0 : 1
            Behavior on opacity { NumberAnimation { duration: Theme.normal } }
            Behavior on anchors.verticalCenterOffset { NumberAnimation { duration: Theme.slow; easing.type: Easing.OutCubic } }

            Text {
                width: parent.width
                text: root.browseTitle
                color: Theme.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                font.letterSpacing: -0.3
                elide: Text.ElideRight
            }
            Text {
                width: parent.width
                text: root.browseSubtitle
                color: Theme.textFaint
                font.pixelSize: 12
                elide: Text.ElideRight
            }
        }

        Column {
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: root.playerView ? 0 : 10
            width: parent.width
            spacing: 3
            opacity: root.playerView ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.normal } }
            Behavior on anchors.verticalCenterOffset { NumberAnimation { duration: Theme.slow; easing.type: Easing.OutCubic } }

            Text {
                width: parent.width
                text: root.current ? root.current.title : ""
                color: Theme.text
                font.pixelSize: 17
                font.weight: Font.DemiBold
                font.letterSpacing: -0.2
                elide: Text.ElideRight
            }
            Row {
                spacing: 8
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: {
                        const v = root.current
                        if (!v) return ""
                        const parts = [v.artist.replace(/; /g, ", ")]
                        if (v.album && v.album !== v.title) parts.push(v.album)
                        if (v.year > 0) parts.push(v.year)
                        return parts.join("  ·  ")
                    }
                    color: Theme.textDim
                    font.pixelSize: 12
                    elide: Text.ElideRight
                    width: Math.min(implicitWidth, headings.width - chips.width - 8)
                }
                Row {
                    id: chips
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 6
                    Repeater {
                        model: {
                            const v = root.current
                            if (!v) return []
                            const list = []
                            if (v.quality) list.push({ text: v.quality, strong: false })
                            if (v.audioSource === "library") list.push({ text: v.audioDetail, strong: true })
                            return list
                        }
                        Rectangle {
                            required property var modelData
                            width: chip.implicitWidth + 12
                            height: 18
                            radius: 4
                            color: modelData.strong ? Theme.accentSoft : Theme.hover
                            Text {
                                id: chip
                                anchors.centerIn: parent
                                text: parent.modelData.text
                                color: parent.modelData.strong ? Theme.accentHi : Theme.textDim
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                                font.letterSpacing: 0.3
                            }
                        }
                    }
                }
            }
        }
    }

    Row {
        id: tools
        anchors.right: parent.right
        anchors.rightMargin: windowControls.visible ? 14 : 24
        anchors.verticalCenter: parent.verticalCenter
        spacing: 8

        // Advice mode: the judge's answer for every card at once (X2), and
        // its confident answers carried out as verdicts, once confirmed (X4).
        readonly property bool adviceTools: !root.music && App.videos.section === "review" && App.judgeMode === "advice" && App.reviewCount > 0
        property var judgePlan: null // {accept, reject} while "Accept all" waits for a yes
        // The question goes with the queue it is about: it stayed up over the
        // albums, and over the library.
        onAdviceToolsChanged: if (!adviceTools) judgePlan = null
        Connections {
            target: App
            function onLibraryClosing() { tools.judgePlan = null }
        }

        // Videos | Music
        ModePill {
            anchors.verticalCenter: parent.verticalCenter
        }

        FlatButton {
            visible: tools.adviceTools && tools.judgePlan === null
            anchors.verticalCenter: parent.verticalCenter
            icon: Icons.review
            text: App.adviceLeft > 0 ? "Reviewing · " + App.adviceLeft + " left" : "Review all"
            enabled: App.adviceLeft === 0
            opacity: enabled ? 1 : 0.6
            onClicked: App.askJudgeAll()
        }
        FlatButton {
            id: acceptAll
            visible: tools.adviceTools && tools.judgePlan === null
            anchors.verticalCenter: parent.verticalCenter
            icon: Icons.check
            text: nothing.running ? "Nothing the judge is sure of" : "Accept all"
            enabled: App.adviceLeft === 0 && !nothing.running
            opacity: enabled ? 1 : 0.6
            onClicked: {
                const plan = App.judgePlan()
                if (plan.accept + plan.reject === 0)
                    nothing.restart()
                else
                    tools.judgePlan = plan
            }
            Timer { id: nothing; interval: 2500 }
        }
        Text {
            visible: tools.judgePlan !== null
            anchors.verticalCenter: parent.verticalCenter
            text: tools.judgePlan === null ? "" : "Accept " + tools.judgePlan.accept + " · reject " + tools.judgePlan.reject + "?"
            color: Theme.text
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }
        FlatButton {
            visible: tools.judgePlan !== null
            anchors.verticalCenter: parent.verticalCenter
            primary: true
            text: "Go"
            onClicked: { tools.judgePlan = null; root.acceptJudgedRequested() }
        }
        FlatButton {
            visible: tools.judgePlan !== null
            anchors.verticalCenter: parent.verticalCenter
            text: "Cancel"
            onClicked: tools.judgePlan = null
        }

        ImportPill {
            id: pill
            anchors.verticalCenter: parent.verticalCenter
            open: importPanel.visible
            onClicked: importPanel.visible ? importPanel.close() : importPanel.open()

            ImportPanel {
                id: importPanel
                x: pill.width - width
                y: pill.height + 10
            }
        }

        // Sections of the grid that wait for a verdict, each with its count:
        // videos that are the song but could not be confirmed as the track's
        // recording, and videos whose tracks were deleted from the music
        // folders (or whose folder was removed). The way to those stays while
        // the last one deleted can be taken back there.
        Repeater {
            id: sections
            model: [
                { section: "review", icon: Icons.review, count: App.reviewCount, what: " to review" },
                { section: "orphans", icon: Icons.musicOff, count: App.orphanCount, what: " whose tracks are gone" }
            ]
            IconButton {
                id: sectionButton
                required property var modelData
                readonly property bool open: App.videos.section === modelData.section
                readonly property bool undoable: modelData.section === "orphans" && App.undoOrphan
                anchors.verticalCenter: parent.verticalCenter
                visible: (modelData.count > 0 || open || undoable) && !root.music
                icon: modelData.icon
                checked: open
                tooltip: open ? "Back to the library" : undoable && modelData.count === 0 ? "The orphaned video you deleted last can be taken back"
                       : modelData.count + (modelData.count === 1 ? " video" : " videos") + modelData.what
                tooltipBelow: true
                onClicked: root.sectionRequested(open ? "library" : modelData.section)

                Rectangle {
                    visible: sectionButton.modelData.count > 0
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.rightMargin: -1
                    anchors.topMargin: 1
                    width: Math.max(16, countLabel.implicitWidth + 8)
                    height: 16
                    radius: 8
                    color: Theme.accent
                    Text {
                        id: countLabel
                        anchors.centerIn: parent
                        text: sectionButton.modelData.count
                        color: Theme.accentInk
                        font.pixelSize: 10
                        font.weight: Font.DemiBold
                    }
                }
            }
        }

        IconButton {
            id: sortButton
            anchors.verticalCenter: parent.verticalCenter
            icon: Icons.sort
            checked: sortMenu.visible
            tooltip: sortMenu.visible ? "" : "Sort order"
            tooltipBelow: true
            enabled: root.shownModel.facetType !== "recent"
            onClicked: sortMenu.visible ? sortMenu.close() : sortMenu.open()

            Popup {
                id: sortMenu
                x: sortButton.width - width
                y: sortButton.height + 10
                width: 210
                padding: 6
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                focus: true // Escape closes it only while it has the focus
                transformOrigin: Popup.TopRight
                enter: Transition {
                    ParallelAnimation {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.normal }
                        NumberAnimation { property: "scale"; from: 0.94; to: 1; duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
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
                        model: root.music ? [
                            { key: "title", label: "Album" },
                            { key: "artist", label: "Artist" },
                            { key: "year", label: "Chronological - Audio" },
                            { key: "modified", label: "Recently modified" }
                        ] : [
                            { key: "title", label: "Title" },
                            { key: "artist", label: "Artist" },
                            { key: "year", label: "Chronological - Audio" },
                            { key: "published", label: "Chronological - Video" },
                            { key: "added", label: "Recently added" }
                        ]
                        Item {
                            id: option
                            required property var modelData
                            readonly property bool current: root.shownModel.sortMode === modelData.key
                            width: sortMenu.availableWidth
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
                                text: option.modelData.label
                                color: option.current ? Theme.accent : Theme.text
                                font.pixelSize: 13
                                font.weight: option.current ? Font.DemiBold : Font.Normal
                            }
                            Icon {
                                anchors.right: parent.right
                                anchors.rightMargin: 10
                                anchors.verticalCenter: parent.verticalCenter
                                visible: option.current
                                path: Icons.check
                                size: 16
                                color: Theme.accent
                            }
                            MouseArea {
                                id: optionMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    root.shownModel.sortMode = option.modelData.key
                                    sortMenu.close()
                                }
                            }
                        }
                    }
                }
            }
        }

        // The direction of the order on show: names A to Z or Z to A, dates
        // newest or oldest first. Picking an order in the menu resets it.
        IconButton {
            id: directionButton
            anchors.verticalCenter: parent.verticalCenter
            // Recently Added is newest first whatever the stored direction.
            readonly property bool recent: root.shownModel.facetType === "recent"
            icon: root.shownModel.sortDescending || recent ? Icons.arrowDown : Icons.arrowUp
            enabled: sortButton.enabled
            tooltipBelow: true
            tooltip: {
                if (recent)
                    return "Newest first"
                const names = root.shownModel.sortMode === "title" || root.shownModel.sortMode === "artist"
                if (names)
                    return root.shownModel.sortDescending ? "Z to A" : "A to Z"
                return root.shownModel.sortDescending ? "Newest first" : "Oldest first"
            }
            onClicked: root.shownModel.sortDescending = !root.shownModel.sortDescending
        }

        SearchBox {
            id: searchField
            anchors.verticalCenter: parent.verticalCenter
            // What the other tools leave of the bar, less 150 px for the
            // heading: a narrow window (the music panel up, the review
            // panel up) squeezed the heading to "To Rev…" and then pushed
            // the tools into the sidebar.
            readonly property real others: {
                let w = 0
                for (const c of tools.children)
                    if (c !== searchField && c.visible && c.width > 0)
                        w += c.width + tools.spacing
                return w
            }
            maxWidth: root.width - others - tools.anchors.rightMargin - headings.anchors.leftMargin - headings.anchors.rightMargin - 150
        }

        WindowControls {
            id: windowControls
            anchors.verticalCenter: parent.verticalCenter
        }
    }
}
