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
    readonly property alias menuOpen: sortMenu.visible
    // Where the button of a section (review | orphans) is in the window, for a click on it (tests).
    function sectionCenter(section) {
        const b = sections.itemAt(section === "review" ? 0 : 1)
        return b.visible ? b.mapToItem(null, b.width / 2, b.height / 2) : null
    }
    // Where everything in the bar is in the window, for the tests: the bar
    // itself, the heading, the tools on show from left to right and the rows
    // of the open menu, each by its objectName.
    function places() {
        tools.forceLayout() // (a row puts its items in their places only with the next frame)
        const at = (item) => {
            const p = item.mapToItem(null, 0, 0)
            return { name: item.objectName, text: item.text || "", x: p.x, y: p.y, width: item.width, height: item.height }
        }
        const shown = (item) => item.visible && item.width > 0 && item.objectName.length > 0
        return { bar: at(root), heading: headings.visible ? at(headings) : null, title: root.browseTitle,
                 back: back.visible ? at(back) : null, tools: tools.children.filter(shown).map(at),
                 menu: sortMenu.opened ? menuRows.children.filter(shown).map(at) : [] }
    }
    signal backRequested()
    signal sectionRequested(string section) // library | review | orphans
    signal acceptJudgedRequested() // "Accept all" confirmed (import-rules-judge X4)

    // The bar's width once the panels beside it have slid in or out: it is
    // laid out for the end of a slide that takes its room at once.
    property real room: width
    // The window's own buttons at the bar's end (a test shows them elsewhere).
    property bool windowButtons: WindowFrame.custom

    implicitHeight: 64

    // A library is on show. Beside the welcome page there is nothing to sort,
    // to search or to switch to, and the tools for that are off.
    property bool browsing: true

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

    // ---- Room -------------------------------------------------------------
    // With the review or the music panel up in the smallest window the bar is
    // 392 px wide. The search box gives way first, down to its icon. Tools
    // that still do not fit beside the heading then give way in this order,
    // as far as they have to and no further:
    //   close      they move together
    //   status     the import's progress shows as its spinner alone
    //   labels     the judge's buttons (and Cancel) show their icons alone
    //   direction  goes into the sort menu
    //   title      the heading goes
    //   advice     the judge's buttons go into the sort menu
    //   sections   the ways to review and to the orphans go there too
    //   others     what is being asked, or typed in the search box, stands
    //              alone until that is done
    // spare is what is left for the search box to grow by.
    readonly property int headingX: playerView ? 62 : 28
    readonly property var folded: {
        const asking = tools.judgePlan !== null
        const advice = tools.adviceTools && !asking
        const typing = searchField.active
        const ways = sectionList.filter(sectionWanted).length
        const button = sortButton.width
        const edge = back.visible ? 56 : 12 // as far left as a tool may come (Back takes a moment to fade)
        // What the heading is to have: its title's width, within reason. It
        // makes room for what is typed.
        const heading = typing ? 0 : playerView ? 150 : Math.min(150, Math.max(90, title.implicitWidth))
        const controls = windowButtons ? [windowControls.width] : []
        const asked = asking ? [question.implicitWidth, go.fullWidth, cancel.fullWidth] : []
        const judge = advice ? [reviewAll.fullWidth, acceptAll.fullWidth] : []
        const row = [modePill.width, ...asked, ...judge, pill.fullWidth, ...Array(ways).fill(button), button, button, searchField.minWidth, ...controls]
        const sum = (widths, gap) => widths.reduce((all, w) => all + w, 0) + gap * (widths.length - 1)

        const out = { }
        const bar = Math.min(width, room)
        let left = bar - sum(row, 8) - (windowButtons ? 14 : 24) - (heading > 0 ? headingX + heading + 24 : edge)
        const give = (name, gain) => {
            if (left < 0 && gain > 0) {
                out[name] = true
                left += gain
            }
        }
        give("close", 4 * (row.length - 1) + (windowButtons ? 6 : 12) + (heading > 0 ? 12 : 0))
        give("status", pill.fullWidth - button)
        give("labels", asking ? cancel.fullWidth - button : advice ? sum(judge, 0) - 2 * button : 0)
        give("direction", button + 4)
        give("title", heading > 0 ? headingX + heading + 12 - edge : 0)
        give("advice", advice ? 2 * (button + 4) : 0)
        give("sections", ways * (button + 4))
        if (left < 0 && (asking || typing)) {
            out.others = true
            const alone = typing ? [searchField.minWidth] : [question.implicitWidth, go.fullWidth, button]
            left = bar - sum([...alone, ...controls], 4) - (windowButtons ? 8 : 12) - edge
            out.title = heading === 0 || left < headingX + heading + 12 - edge
            // (With counts of many digits the question takes a second line.)
            if (left < 0 && !typing)
                out.question = question.implicitWidth + left
        }
        // (The search box leaves the heading 150 px while it can.)
        out.spare = Math.max(0, left - (out.title ? 0 : heading > 0 ? 150 - heading : 0))
        return out
    }
    // Room that nothing is after: what the panels still have to slide over,
    // and what the search box leaves. As long as there is some, the import's
    // progress and the search box take their time to get narrower; without
    // any, they would be over what has come back beside them.
    readonly property real loose: Math.max(0, width - room) + Math.max(0, searchField.maxWidth - searchField.wanted)

    // ---- The sections that wait for a verdict ------------------------------
    // Each with its count: videos that are the song but could not be confirmed
    // as the track's recording, and videos whose tracks were deleted from the
    // music folders (or whose folder was removed). The way to one stays while
    // the last verdict (the last one deleted) can be taken back there.
    readonly property var sectionList: [
        { section: "review", title: "To Review", icon: Icons.review, count: App.reviewCount, what: " to review",
          undo: "Your last verdict can be taken back" },
        { section: "orphans", title: "Orphaned Videos", icon: Icons.musicOff, count: App.orphanCount, what: " whose tracks are gone",
          undo: "The orphaned video you deleted last can be taken back" }
    ]
    function sectionWanted(s) {
        return !music && (s.count > 0 || App.videos.section === s.section || (App.undoAvailable && App.undoOrphan === (s.section === "orphans")))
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
        anchors.leftMargin: root.headingX
        anchors.right: tools.left
        anchors.rightMargin: root.folded.close ? 12 : 24
        visible: !root.folded.title && width >= 90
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
                id: title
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
        anchors.rightMargin: root.windowButtons ? (root.folded.close ? 8 : 14) : (root.folded.close ? 12 : 24)
        anchors.verticalCenter: parent.verticalCenter
        spacing: root.folded.close ? 4 : 8

        // Advice mode: the judge's answer for every card at once (X2), and
        // its confident answers carried out as verdicts, once confirmed (X4).
        readonly property bool adviceTools: !root.music && App.videos.section === "review" && App.judgeMode === "advice" && App.reviewCount > 0
        property var judgePlan: null // {accept, reject} while "Accept all" waits for a yes
        readonly property bool asks: judgePlan !== null && !(root.folded.others && searchField.active)
        // The question goes with the queue it is about: it stayed up over the
        // albums, and over the library.
        onAdviceToolsChanged: if (!adviceTools) judgePlan = null
        Connections {
            target: App
            function onLibraryClosing() {
                tools.judgePlan = null
                nothing.stop() // said of the old queue
                sortMenu.close()
            }
        }
        function canAccept() {
            const plan = App.judgePlan()
            return plan.accept + plan.reject > 0
        }
        function acceptJudged() {
            const plan = App.judgePlan()
            if (plan.accept + plan.reject === 0) {
                nothing.restart()
            } else {
                tools.judgePlan = plan
                asked.restart()
            }
        }
        Timer { id: nothing; interval: 2500 }
        // Other buttons come up where "Accept all" was, Go or Cancel too: for
        // the second click of a double one they wait for a moment.
        Timer { id: asked; interval: 500 }

        // Videos | Music
        ModePill {
            id: modePill
            objectName: "mode"
            visible: !root.folded.others
            enabled: root.browsing
            anchors.verticalCenter: parent.verticalCenter
        }

        // (Without its text the first one would look like the way to review.)
        FlatButton {
            id: reviewAll
            objectName: "review-all"
            visible: tools.adviceTools && tools.judgePlan === null && !root.folded.advice && !root.folded.others
            anchors.verticalCenter: parent.verticalCenter
            compact: root.folded.labels === true
            icon: Icons.review
            compactIcon: Icons.judge
            text: App.adviceLeft > 0 ? "Reviewing · " + App.adviceLeft + " left" : "Review all"
            waiting: App.adviceLeft > 0
            onClicked: App.askJudgeAll()
            Tooltip { text: reviewAll.text; shown: reviewAll.compact && reviewAll.hovered; below: true }
        }
        FlatButton {
            id: acceptAll
            objectName: "accept-all"
            visible: reviewAll.visible
            anchors.verticalCenter: parent.verticalCenter
            compact: root.folded.labels === true
            icon: Icons.check
            text: nothing.running ? "Nothing the judge is sure of" : "Accept all"
            waiting: App.adviceLeft > 0 || nothing.running
            onClicked: tools.acceptJudged()
            // (That there is nothing to accept is said at once.)
            Tooltip { text: acceptAll.text; shown: acceptAll.compact && (acceptAll.hovered || nothing.running); delay: nothing.running ? 0 : 500; below: true }
        }
        Text {
            id: question
            objectName: "question"
            visible: tools.asks
            anchors.verticalCenter: parent.verticalCenter
            leftPadding: 4
            rightPadding: 4
            width: root.folded.question || implicitWidth
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignRight
            text: tools.judgePlan === null ? "" : "Accept\u00a0" + tools.judgePlan.accept + "\u00a0· reject\u00a0" + tools.judgePlan.reject + "?"
            color: Theme.text
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }
        FlatButton {
            id: go
            objectName: "go"
            visible: tools.asks
            anchors.verticalCenter: parent.verticalCenter
            primary: true
            text: "Go"
            waiting: asked.running
            onClicked: {
                tools.judgePlan = null
                root.acceptJudgedRequested()
            }
        }
        FlatButton {
            id: cancel
            objectName: "cancel"
            visible: tools.asks
            anchors.verticalCenter: parent.verticalCenter
            compact: root.folded.labels === true
            compactIcon: Icons.close
            text: "Cancel"
            waiting: asked.running
            onClicked: tools.judgePlan = null
            Tooltip { text: cancel.text; shown: cancel.compact && cancel.hovered; below: true }
        }

        ImportPill {
            id: pill
            objectName: "imports"
            visible: !root.folded.others
            compact: root.folded.status === true
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, wanted + root.loose)
            open: importPanel.visible
            // (Without any music there is nothing to import, but something
            // may still be under way, or to be told.)
            enabled: App.configured || busy || open
            onClicked: importPanel.visible ? importPanel.close() : importPanel.open()

            ImportPanel {
                id: importPanel
                x: pill.width - width
                y: pill.height + 10
            }
        }

        Repeater {
            id: sections
            model: root.sectionList
            IconButton {
                id: sectionButton
                required property var modelData
                readonly property bool open: App.videos.section === modelData.section
                objectName: modelData.section
                anchors.verticalCenter: parent.verticalCenter
                visible: root.sectionWanted(modelData) && !root.folded.sections && !root.folded.others
                enabled: root.browsing
                icon: modelData.icon
                checked: open
                tooltip: open ? "Back to the library" : modelData.count === 0 ? modelData.undo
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
            objectName: "sort"
            visible: !root.folded.others
            anchors.verticalCenter: parent.verticalCenter
            // Recently Added has an order of its own.
            readonly property bool sortable: root.shownModel.facetType !== "recent"
            // Other tools have gone into the menu.
            readonly property bool more: root.folded.advice === true || root.folded.sections === true
            icon: more ? Icons.more : Icons.sort
            checked: sortMenu.visible
            tooltip: sortMenu.visible ? "" : more ? "More" : "Sort order"
            tooltipBelow: true
            enabled: root.browsing && (sortable || more)
            onClicked: sortMenu.visible ? sortMenu.close() : sortMenu.open()

            Popup {
                id: sortMenu
                x: sortButton.width - width
                y: sortButton.height + 10
                width: sortButton.more ? 250 : 210
                padding: 6
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                focus: true // Escape closes it only while it has the focus
                onAboutToShow: picked.stop() // opened again at once: its rows are there to be clicked
                transformOrigin: Popup.TopRight
                enter: Transition {
                    ParallelAnimation {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.normal }
                        NumberAnimation { property: "scale"; from: 0.94; to: 1; duration: Theme.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: Theme.emphasized }
                    }
                }
                exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Theme.fast } }
                // Closed by a pick, before that changes the menu's rows or
                // its place.
                function done() {
                    const at = sortButton.mapToItem(spent.parent, x, y)
                    spent.x = at.x
                    spent.y = at.y
                    spent.width = width
                    spent.height = height
                    picked.restart()
                    close()
                }
                background: Rectangle {
                    radius: Theme.radius
                    color: Theme.raised
                    border.width: 1
                    border.color: Theme.line
                }
                contentItem: Column {
                    id: menuRows
                    MenuRow {
                        objectName: "review-all"
                        visible: root.folded.advice === true
                        enabled: !reviewAll.waiting
                        text: reviewAll.text
                        icon: Icons.judge
                        onPicked: { sortMenu.done(); App.askJudgeAll() }
                    }
                    MenuRow {
                        objectName: "accept-all"
                        visible: root.folded.advice === true
                        enabled: !acceptAll.waiting
                        text: acceptAll.text
                        icon: acceptAll.icon
                        // (With nothing to accept, the row says so.)
                        onPicked: { if (tools.canAccept()) sortMenu.done(); tools.acceptJudged() }
                    }
                    Repeater {
                        model: root.folded.sections ? root.sectionList : []
                        MenuRow {
                            required property var modelData
                            readonly property bool open: App.videos.section === modelData.section
                            objectName: modelData.section
                            visible: root.sectionWanted(modelData)
                            text: open ? "Back to the library" : modelData.title
                            note: open || modelData.count === 0 ? "" : modelData.count
                            icon: modelData.icon
                            onPicked: { sortMenu.done(); root.sectionRequested(open ? "library" : modelData.section) }
                        }
                    }
                    MenuLine { visible: sortButton.more }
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
                        MenuRow {
                            required property var modelData
                            objectName: "sort-" + modelData.key
                            enabled: sortButton.sortable
                            current: sortButton.sortable && root.shownModel.sortMode === modelData.key
                            text: modelData.label
                            icon: current ? Icons.check : ""
                            onPicked: { sortMenu.done(); root.shownModel.sortMode = modelData.key }
                        }
                    }
                    MenuLine { visible: root.folded.direction === true }
                    MenuRow {
                        objectName: "direction"
                        visible: root.folded.direction === true
                        enabled: directionButton.enabled
                        text: directionButton.tooltip
                        icon: directionButton.icon
                        onPicked: directionButton.clicked()
                    }
                }
            }
        }

        // The direction of the order on show: names A to Z or Z to A, dates
        // newest or oldest first. Picking an order in the menu resets it.
        IconButton {
            id: directionButton
            objectName: "direction"
            visible: !root.folded.direction && !root.folded.others
            anchors.verticalCenter: parent.verticalCenter
            // Recently Added is newest first whatever the stored direction.
            readonly property bool recent: root.shownModel.facetType === "recent"
            icon: root.shownModel.sortDescending || recent ? Icons.arrowDown : Icons.arrowUp
            enabled: root.browsing && sortButton.sortable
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
            objectName: "search"
            visible: !root.folded.others || active
            enabled: root.browsing
            anchors.verticalCenter: parent.verticalCenter
            maxWidth: minWidth + root.folded.spare
            width: Math.min(implicitWidth, wanted + root.loose - Math.max(0, pill.width - pill.wanted))
        }

        WindowControls {
            id: windowControls
            objectName: "window"
            visible: root.windowButtons
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    // While Go and Cancel wait, so do the tools beside them. (Over them all: a
    // press from before they are ready counts for none.)
    MouseArea {
        anchors.fill: tools
        anchors.rightMargin: root.windowButtons ? windowControls.width : 0
        acceptedButtons: Qt.AllButtons
        visible: asked.running
    }
    // Where the sort menu was, for a moment after a pick: the second click of a
    // double one is neither for another row, while the menu fades out, nor for
    // the button of a card under it.
    MouseArea {
        id: spent
        parent: root.Overlay.overlay ? root.Overlay.overlay : root
        z: 1000 // over the menu
        acceptedButtons: Qt.AllButtons
        visible: picked.running
        Timer { id: picked; interval: 500 }
    }

    // A row of the sort menu: its text, and at its end a count and an icon.
    component MenuRow: Item {
        id: row
        property string text
        property string note
        property string icon
        property bool current: false
        signal picked()
        width: parent ? parent.width : 0
        height: 34
        opacity: enabled ? 1 : 0.4
        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusSmall
            color: Theme.hover
            opacity: rowMouse.containsMouse ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.fast } }
        }
        Text {
            x: 12
            width: ending.x - x - 8
            anchors.verticalCenter: parent.verticalCenter
            text: row.text
            color: row.current ? Theme.accent : Theme.text
            font.pixelSize: 13
            font.weight: row.current ? Font.DemiBold : Font.Normal
            elide: Text.ElideRight
        }
        Row {
            id: ending
            anchors.right: parent.right
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            Text {
                visible: row.note.length > 0
                anchors.verticalCenter: parent.verticalCenter
                text: row.note
                color: Theme.textDim
                font.pixelSize: 12
            }
            Icon {
                visible: row.icon.length > 0
                anchors.verticalCenter: parent.verticalCenter
                path: row.icon
                size: 16
                color: row.current ? Theme.accent : Theme.textDim
            }
        }
        MouseArea {
            id: rowMouse
            anchors.fill: parent
            hoverEnabled: true
            onClicked: row.picked()
        }
    }
    component MenuLine: Item {
        width: parent ? parent.width : 0
        height: 13
        Rectangle {
            y: 6
            width: parent.width
            height: 1
            color: Theme.line
        }
    }
}
