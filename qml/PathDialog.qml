import QtQuick
import QtQuick.Dialogs
import MvPlayer.Core

// Choosing a folder, or a file: open(), then accepted() with `selected`, or
// nothing when it is canceled. On Linux the desktop's own dialog is asked for
// (PortalDialog); where there is none, and on Windows, whose own it is, the
// dialog is Qt's.
QtObject {
    id: root

    property bool folder: false             // a folder is chosen, not a file
    property string title: ""
    property url currentFolder: ""          // where it starts
    property list<string> nameFilters: []   // "Pictures (*.jpg *.png)"; none: every file
    property url selected: ""
    // What it is chosen for, where that can change while the dialog is up:
    // the desktop's leaves the window free. An answer for another is dropped.
    property var subject: null
    signal accepted()

    function open() {
        openedFor = subject
        portal.open(title, folder, currentFolder, nameFilters)
    }

    property var openedFor: null
    function take(url) {
        if (openedFor !== subject)
            return
        selected = url
        accepted()
    }

    readonly property PortalDialog portal: PortalDialog {
        onChosen: (url) => root.take(url)
        onUnavailable: {
            if (!root.qtDialog)
                root.qtDialog = (root.folder ? root.folderDialog : root.fileDialog).createObject(root)
            root.qtDialog.open()
        }
    }

    property var qtDialog: null // made when it is first needed
    readonly property bool qtDialogOpen: qtDialog !== null && qtDialog.visible // for automation
    readonly property Component folderDialog: Component {
        FolderDialog {
            title: root.title
            currentFolder: root.currentFolder
            onAccepted: root.take(selectedFolder)
        }
    }
    readonly property Component fileDialog: Component {
        FileDialog {
            title: root.title
            currentFolder: root.currentFolder
            nameFilters: root.nameFilters
            onAccepted: root.take(selectedFile)
        }
    }
}
