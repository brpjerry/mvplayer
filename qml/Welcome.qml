import QtQuick
import MvPlayer.Core

// First-run screen: pick the music library to build the MV library from.
Item {
    id: root

    PathDialog {
        id: dialog
        folder: true
        title: "Select the base directory of your music"
        currentFolder: App.pathToUrl(App.baseDir)
        onAccepted: App.baseDir = App.urlToPath(selected)
    }
    readonly property alias baseDialog: dialog // for automation
    readonly property bool hasBase: App.baseDir.length > 0

    // Then the folders to look up are ticked here, until Continue
    // (App.choosingFolders). A base directory that cannot be found, such as
    // one on a drive that is not mounted, has none to tick.
    readonly property string step: !hasBase ? "base" : App.folderTree.count === 0 ? "missing" : "folders"
    // Not while there is nothing behind this page.
    readonly property bool canContinue: hasBase && App.configured
    function goOn() {
        if (canContinue)
            App.foldersChosen()
        return canContinue
    }

    Column {
        id: page
        anchors.horizontalCenter: parent.horizontalCenter
        // With the folders its top stays where it is: centered, a folder
        // that is opened moved from under the pointer as the page grew.
        y: root.step === "folders" ? Math.max(24, root.height / 2 - 240) : Math.max(12, (parent.height - height) / 2 - 20)
        width: Math.min(root.step === "folders" ? 540 : 460, parent.width - 80)
        spacing: 14

        // The folders have its room.
        Rectangle {
            visible: root.step !== "folders"
            anchors.horizontalCenter: parent.horizontalCenter
            width: 64
            height: 64
            radius: 18
            color: Theme.accentSoft
            Icon {
                anchors.centerIn: parent
                path: root.step === "missing" ? Icons.folder : Icons.music
                size: 32
                color: Theme.accent
            }
        }
        Item { width: 1; height: 2; visible: root.step !== "folders" }
        Text {
            id: heading
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.step === "base" ? "Add your music library"
                : root.step === "missing" ? "Your music cannot be found"
                : "Tick the folders to find videos for"
            color: Theme.text
            font.pixelSize: 22
            font.weight: Font.DemiBold
            font.letterSpacing: -0.4
        }
        Text {
            id: words
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap // (a path breaks anywhere)
            lineHeight: 1.35
            text: root.step === "base"
                    ? "MV Player plays your music and finds the music video for each track, downloads it at the best quality available and pairs it with your own audio. Your music files are changed only when you edit their tags. Which folders videos are found for is chosen next."
                : root.step === "missing"
                    ? "The folder " + metrics.elidedText(App.displayPath(App.baseDir), Text.ElideMiddle, 1.5 * width) + " is not there. If it is on a drive that is not connected, connect it and look again, or select another folder."
                    : "Every music file under the base directory is read for the player. Videos are looked up only for the tracks in the folders you tick, everything under each included. Tick none to just play your music; Settings → Library changes this later."
            color: Theme.textDim
            font.pixelSize: 14
            FontMetrics { id: metrics; font: words.font }
        }
        Item { id: gap; width: 1; height: root.step === "folders" ? 0 : 6 }
        Rectangle {
            visible: root.step === "folders"
            width: parent.width
            height: tree.height + 16
            radius: Theme.radius
            color: Theme.surface
            border.width: 1
            border.color: Theme.line
            FolderTree {
                id: tree
                x: 12
                y: 8
                width: parent.width - 24
                // What the rest of the page leaves of the height.
                maxHeight: Math.max(90, root.height - page.y - 24 - heading.height - words.height - gap.height - buttons.height - saved.height - 5 * 14 - 16)
            }
        }
        Row {
            id: buttons
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 10
            FlatButton {
                visible: root.step === "missing"
                implicitHeight: 40
                text: "Look again"
                icon: Icons.refresh
                onClicked: App.rescan()
            }
            FlatButton {
                implicitHeight: 40
                text: root.step === "folders" ? "Change base directory" : "Select base directory"
                icon: Icons.folder
                primary: !root.canContinue
                onClicked: dialog.open()
            }
            FlatButton {
                visible: root.canContinue
                implicitHeight: 40
                text: "Continue"
                primary: true
                onClicked: root.goOn()
            }
        }
        Text {
            id: saved
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideMiddle
            text: "Videos are saved to " + App.displayPath(App.mvDir)
            color: Theme.textFaint
            font.pixelSize: 12
        }
    }
}
