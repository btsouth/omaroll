import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Effects

// One capture. The thumbnail is drawn at full opacity on top of the translucent
// chrome: dimming the pixels someone is trying to look at is a bug, not a style,
// which is why every media app in Omarchy opts out of window transparency.
Item {
    id: root

    property string path: ""
    property string fileName: ""
    property string kindLabel: ""
    property string timeLabel: ""
    // "7 Nov" or "14 Sep 2025"; empty for today.
    property string dateLabel: ""
    // Off inside a day's section, whose header already names the day; the
    // date is still part of the tile's accessible name.
    property bool dateShown: true
    property string sizeLabel: ""
    property bool isVideo: false
    property bool isDocument: false
    // mtime, carried in the thumbnail URL so a rewritten file busts Qt's
    // in-memory pixmap cache as well as the disk one.
    property double stamp: 0
    property string thumbnailVersion: ""
    property real thumbnailDpr: Screen.devicePixelRatio
    readonly property string thumbnailIdentity: thumbnailVersion || String(stamp)
    property bool favorite: false
    property int rating: 0
    property bool hiddenMark: false
    property bool selected: false
    property bool keyboardCurrent: false
    readonly property bool thumbnailFailed: thumbnail.status === Image.Error
    property bool checked: false
    property bool selectionMode: false
    property string ocrSnippet: ""
    // Where the file is, its folders and name, shown while reviewing sets:
    // copies look the same, so this is what tells them apart.
    property string folderLabel: ""
    // A similar set's looser member: it matches one picture of the set
    // rather than every one, as the first frame of a burst does.
    property bool looserMatch: false
    property string caption: ""
    // The camera format of a RAW file, so it reads apart from the JPEG the
    // camera wrote beside it.
    property string rawFormat: ""
    // The one line of text over the strip: a search match first, then the
    // folder in a review, then the caption.
    readonly property string noteText: ocrSnippet !== "" ? ocrSnippet
                                       : folderLabel !== "" ? folderLabel : caption
    property bool thumbnailReady: false
    property bool thumbnailLayoutReady: false
    property string readyPath: ""
    property string readyIdentity: ""
    readonly property bool thumbnailPresented: thumbnail.status === Image.Ready
                                               && thumbnail.visible
                                               && thumbnail.opacity >= 0.999
    // What leaves when this tile is dragged out: set as a drag starts, to
    // this tile or, through dragStarting, to the selection it is part of.
    property var dragPaths: []
    // Raised before the drag image is grabbed, so the badge below is in it.
    property bool dragging: false

    // A tile in a hidden or recycled row is not read out.
    Accessible.ignored: !root.visible
    Accessible.role: Accessible.ListItem
    Accessible.name: [fileName, kindLabel, dateLabel, timeLabel, folderLabel,
                      looserMatch ? "looser match" : ""].filter(function(value) { return value !== "" }).join(", ")
    Accessible.description: thumbnailFailed ? "Preview unavailable" : ""
    Accessible.selected: selected
    Accessible.selectable: true
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.onPressAction: root.chosen()
    Accessible.onToggleAction: root.toggleChecked()

    ThemedToolTip {
        objectName: "captureFilenameTip"
        requested: hover.hovered
        keyboardRequested: root.keyboardCurrent && root.Window.window && root.Window.window.keyboardNavigation === true
        text: root.fileName
        delay: 600
        // Inside the tile, over its own info strip, so it never covers the
        // section header above or the tiles around it.
        widthLimit: Math.max(40, root.width - 12)
        heightLimit: Math.max(20, root.height - 12)
        x: 6
        y: Math.max(6, root.height - implicitHeight - 6)
    }

    signal activated()
    signal chosen()
    signal contextRequested(real x, real y)
    signal toggleChecked()
    // Shift+click extends the selection from its anchor; Ctrl+click adds or
    // removes this tile alone.
    signal extendRequested()
    // A drag is starting; the host may set dragPaths to the whole selection.
    signal dragStarting()
    signal toggleRequested()

    // Rounded themes clip the picture to the tile's corners. Item.clip only
    // cuts to the bounding box, so the thumbnail draws through a mask. The
    // picture's layer is rendered again only when the thumbnail changes, so
    // tiles on screen cost nothing extra while scrolling. Square themes, and
    // the software renderer that cannot run the effect, keep the plain image.
    function thumbnailMaskWanted(radius, api) {
        return radius > 0 && api !== GraphicsInfo.Software && api !== GraphicsInfo.Unknown
    }
    readonly property bool roundedThumbnail: thumbnailMaskWanted(Theme.cornerRadius, GraphicsInfo.api)
    // A grid of same-size tiles shares one mask (CaptureGrid); a card on its
    // own draws its own.
    property Item sharedMask: null
    readonly property Item thumbnailMaskSource: sharedMask !== null ? sharedMask : thumbnailMask
    // Inside the frame's 1 px border.
    readonly property real innerRadius: Math.max(0, Theme.cornerRadius - 1)

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    function updateThumbnailLayout() {
        // Read the size outside the source binding to avoid a binding loop.
        thumbnailLayoutReady = thumbnail.sourceSize.width > 0 && thumbnail.sourceSize.height > 0
    }
    Component.onCompleted: root.updateThumbnailLayout()

    // Hovering a recording walks a few frames through the clip, so you can tell
    // two similar recordings apart without opening either. Frames are generated
    // lazily on first hover and cached, never during a scan.
    readonly property var scrubStops: [20, 40, 60, 80]
    property int scrubIndex: 0
    readonly property int scrubPercent: scrubStops[scrubIndex]

    Timer {
        id: scrubTimer
        interval: 700
        repeat: true
        running: root.isVideo && hover.hovered && root.path !== ""
        // Back to the resting frame when the hover ends, or a browsed-over
        // tile parks mid-scrub and no longer matches its neighbours.
        onRunningChanged: if (!running) root.scrubIndex = 0
        onTriggered: root.scrubIndex = (root.scrubIndex + 1) % root.scrubStops.length
    }

    // Ready only while the decoded image is this file at this identity. A
    // reused delegate gets its new row's roles one at a time, in no fixed
    // order, and a cached thumbnail can finish loading between two of them.
    // Deriving the state from what is loaded, rather than clearing it on each
    // role, means a later role that does not change the URL (the mtime, when
    // a thumbnail version is set) cannot leave the tile on its placeholder.
    function syncThumbnailReady() {
        root.thumbnailReady = thumbnail.status === Image.Ready
                              && root.readyPath === root.path
                              && root.readyIdentity === root.thumbnailIdentity
    }
    onPathChanged: {
        root.scrubIndex = 0
        root.syncThumbnailReady()
    }
    onThumbnailIdentityChanged: root.syncThumbnailReady()

    // Drag out and it drops as the real file into anything on the desktop that
    // takes one: a Discord message, a Nautilus window, a browser upload. Copy
    // only. A drop that moved the file would break the promise that omaroll
    // never moves a capture.
    Drag.dragType: Drag.Automatic
    Drag.supportedActions: Qt.CopyAction
    Drag.proposedAction: Qt.CopyAction
    Drag.onDragFinished: {
        root.dragging = false
        // The release that ended the drag went to the drop target, not to us,
        // so the handler would otherwise stay active and miss the next drag.
        dragOut.enabled = false
        dragOut.enabled = true
    }

    DragHandler {
        id: dragOut
        target: null
        acceptedButtons: Qt.LeftButton
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        // The GridView is a Flickable that would otherwise steal the drag to
        // scroll. Wheel and scrollbar cover scrolling; a mouse drag on a tile
        // means "take this file".
        grabPermissions: PointerHandler.CanTakeOverFromItems
                         | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                         | PointerHandler.ApprovesTakeOverByHandlersOfSameType
        onActiveChanged: {
            if (!active || root.path === "") {
                return
            }
            // The tile itself is the drag image, grabbed at the pointer's
            // offset so it does not jump under the cursor.
            root.Drag.hotSpot = Qt.point(dragOut.centroid.pressPosition.x,
                                         dragOut.centroid.pressPosition.y)
            // What to drag is worked out now rather than kept bound on every
            // tile: a large selection would otherwise be copied per tile on
            // each change.
            root.dragPaths = [root.path]
            root.dragStarting()
            // The same data the quick viewer's drag carries (FileDrag in C++).
            root.Drag.mimeData = {
                "text/uri-list": Library.uriList(root.dragPaths),
                "text/plain": root.dragPaths.join("\n")
            }
            root.dragging = true
            root.grabToImage(function (result) {
                // The grab is asynchronous; a press-move-release quicker than
                // it would otherwise start a drag with no button held.
                if (!dragOut.active) {
                    root.dragging = false
                    return
                }
                root.Drag.imageSource = result.url
                root.Drag.active = true
            })
        }
    }

    Rectangle {
        id: frame
        anchors.fill: parent
        color: root.shade(Theme.background, root.selected ? 0.62 : 0.34)
        radius: Theme.cornerRadius
        border.width: 1
        border.color: root.shade(Theme.foreground, hover.hovered ? 0.22 : 0.10)
        clip: true

        Behavior on color { ColorAnimation { duration: 180; easing.type: Easing.OutQuad } }
        Behavior on border.color { ColorAnimation { duration: 140; easing.type: Easing.OutQuad } }

        Image {
            id: thumbnail
            anchors.fill: parent
            anchors.margins: 1
            fillMode: Image.PreserveAspectCrop
            asynchronous: true
            cache: true
            retainWhileLoading: true
            // Keep a scrub frame while the next frame loads, but never display
            // a retained image from the previous file on a recycled delegate.
            visible: root.readyPath === root.path
                     && root.readyIdentity === root.thumbnailIdentity
            // Decode at the size actually drawn, on the ratio of the screen this
            // window is on. Without the ratio, a 1.5x monitor shows an upscaled
            // tile and the whole grid reads as soft.
            sourceSize: Qt.size(Math.round(root.width), Math.round(root.height))
            // Let Image's size setter finish before enabling a new source.
            onSourceSizeChanged: Qt.callLater(root.updateThumbnailLayout)
            // "image://thumbs/<ratio>[@<seek%>][~<stamp>]<encoded path>". The
            // path is percent-encoded whole, so a '#', a '?' or a literal '%'
            // in a filename survives URL parsing; the provider decodes once.
            // The card can have dimensions before Image's sourceSize binding
            // catches up. Admit the first request only after that binding.
            source: !root.thumbnailLayoutReady || root.path === ""
                    || root.width <= 0 || root.height <= 0
                    ? ""
                    : "image://thumbs/" + root.thumbnailDpr
                      + (root.isVideo ? "@" + root.scrubPercent : "")
                      + "~" + encodeURIComponent(root.thumbnailIdentity)
                      + encodeURIComponent(root.path)
            smooth: true
            mipmap: true
            opacity: root.thumbnailReady ? 1 : 0
            layer.enabled: root.roundedThumbnail
            layer.smooth: true
            layer.effect: MultiEffect {
                maskEnabled: true
                maskSource: root.thumbnailMaskSource
                // A soft threshold antialiases the corner.
                maskThresholdMin: 0.5
                maskSpreadAtMin: 1.0
            }

            onStatusChanged: {
                if (status === Image.Ready) {
                    root.readyPath = root.path
                    root.readyIdentity = root.thumbnailIdentity
                    root.thumbnailReady = true
                }
            }

            Behavior on opacity { NumberAnimation { duration: 200; easing.type: Easing.OutQuad } }
        }

        Rectangle {
            id: thumbnailMask
            objectName: "captureThumbnailMask"
            anchors.fill: thumbnail
            visible: false
            radius: root.innerRadius
            layer.enabled: root.roundedThumbnail && root.sharedMask === null
            layer.smooth: true
        }

        // Failed decodes stay distinct from a thumbnail still being made.
        Text {
            anchors.centerIn: parent
            visible: !root.thumbnailReady
            objectName: "thumbnailPlaceholder"
            text: root.thumbnailFailed ? "Preview unavailable"
                  : root.isVideo ? "▶" : (root.isDocument ? "PDF" : "▦")
            font.family: Theme.fontFamily
            width: parent.width - 24
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.pixelSize: Math.round((root.thumbnailFailed ? 12 : 22) * Theme.textScale)
            color: Theme.mutedText
        }

        // Hidden entries stay legible but visibly set aside, so "show hidden"
        // does not just look like the filter failed.
        Rectangle {
            anchors.fill: parent
            visible: root.hiddenMark
            radius: frame.radius
            color: root.shade(Theme.background, 0.55)
        }

        // A short dark gradient keeps the metadata readable over every image
        // and theme without laying a slab across the picture. It is dark
        // enough under the text for white over a white picture.
        Rectangle {
            id: captionScrim
            objectName: "captureCaptionScrim"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            // The text's own height, plus a short fade above the top line.
            readonly property real textHeight: (root.noteText !== "" ? 66 : 46)
                                               + (Settings.showGridFilenames ? 20 : 0)
            readonly property real fade: 14
            height: textHeight + fade
            visible: root.thumbnailReady
            // The bottom corners follow the tile's, so the gradient stays
            // inside the picture in a rounded theme.
            bottomLeftRadius: frame.radius
            bottomRightRadius: frame.radius
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0) }
                GradientStop { position: captionScrim.fade / captionScrim.height; color: Qt.rgba(0, 0, 0, 0.62) }
                GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.75) }
            }
        }

        // A match far into the text would be cut off by eliding at the end,
        // so a long snippet is placed with the match in the middle of the
        // line and clipped at both ends.
        Item {
            id: noteLine
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: metadataRow.top
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.bottomMargin: 2
            height: noteLabel.implicitHeight
            clip: noteLabel.centred
            // A search match outranks the caption on the one line there is.
            // It shows before the thumbnail does: the text is why this tile
            // matched, and a slow or failed decode must not hide it.
            visible: root.noteText !== ""
            // [start, length] of the search term in the snippet, if found.
            readonly property var match: root.ocrSnippet !== "" && typeof Captures !== "undefined"
                                         ? Captures.snippetMatch(root.ocrSnippet) : []

            TextMetrics {
                id: beforeMatch
                font: noteLabel.font
                text: noteLine.match.length === 2 ? root.ocrSnippet.substring(0, noteLine.match[0]) : ""
            }
            TextMetrics {
                id: matchText
                font: noteLabel.font
                text: noteLine.match.length === 2
                      ? root.ocrSnippet.substr(noteLine.match[0], noteLine.match[1]) : ""
            }

            Text {
                id: noteLabel
                objectName: "captureSnippetLabel"
                readonly property bool centred: noteLine.match.length === 2
                                                && implicitWidth > noteLine.width
                width: centred ? implicitWidth : noteLine.width
                x: centred ? Math.max(noteLine.width - implicitWidth,
                                      Math.min(0, noteLine.width / 2 - beforeMatch.advanceWidth
                                                  - matchText.advanceWidth / 2))
                           : 0
                text: root.noteText
                elide: centred ? Text.ElideNone
                       : root.ocrSnippet === "" && root.folderLabel !== "" ? Text.ElideLeft : Text.ElideRight
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: root.thumbnailReady ? "#ffffff" : Theme.foreground
                opacity: 0.90
            }
        }

        Text {
            objectName: "captureFilenameLabel"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: metadataRow.top
            anchors.bottomMargin: Math.round((root.noteText !== "" ? 24 : 2) * Theme.textScale)
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            visible: Settings.showGridFilenames
            text: root.fileName
            elide: Text.ElideMiddle
            font.family: Theme.fontFamily
            font.pixelSize: Math.round(11 * Theme.textScale)
            color: root.thumbnailReady ? "#ffffff" : Theme.foreground
        }

        // Stars sit at the right end of the strip, so they read with the
        // time and size rather than competing with the picture. Where the
        // row of stars would push the size out, they shrink to "★4" first:
        // the size is what tells copies apart.
        TextMetrics {
            id: fullStars
            font: stars.font
            text: "★".repeat(root.rating)
        }
        Text {
            id: stars
            objectName: "captureStars"
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: 8
            visible: root.rating > 0
            readonly property bool compact: root.rating > 1 && root.sizeLabel !== ""
                && whenText.implicitWidth + 8 + sizeText.implicitWidth + 8 + fullStars.advanceWidth > metadataRow.width
            text: compact ? "★" + root.rating : "★".repeat(root.rating)
            font.pixelSize: Math.round(11 * Theme.textScale)
            color: root.thumbnailReady ? Theme.yellow : Theme.foreground
        }

        // The date leads when the tile is not from today. On a narrow tile the
        // size gives way first, then the date and time elide.
        Item {
            id: metadataRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: 8
            height: whenText.implicitHeight
            readonly property real room: Math.max(0, width - (stars.visible ? stars.implicitWidth + 8 : 0))

            // White over the scrim once the picture is up; theme text over the
            // bare frame before that, or on a light theme it would vanish.
            Text {
                id: whenText
                objectName: "captureWhenLabel"
                width: Math.min(implicitWidth, metadataRow.room)
                elide: Text.ElideRight
                text: root.dateShown && root.dateLabel !== "" ? root.dateLabel + " · " + root.timeLabel
                                                               : root.timeLabel
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                font.weight: Font.DemiBold
                color: root.thumbnailReady ? "#ffffff" : Theme.foreground
                opacity: 1
            }

            Text {
                id: sizeText
                objectName: "captureSizeLabel"
                x: whenText.width + 8
                visible: whenText.implicitWidth + 8 + implicitWidth <= metadataRow.room
                text: root.sizeLabel
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: root.thumbnailReady ? "#ffffff" : Theme.foreground
                opacity: 0.82
            }
        }

        // Kind marker. A recording needs to be tellable from a screenshot at a
        // glance, before any text is read, and a RAW file from its JPEG.
        Rectangle {
            objectName: "rawBadge"
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 8
            visible: root.rawFormat !== ""
            width: rawLabel.implicitWidth + 12
            height: rawLabel.implicitHeight + 6
            radius: 3
            color: Qt.rgba(0, 0, 0, 0.55)

            Text {
                id: rawLabel
                anchors.centerIn: parent
                text: root.rawFormat
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                font.weight: Font.DemiBold
                color: "#ffffff"
            }
        }

        Rectangle {
            objectName: "looserMatchBadge"
            anchors.top: parent.top
            anchors.topMargin: root.rawFormat !== "" ? 34 : 8
            anchors.right: parent.right
            anchors.rightMargin: 8
            visible: root.looserMatch
            width: looserLabel.implicitWidth + 12
            height: looserLabel.implicitHeight + 6
            radius: 3
            color: Qt.rgba(0, 0, 0, 0.55)

            Text {
                id: looserLabel
                anchors.centerIn: parent
                text: "Looser match"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: "#ffffff"
            }
            ThemedToolTip {
                owner: parent
                requested: looserHover.hovered
                text: "Matches one picture in this set, not all of them"
                delay: 500
            }
            HoverHandler { id: looserHover }
        }

        Rectangle {
            objectName: "pdfBadge"
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 8
            visible: root.isDocument
            width: pdfLabel.implicitWidth + 12
            height: pdfLabel.implicitHeight + 6
            radius: 3
            color: Qt.rgba(0, 0, 0, 0.55)

            Text {
                id: pdfLabel
                anchors.centerIn: parent
                text: "PDF"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                font.weight: Font.DemiBold
                color: "#ffffff"
            }
        }

        Rectangle {
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 8
            visible: root.isVideo
            width: badge.implicitWidth + 12
            height: badge.implicitHeight + 6
            radius: 3
            color: Qt.rgba(0, 0, 0, 0.55)

            Text {
                id: badge
                anchors.centerIn: parent
                text: (scrubTimer.running ? "◉ " : "▶ ") + root.kindLabel
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: "#ffffff"
            }
        }

        Text {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.margins: 8
            visible: root.favorite
            text: "★"
            font.pixelSize: Math.round(15 * Theme.textScale)
            color: Theme.yellow
            style: Text.Outline
            styleColor: Qt.rgba(0, 0, 0, 0.6)
        }

        // Multi-select checkbox. Only present once selection is under way or the
        // card is hovered, so the resting grid stays pictures rather than chrome.
        Rectangle {
            id: checkBox
            Accessible.ignored: true
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.margins: 7
            visible: root.selectionMode || hover.hovered
            width: 18
            height: 18
            radius: 3
            // Unchecked is an outline, not a filled box: white with a dark
            // halo reads as empty over a light picture and a dark one, in a
            // light theme and a dark one.
            color: root.checked ? Theme.accent : Qt.rgba(0, 0, 0, 0.12)
            border.width: root.checked ? 1 : 1.5
            border.color: root.checked ? Theme.accent : Qt.rgba(1, 1, 1, 0.95)

            Rectangle {
                objectName: "captureCheckboxHalo"
                anchors.fill: parent
                anchors.margins: -1.5
                z: -1
                visible: !root.checked
                radius: parent.radius + 1.5
                color: "transparent"
                border.width: 1.5
                border.color: Qt.rgba(0, 0, 0, 0.38)
            }

            Text {
                anchors.centerIn: parent
                visible: root.checked
                text: "✓"
                font.pixelSize: Math.round(11 * Theme.textScale)
                font.weight: Font.Bold
                color: Theme.background
            }
        }

        // Count badge, drawn only while a multi-file drag is being captured, so
        // the drag image says how many files are leaving.
        Rectangle {
            anchors.centerIn: parent
            visible: root.dragging && root.dragPaths.length > 1
            width: dragCount.implicitWidth + 24
            height: dragCount.implicitHeight + 14
            radius: height / 2
            color: Theme.accent

            Text {
                id: dragCount
                anchors.centerIn: parent
                text: root.dragPaths.length + " files"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(13 * Theme.textScale)
                font.weight: Font.Bold
                color: Theme.background
            }
        }

        // Keep the current/checked outline above the thumbnail and metadata
        // strip. A Rectangle's own border is painted below its children, which
        // let the bottom strip cover the lower edge of the selection.
        Rectangle {
            anchors.fill: parent
            z: 20
            color: "transparent"
            radius: Theme.cornerRadius
            border.width: root.selected || root.checked ? 2 : 0
            border.color: root.checked ? Theme.accent : root.shade(Theme.accent, 0.75)
        }

        HoverHandler { id: hover }

        TapHandler {
            acceptedButtons: Qt.LeftButton
            acceptedModifiers: Qt.NoModifier
            onSingleTapped: function (eventPoint) {
                const checkboxPoint = checkBox.mapFromItem(frame, eventPoint.position)
                if (root.selectionMode || checkBox.contains(checkboxPoint)) {
                    root.toggleChecked()
                } else {
                    root.activated()
                }
            }
            onDoubleTapped: root.chosen()
            // Touch has no hover, so no checkbox; a long press selects instead.
            onLongPressed: root.toggleChecked()
        }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            acceptedModifiers: Qt.ShiftModifier
            // Every click counts, however quickly it follows the last one.
            onTapped: root.extendRequested()
        }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            acceptedModifiers: Qt.ControlModifier
            onTapped: root.toggleRequested()
        }

        // Right click goes straight to the actions, which is what a right
        // click on a file means everywhere else on the desktop.
        TapHandler {
            acceptedButtons: Qt.RightButton
            onSingleTapped: function(point) {
                const at = frame.mapToItem(null, point.position.x, point.position.y)
                root.contextRequested(at.x, at.y)
            }
        }
    }
}
