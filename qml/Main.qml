import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Window
import Qt.labs.platform as Platform
import MvPlayer.Core

ApplicationWindow {
    id: window

    width: 1440
    height: 900
    minimumWidth: 960
    minimumHeight: 600
    visible: true
    color: Theme.bg
    // Windows: no system title bar; the top bar carries the window controls.
    flags: WindowFrame.custom ? Qt.Window | Qt.FramelessWindowHint : Qt.Window
    title: player.current ? player.current.title + " · " + player.current.artist.replace(/; /g, ", ") + " — MV Player"
                          : "MV Player"

    // "grid": library; the video (if any) plays inside its own thumbnail.
    // "player": the video replaces the grid.
    property string view: "grid"
    readonly property bool fullscreen: visibility === Window.FullScreen
    property int visibilityBeforeFullscreen: Window.Windowed
    readonly property MpvItem mpv: playerView.mpv

    // ---- The window closed: on in the tray ---------------------------------
    // With the setting on and a tray to sit in, a close hides the window
    // and playback goes on; the tray icon, a second start of the app, or
    // the desktop's "raise" bring it back as it was (maximized or not).
    readonly property bool trayAvailable: tray.item ? tray.item.available : false
    property int shownAs: Window.Windowed
    onClosing: (close) => {
        if (App.quitting || !App.background || !trayAvailable)
            return
        close.accepted = false
        stash()
    }
    function stash() {
        shownAs = fullscreen ? visibilityBeforeFullscreen : visibility
        hide()
    }
    function bringUp() {
        if (!visible) {
            if (shownAs === Window.Maximized)
                showMaximized()
            else
                showNormal()
        }
        raise()
        requestActivate()
    }
    function toggleShown() {
        if (visible)
            stash()
        else
            bringUp()
    }
    // Made only where a tray can be: asked for without one, the platform
    // module complains on the console.
    Loader {
        id: tray
        active: App.trayHost
        sourceComponent: Platform.SystemTrayIcon {
            visible: App.background && available
            icon.source: "qrc:/mvplayer/mvplayer-tray.png"
            tooltip: window.title
            onActivated: (reason) => {
                if (reason !== Platform.SystemTrayIcon.Context)
                    window.toggleShown()
            }
            menu: Platform.Menu {
                Platform.MenuItem {
                    text: window.visible ? "Hide window" : "Show window"
                    onTriggered: window.toggleShown()
                }
                Platform.MenuSeparator {}
                Platform.MenuItem {
                    text: window.playingNow ? "Pause" : "Play"
                    enabled: player.current !== null
                    onTriggered: window.togglePause()
                }
                Platform.MenuItem {
                    text: "Next"
                    enabled: player.queue.length > 1
                    onTriggered: player.next(false)
                }
                Platform.MenuItem {
                    text: "Previous"
                    enabled: player.queue.length > 1
                    onTriggered: player.previous()
                }
                Platform.MenuSeparator {}
                Platform.MenuItem {
                    text: "Quit"
                    onTriggered: App.quit()
                }
            }
        }
    }

    // Over the music library nothing grows: a video that plays on across
    // the mode switch stays where it is, unless it is a track's own (videoUp).
    readonly property bool videoViewable: player.current !== null
        && (player.current.kind !== "track" ? App.mode === "video" : player.videoUp)
    function setFullscreen(on) {
        if (on === fullscreen)
            return
        if (on) {
            if (!videoViewable)
                return
            visibilityBeforeFullscreen = visibility
            if (view !== "player")
                showPlayer()
            showFullScreen()
        } else {
            visibility = visibilityBeforeFullscreen === Window.Maximized ? Window.Maximized : Window.Windowed
        }
    }
    function showPlayer() {
        if (!videoViewable)
            return
        releaseTextFocus()
        view = "player"
        playerView.showFull()
    }
    function showGrid() {
        if (fullscreen)
            setFullscreen(false)
        view = "grid"
        if (player.current)
            playerView.collapse()
    }
    // True while something is playing or about to: a video is being opened,
    // or the seek bar's handle holds a file that plays on when it is let go
    // (under the handle what counts is what it will do, not what mpv has
    // reported: its pause and unpause take a moment to come back).
    readonly property bool playingNow: player.current !== null
        && (playerView.loading || (playerView.scrubbing || playerView.resuming
            ? playerView.resumeAfterScrub : !mpv.paused || playerView.scrubHold))

    function togglePause() {
        if (!player.current || playerView.loading)
            return
        if (playerView.scrubbing || playerView.resuming) {
            // Under the seek bar's handle nothing plays either way: this
            // decides whether the file plays on when it is let go.
            playerView.toggleScrubResume()
            playerView.flashState(!playerView.resumeAfterScrub)
            return
        }
        // Set outright, from what it plays as, rather than toggled from what
        // mpv last reported: right after a scrub that can lag a moment.
        const pause = window.playingNow
        playerView.flashState(pause)
        mpv.paused = pause
    }

    // Another video under review that a candidate track of this one is a
    // candidate of as well: its card comes into view, from the albums too
    // when it was asked for in the bar of a video that plays on there. A
    // grid narrowed to a tag or a search that leaves it out is widened first.
    function revealVideo(id) {
        App.mode = "video"
        if (window.view !== "grid")
            showGrid()
        const row = grid.reveal(id)
        if (row >= 0)
            return row
        topBar.searchText = ""
        sidebar.select("all", "")
        return grid.reveal(id)
    }

    // A track's music video, asked for from the music library: the video
    // library comes up on its card and it plays, as a click on the card
    // would. Asked for the track that plays from its file, the video
    // takes over at the same moment of the song: the track fades out,
    // and the video opens where the song is by then, on the video's
    // timeline (App.videoPosition), and fades in (PlayerView.beginLoad).
    function playVideo(id) {
        // The track it was asked from, to come back to if the video fails.
        const from = player.current && player.current.kind === "track"
                   ? { queue: player.queue, index: player.index, position: window.mpv.position } : null
        const at = from && !player.videoUp && player.current.videoId === id && window.mpv.active
                 ? () => App.videoPosition(id, window.mpv.livePosition()) : null
        // (The section before the mode, which revealVideo sets: a review
        // queue left there would wake its panel, and that asks the judge.)
        showSection("library")
        const row = revealVideo(id)
        if (row >= 0) {
            player.playRow(row, at)
            player.fallback = from
        }
    }

    // An accepted video leaves the review list; it stops rather than play on
    // out of sight, and its file is tidied up meanwhile. Among the orphans
    // the verdict is on an orphan, and a kept one leaves that list alike.
    // "Accept all" (X4): the judge's confident answers as verdicts. The
    // playing video may be among them.
    function acceptJudged() {
        if (player.current && player.current.review === true)
            player.stop()
        App.acceptJudged()
    }

    function approveVideo(id) {
        if (player.current && player.current.videoId === id)
            player.stop()
        player.dropVideo(id)
        if (App.videos.section === "orphans")
            App.keepOrphan(id)
        else
            App.approveVideo(id)
    }

    // A rejected video is deleted: it cannot go on playing. An orphan is
    // not deleted while the music folders are read, or one of them is away.
    function rejectVideo(id) {
        const orphan = App.videos.section === "orphans"
        if (orphan && (App.scanning || App.deletionBlocked.length > 0))
            return
        if (player.current && player.current.videoId === id)
            player.stop()
        if (orphan && !App.deleteOrphan(id))
            return
        player.dropVideo(id)
        if (!orphan)
            App.rejectVideo(id)
    }

    // Another section of the grid. The playing video was chosen from the
    // one on show, so it stops, and the grid comes forward.
    function showSection(section) {
        if (section === App.videos.section)
            return
        if (player.current && player.current.kind !== "track")
            player.stop()
        App.videos.showSection(section)
    }

    // ---- Playback queue ----------------------------------------------------
    QtObject {
        id: player

        property var queue: []      // snapshot of the grid when playback started
        property int index: -1
        property var current: null
        readonly property bool shuffle: App.shuffle   // kept across restarts; set there
        // What follows the queue: "autoplay" goes on (the next album of
        // the music library, the next video of the grid), "repeat" plays
        // the album, or the video, again, "none" stops after it. It is
        // App.playMode, kept across restarts, and is set there.
        readonly property string playMode: App.playMode
        // The queue is an album's tracks (else the grid's videos).
        readonly property bool albumQueue: queue.length > 0 && queue[0].kind === "track"
        property var history: []    // indices played, for "previous" while shuffling
        // A track of the music library whose music video is playing in its
        // place (App.videoFollows): the player layer is up over the albums.
        property bool videoUp: false
        // Gapless: while a track plays from its file, the one that follows
        // is queued in mpv (pendingNext), which goes on to it by itself;
        // onFileStarted then takes the queue there without a load.
        property int pendingNext: -1
        property int loads: 0   // how many times a file was loaded afresh (tests)
        // Where to go back to when a video asked for from a track fails
        // ({queue, index}), and how many loads failed in a row: a broken
        // file is skipped, a run of them stops rather than walk the grid.
        property var fallback: null
        property int failures: 0

        // The queue's items not played yet (shuffle draws from them).
        function unplayed() {
            const left = []
            for (let i = 0; i < queue.length; i++)
                if (i !== index && history.indexOf(i) < 0)
                    left.push(i)
            return left
        }
        function randomOther() {
            let n
            do {
                n = Math.floor(Math.random() * queue.length)
            } while (n === index)
            return n
        }
        // The album after (before) the playing one in the grid's order, or -1.
        function nextAlbumRow() {
            if (!albumQueue || !current)
                return -1
            const row = App.albums.rowOfKey(current.albumKey)
            return row >= 0 && row + 1 < App.albums.count ? row + 1 : -1
        }
        function prevAlbumRow() {
            if (!albumQueue || !current)
                return -1
            const row = App.albums.rowOfKey(current.albumKey)
            return row > 0 ? row - 1 : -1
        }
        // What next(true) would choose, without choosing it: an index in
        // the queue, -2 for the next album, -1 for nothing (the end).
        function upcoming() {
            if (queue.length === 0)
                return -1
            if (!albumQueue) {
                if (playMode === "repeat")
                    return index
                if (playMode === "none")
                    return -1
            }
            if (shuffle && queue.length > 1) {
                const left = unplayed()
                if (left.length > 0)
                    return left[Math.floor(Math.random() * left.length)]
            } else if (index + 1 < queue.length) {
                return index + 1
            }
            // The queue's end.
            if (playMode === "repeat")
                return shuffle && queue.length > 1 ? randomOther() : 0
            if (playMode === "autoplay" && nextAlbumRow() >= 0)
                return -2
            return -1
        }
        // A track played from its file, as this one is.
        function fromFile(item) {
            return item && item.kind === "track" && !(App.videoFollows && item.videoId > 0 && item.videoPath)
        }
        // The next album, when it follows gaplessly: its tracks, taken
        // as the queue once mpv has gone on to its first.
        property var pendingQueue: []
        function armNext() {
            const n = fromFile(current) && !videoUp ? upcoming() : -1
            const list = n === -2 ? App.albumTracks(nextAlbumRow()) : []
            if (n >= 0 && fromFile(queue[n])) {
                pendingNext = n
                window.mpv.queueNext(queue[n].path)
            } else if (n === -2 && list.length > 0 && fromFile(list[0])) {
                pendingNext = -2
                pendingQueue = list
                window.mpv.queueNext(list[0].path)
            } else {
                pendingNext = -1
                window.mpv.clearNext()
            }
        }
        onShuffleChanged: if (current) armNext()
        onPlayModeChanged: if (current) armNext()

        // `at` (optional): a video opened where its track was rather than
        // at its start; a function giving the second (PlayerView.beginLoad).
        function load(i, at) {
            pendingNext = -1
            loads += 1
            index = i
            current = queue[i]
            if (current.kind === "track") {
                if (App.videoFollows && current.videoId > 0 && current.videoPath) {
                    // Its video, grown over the albums, with the track's
                    // audio where the file has it.
                    videoUp = true
                    mpv.firstAudioTrack = App.firstAudioTrack(current.videoId)
                    playerView.beginLoad(current.videoPath)
                    if (window.view !== "player") {
                        window.releaseTextFocus()
                        window.view = "player"
                        playerView.openFrom(0)
                    }
                    return
                }
                // From its file, with no picture: the player layer stays
                // closed and the grid stays.
                videoUp = false
                if (window.fullscreen)
                    window.setFullscreen(false)
                window.view = "grid"
                playerView.close()
                window.mpv.load(current.path)
                armNext()
                return
            }
            videoUp = false
            // (Under review it starts on the audio of its candidate on show.)
            mpv.firstAudioTrack = App.firstAudioTrack(current.videoId)
            playerView.beginLoad(current.path, at)
        }

        // Start playing an album of the music library from one of its
        // tracks; the rest of the album follows, in order. A negative
        // track index means its last.
        function playAlbum(row, trackIndex) {
            const list = App.albumTracks(row)
            if (list.length === 0)
                return
            fallback = null
            failures = 0
            queue = list
            history = []
            const i = trackIndex < 0 ? list.length - 1 : Math.min(trackIndex || 0, list.length - 1)
            load(i)
        }

        // Start playing the grid's `row`; the video grows out of its thumbnail.
        // `at` (optional): where its track was (playVideo, load).
        function playRow(row, at) {
            const list = App.videos.snapshot()
            if (row < 0 || row >= list.length)
                return
            fallback = null
            failures = 0
            // The video that is already loaded: just bring it forward. A
            // track whose video is up in its place (App.videoFollows) goes
            // on as that video, in the grid's queue, without a reload.
            if (current && list[row].videoId === current.videoId && (current.kind !== "track" || videoUp)) {
                queue = list
                history = []
                index = row
                current = list[row]
                videoUp = false
                window.showPlayer()
                return
            }
            const decodeWidth = grid.thumbDecodeWidth(row)
            queue = list
            history = []
            load(row, at)
            // A video under review plays in its thumbnail, next to the
            // others and with its verdict buttons; a click on it enlarges it.
            // So do the orphans among themselves, and every video when that
            // is how the user wants it.
            if (list[row].review || App.videos.section === "orphans" || !App.autoExpand) {
                window.view = "grid"
                playerView.openCollapsed(decodeWidth)
                return
            }
            window.releaseTextFocus()
            window.view = "player"
            playerView.openFrom(decodeWidth)
        }

        // `automatic`: called because the current item ended; then the
        // play mode decides. Asked for, the next item follows whatever the
        // mode, and at the queue's end the next album, or the first item.
        function next(automatic) {
            if (queue.length === 0)
                return false
            fallback = null
            if (!automatic)
                failures = 0
            let n
            if (automatic) {
                n = upcoming()
            } else if (shuffle && queue.length > 1) {
                const left = unplayed()
                n = left.length > 0 ? left[Math.floor(Math.random() * left.length)]
                  : nextAlbumRow() >= 0 ? -2 : randomOther()
            } else if (index + 1 < queue.length) {
                n = index + 1
            } else {
                n = nextAlbumRow() >= 0 ? -2 : 0
            }
            if (n === -2) {
                playAlbum(nextAlbumRow(), 0)
                return true
            }
            if (n < 0 || n === index)
                return false
            if (shuffle && unplayed().length === 0)
                history = [] // around again
            history.push(index)
            load(n)
            return true
        }

        // Back: to the start of this item after a few seconds, else to the
        // one before it; at an album's start, to the previous album's last
        // track; at the grid's start, round to its last video.
        // A video that got its verdict leaves the queue: Next loaded the
        // deleted file, and Autoplay played a kept one that was in no grid.
        function dropVideo(id) {
            const i = queue.findIndex((v) => v.videoId === id)
            if (i < 0)
                return
            queue = queue.filter((v, k) => k !== i)
            if (i < index)
                index -= 1
            history = history.filter((h) => h !== i).map((h) => h > i ? h - 1 : h)
            if (current)
                armNext()
        }

        function previous() {
            if (queue.length === 0)
                return
            if (window.mpv.position > 3) {
                window.mpv.seek(0, true)
                return
            }
            if (history.length > 0) {
                load(history.pop())
                return
            }
            if (index > 0) {
                load(index - 1)
                return
            }
            const row = prevAlbumRow()
            if (row >= 0)
                playAlbum(row, -1)
            else if (queue.length > 1)
                load(queue.length - 1)
            else
                window.mpv.seek(0, true)
        }

        // An album's cover is made in the background, and its tracks may be
        // playing by then: they, and those queued behind them, take it.
        function takeCover(albumKey, cover) {
            for (const list of [queue, pendingQueue, fallback ? fallback.queue : []]) {
                if (list.length === 0 || list[0].kind !== "track")
                    continue // (videos, all of the grid's: they have pictures of their own)
                for (const item of list)
                    if (item.albumKey === albumKey)
                        item.thumb = cover
            }
            if (current && current.albumKey === albumKey)
                current = Object.assign({}, current, { thumb: cover }) // (another object, for what shows it to notice)
        }

        // The end of playback: the queue goes too, so Next and Previous
        // have nothing to start (they restarted the album, or a video with
        // its player closed, or loaded index -1 and left the sound on).
        function stop() {
            videoUp = false
            window.mpv.stop()
            if (window.fullscreen)
                window.setFullscreen(false)
            playerView.close()
            window.view = "grid"
            current = null
            index = -1
            queue = []
            history = []
            pendingQueue = []
            pendingNext = -1
            fallback = null
        }
    }

    // Switching library: a video grown over the grid gives way; what
    // plays, plays on.
    Connections {
        target: App
        function onModeChanged() {
            if (window.view === "player")
                window.showGrid()
        }
        function onAlbumCoverMade(albumKey, cover) { player.takeCover(albumKey, cover) }
    }

    Connections {
        target: window.mpv
        function onEndReached() {
            if (!player.next(true))
                player.stop()
        }
        // mpv went on to the track queued after the playing one.
        function onFileStarted(path) {
            const n = player.pendingNext
            if (n === -2) {
                if (player.pendingQueue.length === 0 || player.pendingQueue[0].path !== path)
                    return
                player.queue = player.pendingQueue
                player.pendingQueue = []
                player.history = []
                player.index = 0
                player.current = player.queue[0]
            } else {
                if (n < 0 || n >= player.queue.length || player.queue[n].path !== path)
                    return
                if (n !== player.index) {
                    if (player.shuffle && player.unplayed().length === 0)
                        player.history = []
                    player.history.push(player.index)
                    player.index = n
                    player.current = player.queue[n]
                }
            }
            player.pendingNext = -1
            player.armNext()
        }
        function onLoadFailed(reason) {
            console.warn("playback failed:", reason)
            if (player.fallback) {
                // The track's video would not play: back to the track.
                const from = player.fallback
                player.fallback = null
                App.mode = "music"
                player.queue = from.queue
                player.history = []
                player.load(from.index)
                window.mpv.seek(from.position, true) // taken once the file is loaded
                return
            }
            player.failures += 1
            if (player.failures >= 3 || !player.next(true))
                player.stop()
        }
        function onSeeked() { MediaSession.seeked() }
    }

    Binding { target: window.mpv; property: "volume"; value: App.playerVolume }
    Binding { target: window.mpv; property: "muted"; value: App.playerMuted }
    // Subtitles belong to the full view: over a thumbnail they are specks.
    Binding { target: window.mpv; property: "subtitlesVisible"; value: App.subtitlesOn && (window.view === "player" || window.fullscreen) }
    Binding { target: window.mpv; property: "subtitleLangs"; value: App.subtitleLangs.replace(/ /g, "") }
    Binding { target: window.mpv; property: "subtitleOutline"; value: App.subtitleOutline }
    Binding { target: window.mpv; property: "subtitleShadow"; value: App.subtitleShadow }
    Binding { target: IdleInhibitor; property: "active"; value: window.playingNow }

    // ---- Desktop media controls (media keys, panels) ----------------------
    Binding { target: MediaSession; property: "track"; value: player.current ?? ({}) }
    Binding { target: MediaSession; property: "playing"; value: window.playingNow }
    Binding { target: MediaSession; property: "position"; value: window.mpv.position }
    // (While a video opens, mpv still has the file before it.)
    Binding { target: MediaSession; property: "duration"; value: playerView.loading ? 0 : window.mpv.duration }
    Binding { target: MediaSession; property: "volume"; value: App.volume }
    Binding { target: MediaSession; property: "shuffle"; value: player.shuffle }
    // MPRIS knows None, Playlist and Track; autoplay and none both read as None.
    Binding { target: MediaSession; property: "repeatMode"; value: player.playMode !== "repeat" ? 0 : player.albumQueue ? 1 : 2 }
    Binding { target: MediaSession; property: "canStep"; value: player.queue.length > 1 || player.nextAlbumRow() >= 0 }
    Binding { target: MediaSession; property: "fullscreen"; value: window.fullscreen }
    Connections {
        target: MediaSession
        function onPlayRequested() { if (!window.playingNow) window.togglePause() }
        function onPauseRequested() { if (window.playingNow) window.togglePause() }
        function onPlayPauseRequested() { window.togglePause() }
        function onStopRequested() { player.stop() }
        function onNextRequested() { player.next(false) }
        function onPreviousRequested() { player.previous() }
        function onSeekRequested(seconds) { window.mpv.seek(seconds, true) }
        function onVolumeRequested(volume) { App.volume = volume }
        function onShuffleRequested(shuffle) { App.shuffle = shuffle }
        function onRepeatModeRequested(mode) { App.playMode = mode > 0 ? "repeat" : "autoplay" }
        function onFullscreenRequested(fullscreen) { window.setFullscreen(fullscreen) }
        function onRaiseRequested() { window.bringUp() }
        function onQuitRequested() { App.quit() }
    }

    // ---- Accent color -----------------------------------------------------
    // Either the color chosen in Settings, or ("auto") one that follows the
    // picture of the playing video, changing slowly.
    readonly property bool autoAccent: App.autoAccent
    Binding { target: window.mpv; property: "colorSampling"; value: window.autoAccent }
    // A track played from its file has no picture to sample: its album's
    // cover gives the color instead.
    readonly property string trackAccent: autoAccent && player.current && player.current.kind === "track" && !player.videoUp
                                          ? App.coverAccent(player.current.thumb) : ""
    Binding {
        target: Theme
        property: "accentSource"
        // The chosen color; with Auto on, only until something plays.
        value: !window.autoAccent ? App.accent
             : window.trackAccent !== "" ? window.trackAccent
             : player.current && window.mpv.frameColorValid ? window.mpv.frameColor : App.accent
    }
    Binding { target: Theme; property: "accentFade"; value: window.autoAccent ? 800 : 300 }

    // ---- Dark / light ------------------------------------------------------
    Binding {
        target: Theme
        property: "dark"
        value: App.themeMode === "auto" ? App.systemDark : App.themeMode !== "light"
    }

    // ---- Layout ------------------------------------------------------------
    // The welcome page is on show in place of the grids: there is no library
    // yet, or the first run has yet to tick its folders and go on.
    readonly property bool welcoming: !App.configured || App.choosingFolders
    // Settings, at the folders that are looked up for videos.
    function openFolders() {
        settings.showTab("library")
        settings.scrollTo(0)
        settings.open()
    }
    Item {
        id: frame
        anchors.fill: parent
        // A maximized window without its system frame overlaps the screen edges.
        anchors.margins: window.visibility === Window.Maximized ? WindowFrame.maximizedInset : 0

        Sidebar {
            id: sidebar
            width: 248
            anchors.top: parent.top
            anchors.bottom: controlBar.top
            browsing: !window.welcoming
            onNavigated: if (window.view === "player") window.showGrid()
            onSettingsRequested: settings.open()
        }

        // The music file and YouTube page of the video under review, with the
        // arrows between its candidates: a panel in place of the control
        // bar's popup while the review queue is on show. Not beside the
        // albums: a video under review that plays on there has the popup.
        ReviewPanel {
            id: reviewPanel
            anchors.left: sidebar.right
            anchors.top: parent.top
            anchors.bottom: controlBar.top
            active: App.mode === "video" && App.videos.section === "review" && !window.fullscreen && !window.welcoming
            playing: player.current
            onStepRequested: (delta) => controlBar.stepCandidate(delta)
            onReplaceRequested: (videoId) => replaceDialog.openFor(videoId)
            onRevealRequested: (videoId) => window.revealVideo(videoId)
        }

        Item {
            id: mainArea
            anchors.left: reviewPanel.right
            anchors.right: nowPlaying.left
            anchors.top: parent.top
            anchors.bottom: controlBar.top

            TopBar {
                id: topBar
                width: parent.width
                room: frame.gridRoom
                browsing: !window.welcoming
                playerView: window.view === "player"
                current: player.current
                onBackRequested: window.showGrid()
                onSectionRequested: (section) => window.showSection(section)
                onAcceptJudgedRequested: window.acceptJudged()
                onSearchTextChanged: {
                    App.videos.searchText = searchText
                    App.albums.searchText = searchText
                    if (searchText.length > 0 && window.view === "player")
                        window.showGrid()
                }
            }

            Item {
                id: pane
                anchors.top: topBar.bottom
                anchors.bottom: parent.bottom
                width: parent.width

                VideoGrid {
                    id: grid
                    anchors.fill: parent
                    room: frame.gridRoom
                    inset: App.videos.section === "orphans" ? orphansBar.height : 0
                    // Recedes as the player grows over it, and fades
                    // across to the albums with the mode (and back).
                    property real shown: App.mode === "video" ? 1 : 0
                    Behavior on shown { NumberAnimation { duration: Theme.normal } }
                    opacity: (1 - playerView.cover) * shown
                    scale: 1 - 0.03 * playerView.cover
                    visible: opacity > 0 && !window.welcoming
                    enabled: App.mode === "video"
                    searchText: topBar.searchText
                    currentVideoId: player.current ? player.current.videoId : -1
                    currentPlaying: window.playingNow
                    onActivated: (row) => player.playRow(row)
                    onApproved: (id) => window.approveVideo(id)
                    onRejected: (id) => window.rejectVideo(id)
                    onChannelRequested: (id, allow) => channelDialog.openFor(id, allow)
                    onEditRequested: (ids, subject) => tagEditor.openFor(App.videoTrackIds(ids), ids.length > 1, subject)
                    onFoldersRequested: window.openFolders()
                }

                AlbumGrid {
                    id: albumGrid
                    anchors.fill: parent
                    room: frame.gridRoom
                    property real shown: App.mode === "music" ? 1 : 0
                    Behavior on shown { NumberAnimation { duration: Theme.normal } }
                    opacity: shown
                    visible: opacity > 0 && !window.welcoming
                    enabled: App.mode === "music"
                    searchText: topBar.searchText
                    currentKey: player.current && player.current.kind === "track" ? player.current.albumKey : ""
                    currentPlaying: window.playingNow
                    onActivated: (row) => player.playAlbum(row, 0)
                    // An album is a batch even by itself: its files share the fields shown.
                    onEditRequested: (albums, subject) => tagEditor.openFor(App.albumTrackIds(albums), true, subject)
                }

                Welcome {
                    id: welcome
                    anchors.fill: parent
                    visible: window.welcoming
                }
            }
        }

        // In music mode, right of the grid: the queue, the playing track
        // and its cover.
        // The main area's width once the panels have slid in or out: the
        // grids lay out for the end of a slide at once.
        readonly property real gridRoom: frame.width - sidebar.width
                                         - (reviewPanel.active ? reviewPanel.panelWidth : 0)
                                         - (nowPlaying.active ? nowPlaying.panelWidth : 0)
        NowPlayingPanel {
            id: nowPlaying
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: controlBar.top
            active: App.mode === "music" && !window.fullscreen && App.musicPanel && !window.welcoming
            queue: player.queue
            index: player.index
            current: player.current
            playing: window.playingNow
            onPlayRequested: (i) => player.load(i)
            onVideoRequested: (videoId) => window.playVideo(videoId)
            onCoverDoubleClicked: coverOverlay.show()
            onEditRequested: (ids, subject) => tagEditor.openFor(ids, ids.length > 1, subject)
        }

        PlayerView {
            id: playerView
            x: window.fullscreen ? 0 : mainArea.x
            y: window.fullscreen ? 0 : topBar.height
            width: window.fullscreen ? window.width : mainArea.width
            height: window.fullscreen ? window.height : pane.height
            current: player.current
            fullscreen: window.fullscreen
            // The grid occupies the same rectangle, so its coordinates carry over.
            anchorRect: grid.currentThumbRect
            anchorAvailable: grid.currentThumbAvailable && grid.visible && grid.enabled
            picked: grid.isSelected(grid.currentVideoId)
            onExpandRequested: { grid.clearSelection(); window.showPlayer() } // a plain click on the card, as far as the picks go
            onCloseRequested: player.stop()
            onReviewApproved: window.approveVideo(player.current.videoId)
            onReviewRejected: window.rejectVideo(player.current.videoId)
            onReviewChannelRequested: (allow) => channelDialog.openFor(player.current.videoId, allow)
            candidates: controlBar.candidates.length
            candidateTitle: controlBar.candidate ? controlBar.candidate.title : ""
            onTogglePauseRequested: window.togglePause()
            onToggleFullscreenRequested: window.setFullscreen(!window.fullscreen)
        }

        // Over the grid, and over the video that plays in it.
        OrphansBar {
            id: orphansBar
            x: mainArea.x
            y: topBar.height
            width: mainArea.width
            opacity: grid.opacity
            visible: grid.visible && App.videos.section === "orphans"
            enabled: grid.enabled
        }

        ControlBar {
            id: controlBar
            onReplaceRequested: (videoId) => replaceDialog.openFor(videoId)
            onRevealRequested: (videoId) => window.revealVideo(videoId)
            width: parent.width
            readonly property bool revealed: !window.fullscreen || playerView.pointerActive || hovered || window.mpv.paused
            y: parent.height - height + (revealed ? 0 : height)
            opacity: revealed ? 1 : 0
            Behavior on y { enabled: window.fullscreen; NumberAnimation { duration: Theme.normal; easing.type: Easing.OutCubic } }
            Behavior on opacity { enabled: window.fullscreen; NumberAnimation { duration: Theme.fast } }

            mpv: window.mpv
            current: player.current
            playing: window.playingNow
            sourcesInPanel: reviewPanel.active
            overlay: window.fullscreen
            fullscreen: window.fullscreen
            musicMode: App.mode === "music"
            browsing: !window.welcoming
            videoUp: player.videoUp
            shuffle: player.shuffle
            playMode: player.playMode
            albumQueue: player.albumQueue
            canStep: player.queue.length > 1 || player.nextAlbumRow() >= 0
            onPlayPauseRequested: window.togglePause()
            onNextRequested: player.next(false)
            onPreviousRequested: player.previous()
            onShuffleToggled: App.shuffle = !player.shuffle
            onPlayModeCycled: App.playMode = player.playMode === "autoplay" ? "repeat" : player.playMode === "repeat" ? "none" : "autoplay"
            onFullscreenToggled: window.setFullscreen(!window.fullscreen)
            onScrubStarted: playerView.beginScrub()
            onScrubMoved: (seconds) => playerView.scrubTo(seconds)
            onScrubEnded: (seconds) => playerView.endScrub(seconds)
            onNowPlayingClicked: {
                if (player.current && player.current.kind === "track" && !player.videoUp) {
                    // The album of the playing track, in the music library.
                    App.mode = "music"
                    albumGrid.reveal(player.current.albumKey)
                } else if (App.mode === "music" && player.current && player.current.kind !== "track") {
                    // A video playing on under the albums: back to its library, grown.
                    App.mode = "video"
                    window.showPlayer()
                } else {
                    window.view === "player" ? window.showGrid() : window.showPlayer()
                }
            }
        }
    }

    // The cover, large (a double click on the panel's cover)
    CoverOverlay {
        id: coverOverlay
        // A track's cover at its own size, not the grid's scaled copy.
        source: !player.current ? ""
              : player.current.kind === "track" && player.current.thumb != ""
                ? "image://cover/" + encodeURIComponent(player.current.path) + "?" + encodeURIComponent(player.current.thumb) // (read again when the cover is another)
              : player.current.thumb
    }

    SettingsPanel { id: settings }
    ReplaceDialog { id: replaceDialog }
    // The tags of a song, an album or a selection, written into the files.
    // The selection that asked for it is let go once the tags are written.
    TagEditor {
        id: tagEditor
        onClosed: if (saved) window.clearSelections()
    }
    function clearSelections() {
        grid.clearSelection()
        albumGrid.clearSelection()
        nowPlaying.clearSelection()
    }
    // Another video library is about to be opened. Its videos and tracks go
    // by the same numbers as this one's: the queue would name other songs,
    // and an editor or a menu left open would act on them. (Any of them can
    // be up: the desktop's folder dialog leaves the window free.) Another
    // base directory, or a rescan, is still this library: playback goes on.
    Connections {
        target: App
        function onLibraryClosing() {
            player.stop()
            window.clearSelections()
            grid.closeMenu()
            albumGrid.closeMenu()
            nowPlaying.closeMenu()
            sidebar.closeMenu()
            // (What they are about goes first: they can be clicked until they have faded out.)
            tagEditor.trackIds = []
            tagEditor.close()
            replaceDialog.videoId = -1
            replaceDialog.close()
            channelDialog.change = ({})
            channelDialog.close()
        }
    }
    readonly property bool anySelection: grid.selected.length > 0 || albumGrid.selected.length > 0 || nowPlaying.selected.length > 0
    ChannelDialog {
        id: channelDialog
        // A video that plays is let go of before its channel's videos change.
        onConfirmed: (ids) => {
            if (player.current && ids.indexOf(player.current.videoId) >= 0)
                player.stop()
        }
    }

    // Frame rate counter (F12)
    Rectangle {
        visible: FrameStats.visible
        x: (window.fullscreen ? 0 : mainArea.x) + 14
        y: controlBar.y - height - 14
        z: 100
        width: fpsLabel.implicitWidth + 16
        height: 24
        radius: Theme.radiusSmall
        color: "#cc0c0d10"
        Text {
            id: fpsLabel
            anchors.centerIn: parent
            text: FrameStats.fps + " fps · worst " + FrameStats.worstMs.toFixed(1) + " ms · " + Math.round(FrameStats.refreshRate) + " Hz"
            color: FrameStats.fps > 0 && FrameStats.fps < FrameStats.refreshRate * 0.9 ? Theme.warn : Theme.good
            font.pixelSize: 11
            font.features: { "tnum": 1 }
        }
    }

    // Pressing anywhere outside a text field takes keyboard focus away from
    // it, so the single-key shortcuts below work again.
    readonly property bool typing: activeFocusItem instanceof TextInput
    // (A press outside the field is caught in C++, before any item takes
    // it: a PointHandler here never saw presses the MouseAreas accepted.)
    function releaseTextFocus() {
        const field = window.activeFocusItem
        if (window.typing && field)
            field.focus = false // forcing focus onto the root scope handed it straight back
    }

    // ---- Keyboard ----------------------------------------------------------

    Shortcut { sequence: "Space"; enabled: !window.typing; onActivated: window.togglePause() }
    Shortcut { sequence: "Left"; enabled: !window.typing; onActivated: window.mpv.seekRelative(-5) }
    Shortcut { sequence: "Right"; enabled: !window.typing; onActivated: window.mpv.seekRelative(5) }
    Shortcut { sequence: "Shift+Left"; enabled: !window.typing; onActivated: window.mpv.seekRelative(-30) }
    Shortcut { sequence: "Shift+Right"; enabled: !window.typing; onActivated: window.mpv.seekRelative(30) }
    // A change of level unmutes, as a drag of the bar does: a muted bar
    // moved by the keys showed nothing.
    Shortcut { sequence: "Up"; enabled: !window.typing; onActivated: { App.volume = Math.min(1, App.volume + 0.05); App.muted = false } }
    Shortcut { sequence: "Down"; enabled: !window.typing; onActivated: { App.volume = Math.max(0, App.volume - 0.05); if (App.volume > 0) App.muted = false } }
    Shortcut { sequence: "M"; enabled: !window.typing; onActivated: App.muted = !App.muted }
    // Shift+Tab reaches the app as Backtab, so that spelling is listed too.
    Shortcut {
        sequences: ["Ctrl+M", "Ctrl+Tab", "Ctrl+Shift+Tab", "Ctrl+Backtab", "Ctrl+Shift+Backtab"]
        enabled: !window.welcoming // (as the switch in the top bar)
        onActivated: App.mode = App.mode === "music" ? "video" : "music"
    }
    Shortcut { sequence: controlBar.audioKey; enabled: !window.typing; onActivated: controlBar.switchAudio() }
    Shortcut { sequence: "F"; enabled: !window.typing; onActivated: window.setFullscreen(!window.fullscreen) }
    Shortcut { sequence: "N"; enabled: !window.typing; onActivated: player.next(false) }
    Shortcut { sequence: "P"; enabled: !window.typing; onActivated: player.previous() }
    // Ctrl+F from anywhere, "/" only when not typing (it is a character).
    Shortcut { sequence: "Ctrl+F"; enabled: !window.welcoming; onActivated: { if (window.view === "player") window.showGrid(); topBar.focusSearch() } }
    Shortcut { sequence: "/"; enabled: !window.typing && !window.welcoming; onActivated: { if (window.view === "player") window.showGrid(); topBar.focusSearch() } }
    Shortcut {
        sequence: "Escape"
        enabled: !window.typing
        onActivated: {
            if (coverOverlay.open)
                coverOverlay.hide()
            else if (window.anySelection)
                window.clearSelections()
            else if (window.fullscreen)
                window.setFullscreen(false)
            else if (window.view === "player")
                window.showGrid()
        }
    }
    // Page Up, Page Down, Home and End go to the list under the pointer
    // (PageKeys), and over no list to this one: the library on show, not
    // behind the player.
    function pageList() {
        if (window.view === "player")
            return null
        const library = App.mode === "music" ? albumGrid : grid
        return library.visible ? library.view : null
    }
    Shortcut { sequence: "F11"; onActivated: window.setFullscreen(!window.fullscreen) }
    Shortcut { sequence: "F12"; onActivated: FrameStats.visible = !FrameStats.visible }
    Shortcut { sequence: "Ctrl+,"; onActivated: settings.open() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: App.quit() }

    // ---- Automation (--ipc) ------------------------------------------------
    NumberAnimation { id: scrollTest; target: grid.view; property: "contentY"; easing.type: Easing.InOutSine }

    function ipc(line) {
        const sp = line.indexOf(" ")
        const cmd = sp < 0 ? line : line.slice(0, sp)
        const arg = sp < 0 ? "" : line.slice(sp + 1)
        switch (cmd) {
        case "play": {
            const row = parseInt(arg)
            player.playRow(row)
            return "ok"
        }
        case "back": showGrid(); return "ok"
        case "music-video": { // music-video: the panel's "Music video" button, for the playing track
            if (!player.current || player.current.kind !== "track" || !(player.current.videoId > 0))
                return "no video"
            playVideo(player.current.videoId)
            return "ok"
        }
        case "expand": showPlayer(); return "ok"
        case "toggle": togglePause(); return "ok"
        case "next": player.next(false); return "ok"
        case "previous": player.previous(); return "ok"
        case "stop": player.stop(); return "ok"
        case "seek": mpv.seek(parseFloat(arg), true); return "ok"
        case "scrub": { // scrub <seconds>: the seek bar's handle taken (unless it is held) and moved there
            if (!playerView.scrubbing)
                playerView.beginScrub()
            playerView.scrubTo(parseFloat(arg))
            return playerView.scrubbing ? "ok" : "not scrubbing" // nothing loaded, or still loading
        }
        case "scrub-end": playerView.endScrub(arg === "" ? -1 : parseFloat(arg)); return "ok" // scrub-end [seconds]: the handle let go there (with no second: the hold lost)
        case "play-mode": if (arg) App.playMode = arg; return player.playMode // play-mode [autoplay|repeat|none]: what follows the album, or the video
        case "shuffle": if (arg) App.shuffle = arg !== "off"; return player.shuffle ? "on" : "off" // shuffle [on|off]
        case "audio": mpv.audioTrack = parseInt(arg); return "ok"
        case "switch-audio": controlBar.switchAudio(); return "ok" // as the key on the chip does
        case "search": topBar.searchText = arg; return "ok"
        case "facet": {
            const s = arg.indexOf(" ")
            App.videos.setFacet(s < 0 ? arg : arg.slice(0, s), s < 0 ? "" : arg.slice(s + 1))
            return "ok"
        }
        case "section": showSection(arg); return "ok" // library | review | orphans
        case "section-button": { // section-button review|orphans: where that button is in the window, for click
            const p = topBar.sectionCenter(arg)
            return p ? Math.round(p.x) + " " + Math.round(p.y) : "not on show"
        }
        // top-bar: where everything in it is, in window pixels: {bar, heading, back, tools, menu} (TopBar.places);
        // window-controls on|off: the window's own buttons in it, as on Windows
        case "top-bar": return JSON.stringify(topBar.places())
        case "window-controls": topBar.windowButtons = arg !== "off"; return "ok"
        // Likewise in the sidebar: {all, recent, tags, filter, row, settings}, the middle of each (row: the first one listed, if any);
        // panel-switch: that of the control bar's button for the panel beside the albums
        case "sidebar-places": return JSON.stringify(sidebar.places())
        case "panel-switch": {
            const p = controlBar.panelSwitchCenter()
            return p ? Math.round(p.x) + " " + Math.round(p.y) : "not on show"
        }
        case "sort": App.videos.sortMode = arg; return "ok"
        case "sort-direction": App.videos.sortDescending = arg === "desc"; return "ok" // sort-direction asc|desc
        case "order": return JSON.stringify(App.videos.snapshot().slice(0, parseInt(arg) || 20).map(v => v.title)) // order [n]: the grid's first titles
        case "mode": if (arg) App.mode = arg; return App.mode // mode [video|music]
        case "rescan": App.rescan(); return "ok" // the library scanned again, as the periodic scan does
        case "video-follows": App.videoFollows = arg !== "off"; return "ok" // video-follows on|off
        case "music-panel": if (arg) App.musicPanel = arg !== "off"; return App.musicPanel ? "on" : "off" // music-panel [on|off]: the panel right of the albums
        case "close": window.close(); return "ok" // close: as the window's close button; into the tray, or the end of the run
        case "hide": window.stash(); return "ok" // hide: the window into the tray
        case "show": window.bringUp(); return "ok" // show: the window back
        case "background": if (arg) App.background = arg !== "off"; return App.background ? "on" : "off" // background [on|off]: keep playing when the window is closed
        case "system-volume": if (arg) App.systemVolume = arg !== "off"; return App.systemVolume ? "on" : "off" // system-volume [on|off]: the volume bar sets the system volume
        case "volume": if (arg) App.volume = parseFloat(arg); return "" + App.volume // volume [0..1]: the volume bar
        case "mute": if (arg) App.muted = arg !== "off"; return App.muted ? "on" : "off" // mute [on|off]: the volume bar's mute
        case "thumb-width": if (arg) App.thumbWidth = parseInt(arg); return "" + App.thumbWidth // thumb-width [px]: the widest a video card gets (snaps to a tick)
        case "cover-width": if (arg) App.coverWidth = parseInt(arg); return "" + App.coverWidth // cover-width [px]: the widest a cover gets (snaps to a tick)
        case "albums": return JSON.stringify(App.albums.snapshot().slice(0, parseInt(arg) || 20).map(a => a.albumArtist + " — " + a.album)) // albums [n]: the album grid's first albums
        case "album-tracks": return JSON.stringify(App.albumTracks(parseInt(arg)).map(t => t.title)) // album-tracks <row>
        case "play-album": { // play-album <row> [track]
            const parts = arg.split(" ")
            player.playAlbum(parseInt(parts[0]), parseInt(parts[1]) || 0)
            return "ok"
        }
        case "queue": return JSON.stringify({ index: player.index, kind: player.current ? (player.current.kind || "video") : null, titles: player.queue.map(q => q.title) })
        case "reveal-album": return "" + albumGrid.reveal(App.albums.get(parseInt(arg)).key) // reveal-album <row>
        case "album-menu": albumGrid.openMenu(parseInt(arg), null); return "ok" // album-menu <row>: the card's right-click menu
        case "lookup-album": { const a = App.albums.get(parseInt(arg)); return "" + App.lookupAlbum(a.albumArtist, a.album) } // lookup-album <row>: how many tracks it brings in
        case "unlookup-album": { const a = App.albums.get(parseInt(arg)); App.removeLookupAlbum(a.albumArtist, a.album); return "ok" }
        case "reimport-album": { const a = App.albums.get(parseInt(arg)); return "" + App.reimportAlbum(a.albumArtist, a.album) } // reimport-album <row>: lookups queued
        case "lookup-albums": return JSON.stringify(App.lookupAlbums.map(a => a.albumArtist + " — " + a.album))
        case "album-sort": App.albums.sortMode = arg; return "ok"
        case "album-facet": {
            const s = arg.indexOf(" ")
            App.albums.setFacet(s < 0 ? arg : arg.slice(0, s), s < 0 ? "" : arg.slice(s + 1))
            return "ok"
        }
        case "fullscreen": setFullscreen(arg !== "off"); return "ok"
        case "sources": controlBar.toggleSources(); return "ok"
        case "cover-overlay": if (arg === "on") coverOverlay.show(); else if (arg === "off") coverOverlay.hide(); return coverOverlay.open ? "on" : "off" // cover-overlay [on|off]: the playing item's cover, large
        case "imports": { // imports on|off: the import panel; answers how long opening or closing took, in ms
            const t0 = Date.now()
            arg === "off" ? topBar.importPanel.close() : topBar.importPanel.open()
            return "" + (Date.now() - t0)
        }
        case "settings": arg === "off" ? settings.close() : settings.open(); return "ok"
        case "settings-scroll": settings.scrollTo(parseInt(arg)); return "ok" // to this many pixels down
        case "settings-tab": return settings.showTab(arg) ? "ok" : "no such tab" // library | appearance | playback | import | channels | judge
        // Where things are in the open settings, in window pixels: settings-places answers {tabs, notice, music, top, height} (notice: the
        // first missing music folder's, -1 without one), settings-folder <path> the row of a folder of the tree (-1: not on show)
        case "settings-places": return JSON.stringify(settings.places())
        case "settings-folder": return "" + settings.folderY(arg)
        case "window-size": { // window-size <width>x<height>: as far as the desktop lets a window choose
            const size = arg.split("x").map(n => parseInt(n))
            window.width = size[0]; window.height = size[1]
            return "ok"
        }
        // The Claude API key for judging: judge-key <key>, judge-key (removes it), judge-check
        case "judge-key": return (arg === "" ? (App.removeJudgeKey(), "") : App.setJudgeKey(arg)) || "ok"
        case "judge-check": App.checkJudgeKey(); return "ok"
        case "review-all": App.askJudgeAll(); return "ok" // advice mode: the judge on every card
        case "accept-all": if (arg === "go") { window.acceptJudged(); return "ok" } return JSON.stringify(App.judgePlan()) // X4: what it would do, or do it
        case "retry": App.retryUnmatched(); return "ok"
        case "rescan": App.rescan(); return "ok"
        case "cookies": return (arg === "" ? (App.removeCookies(), "") : App.importCookies(arg)) || "ok"
        case "check-quality": App.checkQuality(); return "ok"
        case "check-cookies": App.checkCookies(); return "ok"
        case "sign-in-on-bot-check": App.accountOnBotCheck = arg !== "off"; return "ok"
        case "small-channels": // small-channels on|off, or the limit: small-channels 5000
            if (arg === "on" || arg === "off") App.ignoreSmallChannels = arg === "on"
            else App.minSubscribers = parseInt(arg)
            return "ok"
        // Channels: channel-actions <video id> (whether the two buttons are offered), channel-dialog <video id> allow|deny,
        // channel-confirm, channel-cancel, channel-state (the dialog as it stands), channels (the lists), unlist-channel <id>
        case "channel-actions": return JSON.stringify(App.channelActions(parseInt(arg)))
        case "channel-dialog": {
            const parts = arg.split(" ")
            channelDialog.openFor(parseInt(parts[0]), parts[1] !== "deny")
            return channelDialog.change.id !== undefined ? "ok" : "no channel"
        }
        case "channel-confirm": if (!channelDialog.opened) return "closed"; channelDialog.confirm(); return "ok"
        case "channel-cancel": channelDialog.close(); return "ok"
        case "channel-state": return JSON.stringify({ opened: channelDialog.opened, allow: channelDialog.allow, judging: channelDialog.judging,
            channel: channelDialog.change, judged: channelDialog.judged, accepted: channelDialog.accepted })
        case "channels": return JSON.stringify(App.listedChannels)
        case "unlist-channel": App.unlistChannel(arg); return "ok"
        case "resume": App.resumeImport(); return "ok"
        case "fetch-subtitles": App.fetchSubtitles(); return "ok"
        case "delete-untracked": return App.deletionBlocked || "" + App.deleteUntracked()
        case "away-folders": return JSON.stringify(App.awayFolders) // the music folders that are missing or empty: [{path, missing, tracks}]
        case "folder-gone": App.takeFolderForGone(arg); return "ok" // folder-gone <path>: such a folder is gone for good
        case "reimport": return "" + App.reimportVideo(parseInt(arg)) // reimport <video id>
        case "reimport-facet": { // reimport-facet <type> <value>: the section on show
            const s = arg.indexOf(" ")
            return "" + App.reimportFacet(s < 0 ? arg : arg.slice(0, s), s < 0 ? "" : arg.slice(s + 1))
        }
        case "reimport-path": return "" + App.reimportPath(arg)
        case "replace-dialog": replaceDialog.openFor(parseInt(arg)); return "ok" // replace-dialog <video id>
        // The tag editor. select-album <row> / select-video <row> / select-queue <index> [ctrl|shift|ctrl+shift|plain]: a click on a card
        // or row with those keys held (Ctrl unless it says; plain: none, so it plays), answers how many are picked;
        // video-menu <row> / queue-menu <index>: the right-click menu; tag-editor albums <row,row…> | videos <id,id…> | tracks <id,id…>
        // opens it as the menu would; tag-set <KEY> <value> types into a field (no value: empties it), tag-revert <KEY>,
        // tag-save, tag-cancel, tag-state (as it stands), selection (what is picked).
        case "select-album":
        case "select-video":
        case "select-queue": {
            const list = cmd === "select-album" ? albumGrid : cmd === "select-video" ? grid : nowPlaying
            const keys = arg.split(" ")[1] || "ctrl"
            list.click(parseInt(arg), (keys.includes("ctrl") ? Qt.ControlModifier : 0) | (keys.includes("shift") ? Qt.ShiftModifier : 0))
            return "" + list.selected.length
        }
        // card album|video|queue <row>: where the middle of its picture (of the row) is in the window, for click;
        // card video <row> accept|reject: where that button on it is
        case "card": {
            const at = arg.split(" ")
            const list = at[0] === "album" ? albumGrid.view : at[0] === "video" ? grid.view : nowPlaying.queueView
            const card = list.itemAtIndex(parseInt(at[1]))
            if (!card) return "not on show"
            const what = card.thumbnail || card
            const p = at[0] === "video" && at.length > 2 ? card.controls.buttonCenter(at[2] === "accept") : what.mapToItem(null, what.width / 2, what.height / 2)
            return Math.round(p.x) + " " + Math.round(p.y)
        }
        case "clear-selection": window.clearSelections(); return "ok"
        case "selection": return JSON.stringify({ albums: albumGrid.selected.map(a => a.key), videos: grid.selected, queue: nowPlaying.selected })
        case "video-menu": grid.openMenu(parseInt(arg), null); return "ok"
        case "queue-menu": nowPlaying.openMenu(parseInt(arg), null); return "ok"
        // A click on an entry of the open menu: album-menu-pick play|lookup|reimport|edit, video-menu-pick, queue-menu-pick
        case "album-menu-pick": albumGrid.pickMenu(arg); return "ok"
        case "video-menu-pick": grid.pickMenu(); return "ok"
        case "queue-menu-pick": nowPlaying.pickMenu(); return "ok"
        case "tag-editor": {
            const sp2 = arg.indexOf(" ")
            const what = sp2 < 0 ? arg : arg.slice(0, sp2)
            const list = sp2 < 0 ? [] : arg.slice(sp2 + 1).split(",").map(x => parseInt(x))
            if (what === "albums") {
                const albums = list.map(row => { const a = App.albums.get(row); return { key: a.key, albumArtist: a.albumArtist, album: a.album } })
                tagEditor.openFor(App.albumTrackIds(albums), true, albumGrid.subjectOf(albums))
            } else if (what === "videos") {
                tagEditor.openFor(App.videoTrackIds(list), list.length > 1, list.length > 1 ? list.length + " songs" : (App.videos.get(App.videos.rowOfVideo(list[0])).title || ""))
            } else if (what === "tracks") {
                tagEditor.openFor(list, list.length > 1, list.length > 1 ? list.length + " songs" : "")
            } else {
                return "albums | videos | tracks"
            }
            return "ok"
        }
        case "tag-set": {
            const sp2 = arg.indexOf(" ")
            tagEditor.set(sp2 < 0 ? arg : arg.slice(0, sp2), sp2 < 0 ? "" : arg.slice(sp2 + 1))
            return "ok"
        }
        case "tag-revert": tagEditor.revert(arg); return "ok"
        case "tag-art": tagEditor.art = arg ? App.pathToUrl(arg) : ""; return "ok" // tag-art [image file]: the picture in place of the embedded one (none: as it is)
        case "tag-save": tagEditor.save(); return tagEditor.writing ? "writing" : "nothing to write"
        case "tag-cancel": tagEditor.close(); return "ok"
        case "tag-state": return JSON.stringify({ opened: tagEditor.opened, batch: tagEditor.batch, subject: tagEditor.subject,
            files: tagEditor.files, songs: tagEditor.songs, writing: tagEditor.writing, failed: tagEditor.failed, edits: tagEditor.edits,
            artFiles: tagEditor.artFiles, art: "" + tagEditor.art,
            fields: tagEditor.fields.map(f => ({ key: f.key, label: f.label, value: f.value, mixed: f.mixed })) })
        case "grab-window": window.contentItem.grabToImage(r => r.saveToFile(arg)); return "ok" // grab-window <file>: the window with its popups
        case "open-location": return App.openFileLocation(arg) ? "ok" : "nothing to open" // open-location <file>: as the menus' "Open file location"
        case "replace-search": return App.replaceSearch(parseInt(arg)) ? "ok" : "busy"
        case "replace-check": { // replace-check <video id> <link or id>
            const s = arg.indexOf(" ")
            return App.replaceCheck(parseInt(arg.slice(0, s)), arg.slice(s + 1)) || "ok"
        }
        case "replace": { // replace <video id> <youtube id>
            const s = arg.indexOf(" ")
            return App.replaceWith(parseInt(arg.slice(0, s)), arg.slice(s + 1)) ? "ok" : "busy"
        }
        case "reimport-menu": { // reimport-menu <value>: the sidebar's row menu for a listed tag value ("" for All Videos)
            const f = App.facets.find(x => x.key === App.sidebarFacet)
            const it = f ? (f.items[App.videos.section] || []).find(i => i.name === arg) : null
            sidebar.askReimport(null, arg === "" ? "all" : App.sidebarFacet, arg, arg === "" ? App.videoCount : (it ? it.count : 0))
            return "ok"
        }
        case "auto-expand": App.autoExpand = arg !== "off"; return "ok"
        case "subtitle-style": { // subtitle-style <outline> <shadow>
            const st = arg.split(" ")
            App.subtitleOutline = parseFloat(st[0]); App.subtitleShadow = parseFloat(st[1] || "0")
            return "ok"
        }
        case "subtitles": // subtitles on|off, or the languages to fetch: subtitles en,ja
            if (arg === "on" || arg === "off") App.subtitlesOn = arg === "on"
            else App.subtitleLangs = arg
            return "ok"
        case "candidate": controlBar.stepCandidate(parseInt(arg || "1")); return "ok" // the next (1) or previous (-1) candidate track of the playing video
        case "candidates": return JSON.stringify(App.candidates(parseInt(arg)))
        case "elsewhere": return "" + controlBar.showElsewhere() // as the button in the panel does: the video it went to
        // The review panel's own arrows and "+N" button, for the video it is about
        case "panel-candidate": reviewPanel.stepCandidate(parseInt(arg || "1")); return "ok"
        case "panel-elsewhere": return "" + reviewPanel.showElsewhere()
        case "reveal": return "" + window.revealVideo(parseInt(arg))
        case "approve": window.approveVideo(parseInt(arg)); return "ok"
        case "reject": window.rejectVideo(parseInt(arg)); return "ok"
        // undo-button: where the Undo button on show (above the orphans, or in the review panel) is in the window, for click;
        // undo-button text: what it says it takes back
        case "undo-button": {
            const bar = orphansBar.visible ? orphansBar.undoBar : reviewPanel.active ? reviewPanel.undoBar : null
            if (!bar || !App.undoAvailable) return "not on show"
            if (arg === "text") return bar.text
            const p = bar.buttonCenter()
            return Math.round(p.x) + " " + Math.round(p.y)
        }
        case "undo": if (!App.undoAvailable) return "nothing to undo"; App.undoVerdict(); return "ok" // the last verdict taken back
        case "grab": // grab <file>: a picture of the settings panel when open, else of the window (grab-window: with popups)
            (settings.opened ? settings.contentItem : frame).grabToImage(r => r.saveToFile(arg))
            return "ok"
        case "ytdlp-update": YtDlpUpdater.update(); return "ok"
        case "ytdlp": return JSON.stringify({ version: YtDlpUpdater.version, busy: YtDlpUpdater.busy, status: YtDlpUpdater.status })
        case "fps": FrameStats.visible = arg !== "off"; return "ok"
        case "accent": App.accent = arg; return "ok" // accent <color>: the color (also "auto": Auto on)
        case "auto-accent": if (arg) App.autoAccent = arg !== "off"; return App.autoAccent ? "on" : "off" // auto-accent [on|off]
        case "theme": App.themeMode = arg; return "ok"
        case "add-music": App.addMusicDir(arg); return "ok" // ticks a folder (widening the base if it lies outside)
        case "remove-music": App.removeMusicDir(arg); return "ok" // unticks one
        case "base-dir": App.baseDir = arg; return "ok" // the base directory the folder tree shows
        case "mv-dir": App.mvDir = arg; return "ok" // mv-dir <path>: the video library in this folder is opened, as from Settings
        // choose base|videos|folder|file|cookies|picture|welcome: the dialog of that button in Settings, the tag editor or the welcome page (folder, file: to re-import);
        // choosing <same>: "qt" while that is Qt's own dialog, else "no" (the desktop's is not the app's to see)
        case "choose":
        case "choosing": {
            const dialog = arg === "picture" ? tagEditor.artDialog : arg === "welcome" ? welcome.baseDialog : settings.pathDialog(arg)
            if (!dialog) return "no such dialog"
            if (cmd === "choosing") return dialog.qtDialogOpen ? "qt" : "no"
            dialog.open(); return "ok"
        }
        case "check-folder": App.setFolderChecked(arg, true); return "ok"
        case "uncheck-folder": App.setFolderChecked(arg, false); return "ok"
        case "folder-expand": { // folder-expand <path>: opens or closes a folder of the tree
            const row = App.folderTree.rowOf(arg)
            if (row < 0) return "not shown"
            App.folderTree.toggleExpanded(row); return "ok"
        }
        case "folder-tree": { // the rows on show: [{path, depth, expanded, hasChildren, checkState}]
            const rows = []
            const m = App.folderTree
            for (let i = 0; i < m.count; ++i) {
                const ix = m.index(i, 0)
                rows.push({ path: m.data(ix, Qt.UserRole + 1), depth: m.data(ix, Qt.UserRole + 3), expanded: m.data(ix, Qt.UserRole + 4),
                            hasChildren: m.data(ix, Qt.UserRole + 5), checkState: m.data(ix, Qt.UserRole + 6) })
            }
            return JSON.stringify(rows)
        }
        case "sidebar": App.sidebarFacet = arg; return "ok"
        // The first run's welcome page: welcome-continue is its Continue button. And the button of the empty grid, where it has one.
        case "welcome-continue": return window.welcoming && welcome.goOn() ? "ok" : "no such button"
        case "empty-folders": if (!grid.visible || !grid.emptyButton) return "no such button"; grid.foldersRequested(); return "ok"
        case "wheel": { // wheel <pixelDy> <angleDy> <phase>: feed the grid's scroll handler
            const w = arg.split(" ")
            grid.wheel.scroll(parseFloat(w[0]), parseFloat(w[1]), parseInt(w[2]))
            return "" + grid.view.contentY
        }
        case "album-scroll": albumGrid.view.contentY = parseFloat(arg); return "" + albumGrid.view.contentY // album-scroll <y>: the album grid, at once
        case "scroll": {
            const parts = arg.split(" ")
            scrollTest.stop()
            scrollTest.from = grid.view.contentY
            scrollTest.to = parseFloat(parts[0])
            scrollTest.duration = parts.length > 1 ? parseInt(parts[1]) : 0
            scrollTest.start()
            return "ok"
        }
        case "stats-begin": FrameStats.begin(); return "ok"
        case "stats-end": return JSON.stringify(FrameStats.end())
        case "state":
            return JSON.stringify({
                view: view, fullscreen: fullscreen, shown: App.videos.count, total: App.videoCount,
                mode: App.mode, albumCount: App.albumCount, albumsShown: App.albums.count, libraryTracks: App.libraryTrackCount,
                albumSort: App.albums.sortMode, albumDescending: App.albums.sortDescending, albumFacet: App.albums.facetType,
                queueLength: player.queue.length, queueKind: player.current ? (player.current.kind || "video") : null,
                pendingNext: player.pendingNext, loads: player.loads, playMode: player.playMode, albumQueue: player.albumQueue, shuffle: player.shuffle, trackAccent: window.trackAccent,
                musicPanel: nowPlaying.active, musicPanelWidth: nowPlaying.width, musicPanelOn: App.musicPanel,
                queueViewY: nowPlaying.queueView.contentY, queueViewHeight: nowPlaying.queueView.height, queueViewIndex: nowPlaying.queueView.currentIndex, queueViewCount: nowPlaying.queueView.count,
                lookupAlbums: App.lookupAlbums.length, albumMenu: albumGrid.menuOpen,
                videoFollows: App.videoFollows, videoUp: player.videoUp,
                windowVisible: window.visible, trayHost: App.trayHost, trayAvailable: window.trayAvailable, trayShown: tray.item ? tray.item.visible : false, background: App.background,
                volume: App.volume, barMuted: App.muted, systemVolume: App.systemVolume, systemVolumeAvailable: App.systemVolumeAvailable,
                playerVolume: App.playerVolume, playerMuted: App.playerMuted,
                thumbWidth: App.thumbWidth, coverWidth: App.coverWidth, gridColumns: grid.view.columns, albumColumns: albumGrid.view.columns,
                originY: grid.view.originY, contentHeight: grid.view.contentHeight, albumOriginY: albumGrid.view.originY, albumContentHeight: albumGrid.view.contentHeight,
                playing: player.current ? player.current.title : null, index: player.index,
                position: mpv.position, duration: mpv.duration, paused: mpv.paused, active: mpv.active, muted: mpv.muted, fade: mpv.fade,
                scrubbing: playerView.scrubbing, scrubHold: playerView.scrubHold, resuming: playerView.resuming, playingNow: window.playingNow,
                hwdec: mpv.hwdec, videoSize: mpv.videoSize.width + "x" + mpv.videoSize.height,
                audioTrack: mpv.audioTrack, audioTracks: mpv.audioTracks.length, libraryHere: controlBar.libraryHere, librarySpans: controlBar.libSpans.length,
                jobs: App.jobs.rowCount(), noVideo: topBar.importPanel.unmatched.map(t => t.title), // the lookups listed in the import panel, and its tracks without a video (as last shown)
                importsOpen: topBar.importPanel.visible, importsText: topBar.importPanel.summary, // that panel, and what it says of the tracks
                busy: App.busy, scanning: App.scanning, status: App.statusText, counts: App.trackCounts,
                untracked: App.untrackedCount, autoExpand: App.autoExpand, subtitleOutline: App.subtitleOutline, subtitleShadow: App.subtitleShadow,
                subtitleLangs: App.subtitleLangs, subtitlesOn: App.subtitlesOn, hasSubtitles: window.mpv.hasSubtitles,
                fetchingSubtitles: App.fetchingSubtitles, cookies: App.hasCookies, checkingCookies: App.checkingCookies, cookiesState: App.cookiesState,
                cookiesStatus: App.cookiesStatus, checkingQuality: App.checkingQuality, reviewCount: App.reviewCount,
                saveProblem: App.saveProblem, importPaused: App.importPaused, pauseKind: App.pauseKind, accountOnBotCheck: App.accountOnBotCheck,
                ignoreSmallChannels: App.ignoreSmallChannels, minSubscribers: App.minSubscribers,
                channelDialog: channelDialog.opened, tagEditor: tagEditor.opened, writingTags: App.writingTags,
                selectedAlbums: albumGrid.selected.length, selectedVideos: grid.selected.length, selectedQueue: nowPlaying.selected.length,
                videoMenu: grid.menuOpen, queueMenu: nowPlaying.menuOpen,
                facet: App.videos.facetType, facetValue: App.videos.facetValue, section: App.videos.section,
                sidebarSection: sidebar.shownSection, sidebarRows: sidebar.visibleItems.length, sidebarMenu: sidebar.menuOpen, // the list as it stands: whose values, how many
                tagsMenu: sidebar.tagsOpen, sortMenu: topBar.menuOpen, // the menu that picks the tag, and the sort menu
                sortMode: App.videos.sortMode, sortDescending: App.videos.sortDescending,
                orphanCount: App.orphanCount, reviewLabel: controlBar.reviewLabel, trackLength: controlBar.trackLength,
                candidates: controlBar.candidates.length, candidate: controlBar.shown,
                candidateTitle: controlBar.candidate ? controlBar.candidate.title : null,
                elsewhere: controlBar.candidate ? controlBar.candidate.elsewhere.length : 0, nowTitle: controlBar.nowTitle,
                sourcesOpen: controlBar.sourcesOpen, sourcesFile: controlBar.sourcesFile, // the control bar's popup, and the music file in it
                panel: reviewPanel.active, panelWidth: reviewPanel.width, panelVideo: reviewPanel.videoId, panelPlaying: reviewPanel.isPlaying,
                panelCandidates: reviewPanel.candidates.length, panelCandidate: reviewPanel.shown, panelTitle: reviewPanel.title,
                panelFile: reviewPanel.file ? reviewPanel.file.path : null, panelYt: reviewPanel.ytTitle,
                undo: App.undoAvailable, undoLabel: App.undoLabel,
                settingsOpen: settings.opened, settingsShown: settings.visible, settingsTab: settings.tab, settingsY: settings.scrollY, coverOverlay: coverOverlay.open, loading: playerView.loading, width: window.width, height: window.height, windowActive: window.active,
                judgeKey: App.judgeKeySet, judgeKeyHint: App.judgeKeyHint, judgeChecking: App.judgeChecking, judgeState: App.judgeState, judgeStatus: App.judgeStatus, adviceLeft: App.adviceLeft, judgeThreads: App.judgeThreads, keepEverything: App.keepEverything,
                replacing: App.replacing, replaceStage: App.replaceStage, replaceDialog: replaceDialog.opened, replaceOptions: replaceDialog.options.length, replaceMode: replaceDialog.mode,
                accent: "" + Theme.accent, accentColour: App.accent, autoAccent: App.autoAccent, accentSource: "" + Theme.accentSource, theme: App.themeMode, dark: Theme.dark,
                systemDark: App.systemDark, bg: "" + Theme.bg, baseDir: App.baseDir, musicDirs: App.musicDirs, frameColor: "" + mpv.frameColor,
                frameColorValid: mpv.frameColorValid, sidebar: App.sidebarFacet,
                welcome: window.welcoming ? welcome.step : "", // the welcome page: its step (base | folders | missing), or "" where the grids are on show
                emptyGrid: !window.welcoming && App.videos.count === 0 ? grid.emptyKind : "", // why the video grid is empty (VideoGrid)
                emptyText: !window.welcoming && App.videos.count === 0 ? grid.emptyText : "",
                anchor: playerView.anchorAvailable ? [Math.round(playerView.anchorRect.x), Math.round(playerView.anchorRect.y), Math.round(playerView.anchorRect.width)] : null,
                contentY: grid.view.contentY, flicking: grid.view.flicking, cellHeight: grid.view.cellHeight,
                albumContentY: albumGrid.view.contentY, albumCellHeight: albumGrid.view.cellHeight,
                expand: playerView.expand, contentHeight: grid.view.contentHeight, gridHeight: grid.view.height,
                window: width + "x" + height, dpr: Screen.devicePixelRatio
            })
        case "quit": App.quit(); return "ok"
        }
        return "unknown command"
    }
}
