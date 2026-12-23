pragma Singleton
import QtQuick
import MvPlayer.Core

// Why no track is to be looked up for a video, for the empty video grid and
// the import panel to say in the same words.
QtObject {
    // A folder is ticked, or an album was asked for.
    readonly property bool chosen: App.musicDirs.length > 0 || App.lookupAlbums.length > 0
    // unavailable | unticked | noTracks, or "" while there are such tracks
    // (with nothing chosen too: a re-import names tracks by itself).
    readonly property string none: {
        const total = App.trackCounts.total
        return total === undefined ? "unavailable" // (no library is open)
             : total > 0 ? "" : chosen ? "noTracks" : "unticked"
    }
    readonly property string title: none === "unavailable" ? "The video library cannot be opened"
                                  : none === "unticked" ? "No folder is ticked" : ""
    readonly property string text: {
        switch (none) {
        case "unavailable": return "Its folder is " + App.displayPath(App.mvDir) + ". Check that it can be written to, or choose another one in Settings → Library."
        case "unticked": return "Music videos are looked up for the tracks in the folders you tick."
        case "noTracks": return "No music files were found for the folders and albums you chose."
        }
        return ""
    }
}
