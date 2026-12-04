import QtQuick
import QtQuick.Controls.Basic

// The viewer's details, on request: what the file is, when it was made, how
// it was rated, and what the camera or encoder recorded. Hidden until asked
// for, so the picture keeps the whole window. It sits over the picture, so it
// is dark in every theme like the toolbar and scrims (see Osd).
Rectangle {
    id: root

    property string fileName: ""
    property string folder: ""
    property string filePath: ""
    property string resolvedPath: ""
    property string technical: ""
    property string sizeLabel: ""
    property string dateLabel: ""
    property int rating: 0
    property bool favorite: false
    property var lines: []
    property bool loading: false
    // A menu or sheet is open over the viewer; Alt+T waits for it.
    property bool blockingActionOpen: false
    // "latitude, longitude" when the file says where it was taken.
    property string coordinates: ""

    // The capture date heads the details when the file has one, in the same
    // long form as the file's own date; the modified time moves down among
    // the facts. Without one, the file's date stays at the top.
    readonly property string takenPrefix: "Taken  ·  "
    readonly property string takenLabel: {
        for (const line of root.lines) {
            if (line.startsWith(root.takenPrefix)) return line.substring(root.takenPrefix.length)
        }
        return ""
    }
    readonly property string headerDate: root.takenLabel !== "" ? root.takenLabel : root.dateLabel
    readonly property var factLines: {
        const out = root.lines.filter(function (line) { return !line.startsWith(root.takenPrefix) })
        if (root.takenLabel !== "" && root.dateLabel !== "") out.push("Modified  ·  " + root.dateLabel)
        return out
    }

    signal rateRequested(int stars)
    signal favoriteToggled()
    signal folderRequested()
    signal copyPathRequested()
    signal copyNameRequested()
    signal copyLocationRequested()

    function undoStatus() {
        if (root.statusUndoId <= 0 || Settings.latestUndoId !== root.statusUndoId) return
        const message = Settings.undo()
        root.say(message, 0)
    }

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    // The panel's own status line: the viewer's toast is out of its reach.
    property string status: ""
    property int statusUndoId: 0
    function say(message, undoId) {
        root.status = message
        root.statusUndoId = undoId
        statusTimer.restart()
    }
    Timer {
        id: statusTimer
        interval: 8000
        onTriggered: { root.status = ""; root.statusUndoId = 0 }
    }
    onFilePathChanged: { root.status = ""; root.statusUndoId = 0 }
    // Undone elsewhere (Ctrl+Z): the line no longer says what is true.
    Connections {
        target: Settings
        function onUndoChanged() {
            if (root.statusUndoId > 0 && Settings.latestUndoId !== root.statusUndoId) {
                root.status = ""
                root.statusUndoId = 0
            }
        }
    }

    function focusTagField() { chips.focusTagField() }

    // Alt+T, while the details are shown.
    Shortcut {
        sequences: ShortcutCatalog.sequence("quick", "tag")
        enabled: root.visible && !root.blockingActionOpen
        onActivated: chips.focusTagField()
    }

    // Wider for larger text, short of half a wide window.
    implicitWidth: Math.round(Math.max(300, Math.min(300 * Theme.controlScale,
                                                     parent ? parent.width * 0.45 : 300)))
    implicitHeight: Math.min(content.implicitHeight + copyActions.implicitHeight + 40,
                             parent ? parent.height - 32 : 600)
    radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 4
    color: Osd.panelSolid
    border.width: 1
    border.color: Osd.border

    // Clicks and the wheel stay on the card rather than reaching the picture.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onWheel: function (wheel) { wheel.accepted = true }
    }

    Flickable {
        id: infoScroll
        objectName: "viewerInfoScroll"
        // The focused control stays in view, also when chips above it wrap
        // onto another line or the window is short (Alt+T reaches the tag
        // field below the fold).
        function revealFocusedControl() {
            const window = root.Window.window
            const focused = window ? window.activeFocusItem : null
            let ancestor = focused
            while (ancestor && ancestor !== content) ancestor = ancestor.parent
            if (!focused || ancestor !== content) return
            const top = focused.mapToItem(content, 0, 0).y
            const bottom = top + focused.height
            const maximum = Math.max(0, contentHeight - height)
            if (top < contentY) contentY = Math.max(0, top)
            else if (bottom > contentY + height) contentY = Math.min(maximum, bottom - height)
        }
        onContentHeightChanged: if (root.visible) Qt.callLater(infoScroll.revealFocusedControl)
        onHeightChanged: if (root.visible) Qt.callLater(infoScroll.revealFocusedControl)
        Connections {
            target: root.Window.window
            function onActiveFocusItemChanged() {
                if (root.visible) Qt.callLater(infoScroll.revealFocusedControl)
            }
        }
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: copyActions.top
        anchors.margins: 16
        anchors.rightMargin: 6
        anchors.bottomMargin: 8
        contentHeight: content.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        // Says there is more below while the content scrolls, in the gutter
        // beside it rather than over the chips.
        ScrollBar.vertical: ScrollBar {
            objectName: "viewerInfoScrollBar"
            policy: infoScroll.contentHeight > infoScroll.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            width: 6
            contentItem: Rectangle {
                implicitWidth: 4
                radius: 2
                color: Osd.track
            }
            background: null
        }

        Column {
            id: content
            width: parent.width - 10
            spacing: 6

            Text {
                objectName: "viewerInfoName"
                width: parent.width
                text: root.fileName
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 3
                elide: Text.ElideRight
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(13 * Theme.textScale)
                font.weight: Font.DemiBold
                color: Osd.brightForeground
            }

            Text {
                objectName: "viewerInfoTechnical"
                width: parent.width
                visible: text !== ""
                text: [root.technical, root.sizeLabel].filter(function (part) {
                    return part !== ""
                }).join("  ·  ")
                wrapMode: Text.Wrap
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Osd.mutedText
            }

            Text {
                objectName: "viewerInfoDate"
                width: parent.width
                visible: root.headerDate !== ""
                text: root.headerDate
                wrapMode: Text.Wrap
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Osd.mutedText
            }

            // The facts sit above the tags, so a long list of tags cannot
            // push them out of sight.
            Text {
                width: parent.width
                visible: root.loading
                text: "Reading details…"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Osd.mutedText
            }

            Repeater {
                model: root.factLines
                // Wrapped rather than cut: a track's codec and channels are
                // at the end of its line.
                Text {
                    required property string modelData
                    objectName: "viewerInfoLine"
                    width: content.width
                    text: modelData
                    wrapMode: Text.Wrap
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(11 * Theme.textScale)
                    color: Osd.foreground
                }
            }

            Item { width: 1; height: 4 }

            // Rating and favourite. Clicking the lit star clears the rating.
            Row {
                id: ratingRow
                spacing: 10

                Row {
                    id: stars
                    objectName: "viewerInfoRating"
                    spacing: 1
                    anchors.verticalCenter: parent.verticalCenter

                    Repeater {
                        model: 5

                        Icon {
                            required property int index
                            name: index < root.rating ? "star-filled" : "star"
                            size: 18
                            color: index < root.rating ? Theme.yellow : Osd.mutedText
                            Accessible.role: Accessible.Button
                            Accessible.name: (index + 1) + (index === 0 ? " star" : " stars")

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.rateRequested(parent.index + 1 === root.rating
                                                              ? 0 : parent.index + 1)
                            }
                        }
                    }
                }

                PillButton {
                    objectName: "viewerInfoFavourite"
                    maximumWidth: content.width - stars.width - ratingRow.spacing
                    anchors.verticalCenter: parent.verticalCenter
                    osd: true
                    label: root.favorite ? "Favourite" : "Add to favourites"
                    active: root.favorite
                    shortcut: "V"
                    onClicked: root.favoriteToggled()
                }
            }

            OrganizationChips {
                id: chips
                objectName: "viewerInfoOrganization"
                width: parent.width
                osd: true
                path: root.resolvedPath !== "" ? root.resolvedPath : root.filePath
                onStatusRequested: function (message, undoId) { root.say(message, undoId) }
            }

            Row {
                objectName: "viewerInfoStatus"
                width: parent.width
                spacing: 10
                visible: root.status !== ""

                Text {
                    width: parent.width - (undoLink.visible ? undoLink.width + parent.spacing : 0)
                    text: root.status
                    wrapMode: Text.Wrap
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(11 * Theme.textScale)
                    color: root.status === Settings.organizationError ? Osd.error : Osd.mutedText
                    Accessible.role: Accessible.AlertMessage
                    Accessible.name: root.status
                }
                Text {
                    id: undoLink
                    objectName: "viewerInfoUndo"
                    // Only while that change is still the newest one.
                    visible: root.statusUndoId > 0 && Settings.latestUndoId === root.statusUndoId
                    text: "Undo"
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(11 * Theme.textScale)
                    font.underline: true
                    color: Osd.accent
                    activeFocusOnTab: visible
                    Accessible.role: Accessible.Button
                    Accessible.name: "Undo"
                    Accessible.onPressAction: root.undoStatus()
                    Keys.onReturnPressed: root.undoStatus()
                    Keys.onEnterPressed: root.undoStatus()
                    Keys.onSpacePressed: root.undoStatus()

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: -2
                        visible: parent.activeFocus
                        color: "transparent"
                        radius: 2
                        border.width: 1
                        border.color: Osd.accent
                    }
                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: -4
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.undoStatus()
                    }
                }
            }

            Item { width: 1; height: 4 }

            // Where the file lives, once: the name is the title above, so
            // this is its folder, shortened in the middle so both ends stay.
            // The whole path is in the tip and Copy path below; a click shows
            // the file in the file manager.
            Text {
                objectName: "viewerInfoFolder"
                width: parent.width
                text: "In " + root.folder
                elide: Text.ElideMiddle
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                font.underline: folderMouse.containsMouse || activeFocus
                color: folderMouse.containsMouse || activeFocus ? Osd.accent : Osd.mutedText
                activeFocusOnTab: true
                Accessible.role: Accessible.Button
                Accessible.name: "Open folder " + root.folder
                Accessible.description: root.filePath
                Accessible.onPressAction: root.folderRequested()
                Keys.onReturnPressed: root.folderRequested()
                Keys.onEnterPressed: root.folderRequested()
                Keys.onSpacePressed: root.folderRequested()

                Rectangle {
                    objectName: "viewerInfoFolderFocus"
                    anchors.fill: parent
                    anchors.margins: -2
                    visible: parent.activeFocus
                    color: "transparent"
                    radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, 3) : 2
                    border.width: 1
                    border.color: Osd.accent
                }

                MouseArea {
                    id: folderMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.folderRequested()
                }
                ThemedToolTip {
                    requested: folderMouse.containsMouse
                    keyboardRequested: parent.activeFocus && parent.Window.window
                                       && parent.Window.window.keyboardNavigation === true
                    text: root.filePath + "\nOpen containing folder"
                    delay: 500
                }
            }
            Text {
                objectName: "viewerInfoTarget"
                width: parent.width
                visible: root.resolvedPath !== ""
                text: "Target: " + root.resolvedPath
                elide: Text.ElideMiddle
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Osd.mutedText
                Accessible.role: Accessible.StaticText
                Accessible.name: "Target: " + root.resolvedPath

                HoverHandler { id: targetHover }
                ThemedToolTip {
                    requested: targetHover.hovered && parent.truncated
                    text: root.resolvedPath
                    delay: 500
                }
            }
        }
    }

    // Keep copy actions reachable while long paths and metadata scroll above.
    Flow {
        id: copyActions
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 16
        spacing: 6

        PillButton {
            objectName: "viewerInfoCopyPath"
            maximumWidth: copyActions.width
            osd: true
            label: "Copy path"
            onClicked: root.copyPathRequested()
        }
        PillButton {
            objectName: "viewerInfoCopyName"
            maximumWidth: copyActions.width
            osd: true
            label: "Copy file name"
            onClicked: root.copyNameRequested()
        }
        PillButton {
            objectName: "viewerInfoCopyLocation"
            maximumWidth: copyActions.width
            visible: root.coordinates !== ""
            osd: true
            label: "Copy location"
            toolTip: root.coordinates
            onClicked: root.copyLocationRequested()
        }
    }
}
