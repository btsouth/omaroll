import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtMultimedia
import Omaroll

// The quick viewer: what a picture or a video opens into from the file
// manager. The media fills the window and the controls stay out of the way
// until the pointer moves. Organising, matting, correcting and the rest of the
// workbench belong to the library, one key away.
ApplicationWindow {
    id: root
    readonly property bool tooltipsBlocked: root.blockingActionOpen
    property bool keyboardNavigation: false
    TapHandler { acceptedButtons: Qt.AllButtons; onPressedChanged: if (pressed) root.keyboardNavigation = false }


    width: 1180
    height: 780
    // Small enough for a small picture's window, which keeps its shape.
    minimumWidth: 320
    minimumHeight: 240
    // Shown from C++ once the first file is set and the window is sized.
    visible: false
    // The file, then the app. Qt appends the app name to any title that does
    // not already end with it, so this is also the whole title a compositor
    // sees. The library's is "Omaroll" alone, so a rule matching the whole
    // title against ".* · Omaroll" floats this window and leaves the library
    // tiled.
    // A viewer opened beside another maps under the plain title so that rule
    // leaves it tiled, then takes its own; see HyprlandPlacement.
    title: Session.fileName !== "" && !root.mapTiled ? Session.fileName + " · Omaroll" : "Omaroll"
    readonly property var presentation: videoSurface.item
        ? Settings.videoPresentation(videoSurface.item) : null
    property bool mapTiled: false
    // With several viewers open, messages that belong to no viewer in
    // particular appear only in the one used last.
    property bool frontmost: true
    // Only one viewer's video is heard: the one used last. The others keep
    // playing silently, and the saved mute setting is left alone.
    property bool audible: true
    // The window paints nothing; the canvas below carries the theme's alpha,
    // as the library's does, and the picture itself is always drawn opaque.
    color: "transparent"

    // How long the pointer may rest before the controls fade.
    property int chromeTimeout: 2200
    property bool pointerActive: false
    // Renders and tests hold the controls up regardless of the pointer.
    property bool chromePinned: false
    property bool infoOpen: false
    property bool slideshowRunning: false
    readonly property bool blockingActionOpen: actionMenu.visible || confirm.visible
                                              || permanentConfirm.visible || editorChooser.visible || shortcutHelp.visible
                                              || renameSheet.visible || folderPicker.visible
    onBlockingActionOpenChanged: {
        if (root.blockingActionOpen) {
            root.focusBeforePrompt = root.focusOutsidePrompts
            slideshowTimer.stop()
        } else {
            Qt.callLater(root.resumeSlideshow)
        }
    }
    property bool videoPausedForRender: false
    property int visibilityBeforeFullScreen: Window.Windowed
    readonly property bool fullScreen: root.visibility === Window.FullScreen
    property string status: ""
    property string videoError: ""
    property string loadedMediaPath: ""
    property string loadedMediaVersion: ""
    property bool reloadingVideo: false
    readonly property bool imageError: Session.pictureError !== ""
                                       || (stillLoader.item !== null
                                           && stillLoader.item.status === Image.Error)
    // A video error leaves nothing to watch only when no frame is presenting:
    // the file did not open, or playback stopped. An audio track that fails
    // while pictures still arrive keeps the controls and is said as a notice.
    readonly property bool videoUnplayable: Session.isVideo && root.videoError !== ""
        && !(!!root.presentation && root.presentation.ready && !!root.player
             && root.player.playbackState !== MediaPlayer.StoppedState)
    // Something of this file is on the stage, which the header's dark scrim
    // and light text are drawn for. Over an empty stage the header takes the
    // theme's colours instead.
    // A poster still loading counts, so the header doesn't flash on the way
    // to a video.
    readonly property bool stageShowsMedia: Session.isVideo
        ? videoOutput.visible || (videoPoster.visible && (videoPoster.status === Image.Ready
                                                          || videoPoster.status === Image.Loading))
        : Session.path !== "" && !root.imageError
    readonly property string playbackError: Session.isVideo ? (root.videoUnplayable ? root.videoError : "")
        : root.imageError ? (Session.isAnimated ? "Could not display this animation"
                             : Session.pictureError !== "" ? Session.pictureError
                             : "Could not display this picture")
        : ""
    // Why, once the session has read the file: a title naming the cause and
    // a sentence about it. Until then the plain message above.
    readonly property bool failureKnown: Session.pictureFailure.title !== undefined
                                         && (!Session.isVideo || root.videoUnplayable)
    readonly property string errorTitle: root.failureKnown ? Session.pictureFailure.title
                                                           : root.playbackError
    readonly property string errorDetail: root.failureKnown ? Session.pictureFailure.detail : ""
    readonly property string errorCause: root.failureKnown ? Session.pictureFailure.cause : ""
    // Each failed file is looked at once, including a replacement at the
    // same name.
    readonly property string failedPicture: root.imageError && !Session.isVideo
                                            ? Session.path + "\n" + Session.contentVersion : ""
    onFailedPictureChanged: if (root.failedPicture !== "") Session.diagnosePicture()
    // A video the player could not open is looked at the same way.
    onVideoErrorChanged: {
        if (root.videoError === "" || !Session.isVideo) return
        Session.diagnoseVideo(root.videoError)
        Qt.callLater(root.noteRecoverableVideoError)
    }
    function noteRecoverableVideoError() {
        if (root.videoError !== "" && !root.videoUnplayable && root.visible && root.frontmost)
            root.say(root.videoError)
    }

    // A still is fitted until it is zoomed; viewScale is then the logical
    // size of one source pixel. Zero means "fit".
    property string fitMode: "fit"
    property real viewScale: 0
    property int viewRotation: 0
    // Mirrored for viewing, across the screen after the turn, so Shift+H
    // always swaps left and right as shown. At most one is on: both at once
    // are a half turn, kept as one. Reset with the turn on the next file.
    property bool viewFlipHorizontal: false
    property bool viewFlipVertical: false
    readonly property bool viewTransformed: root.viewRotation !== 0 || root.viewFlipHorizontal
                                            || root.viewFlipVertical
    readonly property string viewCopyKind: root.viewRotation !== 0
                                           && (root.viewFlipHorizontal || root.viewFlipVertical)
                                           ? "rotated and flipped"
                                           : root.viewRotation !== 0 ? "rotated" : "flipped"
    // Short enough for the menu's width.
    readonly property string viewCopyLabel: root.viewRotation !== 0 ? "Save rotated copy"
        : root.viewTransformed ? "Save flipped copy" : "Rotate or flip to save a copy"
    // What the view shows can be saved as a copy: a still the editor writes,
    // so not a camera raw or an animation, which would lose its frames.
    readonly property bool canSaveViewCopy: root.viewTransformed && !Session.isVideo
                                            && !Session.isRaw && !Session.isAnimated
                                            && !root.imageError && Session.path !== ""
    property int viewCopyJob: 0
    property int viewCopySerial: -1
    // The file the copy is of, which the window may have stepped away from
    // by the time it is saved.
    property string viewCopySource: ""
    property string viewCopyDescription: ""
    readonly property bool savingViewCopy: root.viewCopyJob > 0
    // Read straight off the loaded image, so a picture that arrives from the
    // cache in the same turn as the file change can never be sized as the
    // previous one.
    readonly property size loadedSize: stillLoader.item !== null
                                       && stillLoader.item.status === Image.Ready
                                       ? Qt.size(stillLoader.item.implicitWidth,
                                                 stillLoader.item.implicitHeight)
                                       : Qt.size(0, 0)
    // A camera raw shows the camera's preview, which can be smaller than the
    // raw. Measured by the raw instead, actual size and the details mean the
    // raw's pixels and the preview stretches over them, unless the two
    // disagree on shape, as a preview cropped differently would. A very large
    // picture is shown the same way, from a copy the size of the screen.
    readonly property size measuredSize: Session.isRaw ? Session.rawSize : Session.fullSize
    readonly property bool measured: root.loadedSize.width > 0
        && root.measuredSize.width > 0 && root.measuredSize.height > 0
        && Math.abs(root.measuredSize.width / root.measuredSize.height
                    / (root.loadedSize.width / root.loadedSize.height) - 1) < 0.02
    readonly property real sourceWidth: root.measured ? root.measuredSize.width
                                                      : root.loadedSize.width
    readonly property real sourceHeight: root.measured ? root.measuredSize.height
                                                       : root.loadedSize.height
    // Once that preview would be drawn larger than its own pixels, the raw is
    // demosaiced in the background and laid over it. A preview the size of
    // the raw, as most cameras write, never needs it. A large picture loads
    // its full resolution the same way when there is memory for it.
    readonly property url detailSource: Session.isRaw ? Session.rawUrl : Session.detailUrl
    readonly property bool enlargedPastCopy: root.measured && root.imageReady
        && root.loadedSize.width < root.measuredSize.width * 0.9
        && root.effectiveScale * root.dpr * root.measuredSize.width > root.loadedSize.width * 1.05
    readonly property bool detailWanted: root.enlargedPastCopy && root.detailSource.toString() !== ""
    // Zoomed past the copy with no full resolution to load: say why, once.
    readonly property bool detailMissing: root.enlargedPastCopy && Session.reduced
                                          && !Session.areas && Session.detailUrl.toString() === ""
    onDetailMissingChanged: {
        if (root.detailMissing && Session.pictureNote !== "") root.say(Session.pictureNote)
    }
    // The file whose full decode last arrived, kept so zooming back out and
    // in again does not drop it and decode it twice.
    property string detailPath: ""
    readonly property bool stillReady: Session.pictureError !== ""
                                       || (stillLoader.item !== null
                                           && (stillLoader.item.status === Image.Ready
                                               || stillLoader.item.status === Image.Error))
    property bool animationPlaying: true

    // Video, created on the first recording so browsing pictures never starts
    // the multimedia backend.
    readonly property var player: playerLoader.item
    // What the player opens. Since Qt 6.12 the player stops on every write to
    // its source, even of the same file, so it only follows this property,
    // which changes when the file does. A binding on the player itself is
    // rewritten whenever the session notifies, which cancels autoplay.
    readonly property url videoSource: root.mediaWanted && Session.isVideo && !root.reloadingVideo
                                       ? Session.url : ""
    // Set from C++ for the moment before the window is shown, so a video's
    // player and poster get their file before the window maps rather than
    // after its first frame (ViewerWindows::show).
    property bool opening: false
    readonly property bool mediaWanted: root.visible || root.opening
    // Whether the window has drawn since it was shown. Qt builds a video's
    // decoders on this thread when playback starts, so a file that opens
    // before the first frame waits for it rather than holding the window
    // back. Cleared and set from C++ (ViewerWindows::show).
    property bool framed: true
    onFramedChanged: if (root.framed && root.player) root.player.releaseStart()
    // Whether this window has moved past the file it opened with. That
    // first picture is simply there, as in imv; later ones that had to be
    // read fade in.
    property bool pictureShown: false
    readonly property bool playing: player !== null
                                    && player.playbackState === MediaPlayer.PlayingState
    property bool resumeAvailable: false
    property real resumePosition: 0
    property bool resumePending: false
    property bool loopVideo: false
    property var subtitleFiles: []
    property string externalSubtitle: ""
    property int subtitleChoice: 0
    // The embedded track chosen here, -1 for none. Kept beside the player's
    // own, which does not always say when it changes.
    property int subtitleTrack: -1
    property int subtitleOffsetMs: 0
    readonly property bool hasAudioChoices: root.player && root.player.audioTracks.length > 1
    readonly property string subtitleText: {
        void Subtitles.revision
        if (externalSubtitle !== "" && player)
            return Subtitles.textAt(externalSubtitle, Math.round(player.position) - root.subtitleOffsetMs)
        // Off: nothing, even if the player still holds the last cue it drew.
        if (root.subtitleTrack < 0) return ""
        return root.presentation ? root.presentation.subtitleText : ""
    }

    readonly property bool favorite: { void root.marksVersion; return Settings.isFavorite(Session.path) }
    readonly property int rating: { void root.marksVersion; return Settings.rating(Session.path) }
    property int marksVersion: 0

    readonly property real dpr: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    readonly property bool sideways: root.viewRotation === 90 || root.viewRotation === 270
    readonly property real rotatedWidth: root.sideways ? root.sourceHeight : root.sourceWidth
    readonly property real rotatedHeight: root.sideways ? root.sourceWidth : root.sourceHeight
    // Fitted to the window, scaling a small picture up the way imv and mpv do,
    // but never past four source pixels per screen pixel, where an icon would
    // turn to mush. Actual size is one key away.
    readonly property real fitScale: root.rotatedWidth > 0 && root.rotatedHeight > 0
        ? Math.min(stage.width / root.rotatedWidth, stage.height / root.rotatedHeight, 4 / root.dpr)
        : 0
    readonly property real fittedScale: root.fitMode === "width"
        ? Math.min(stage.width / Math.max(1, root.rotatedWidth), 4 / root.dpr)
        : root.fitMode === "fill" && root.rotatedWidth > 0 && root.rotatedHeight > 0
        ? Math.min(Math.max(stage.width / root.rotatedWidth, stage.height / root.rotatedHeight),
                   4 / root.dpr)
        : (root.fitMode === "shrink" || !Settings.enlargeSmallPictures)
          ? Math.min(root.fitScale, root.actualScale) : root.fitScale
    readonly property real actualScale: 1 / root.dpr
    readonly property real effectiveScale: root.viewScale > 0 ? root.viewScale : root.fittedScale
    readonly property real displayWidth: root.rotatedWidth * root.effectiveScale
    readonly property real displayHeight: root.rotatedHeight * root.effectiveScale
    readonly property int zoomPercent: Math.round(root.effectiveScale * root.dpr * 100)
    // Past 200%, pixels are drawn as squares rather than blended.
    readonly property bool pixelated: root.effectiveScale * root.dpr >= 2
    readonly property bool imageReady: root.visible && !Session.isVideo && root.stillReady
                                       && root.sourceWidth > 0

    // Keyboard focus is on one of the controls, reached with Tab, rather than
    // on the picture. The controls stay up while it is there.
    // Remembered while the window is inactive, when nothing has active focus,
    // so the focused control is not hidden from under the keyboard.
    property Item keyboardFocusItem: null
    onActiveFocusItemChanged: {
        if (root.activeFocusItem !== null) root.keyboardFocusItem = root.activeFocusItem
        // Only the window's own controls and the picture: a prompt can take
        // the keyboard before blockingActionOpen has caught up with it.
        if (root.activeFocusItem !== null && !root.blockingActionOpen
                && (root.activeFocusItem === keys || root.focusInside(root.activeFocusItem)
                    || resumeRow.activeFocusInside))
            root.focusOutsidePrompts = root.activeFocusItem
        Qt.callLater(root.reclaimFocus)
    }
    // The control that had the keyboard before a prompt, sheet or menu took
    // it. It gets the keyboard back when that closes, if it is still there;
    // otherwise the picture does. Taken as the prompt opens: while it
    // closes, focus passes through other items first.
    property Item focusOutsidePrompts: null
    // Set as the resume prompt goes with the keyboard on it, until the key
    // that answered it is let go (ViewerKeys).
    property bool promptKeyHeld: false
    property Item focusBeforePrompt: null
    function restoreFocusAfterPrompt() {
        const at = root.focusBeforePrompt
        // A resume prompt still showing gets the keyboard back, on the
        // choice that had it, so Enter answers it rather than opening the
        // library.
        if (resumePrompt.visible && !root.sheetOpen) {
            (at === restartButton ? restartButton : resumeButton).forceActiveFocus(Qt.OtherFocusReason)
        } else if (at && at !== keys && at.visible && at.enabled && root.focusInside(at)) {
            at.forceActiveFocus(Qt.OtherFocusReason)
        } else {
            keys.forceActiveFocus()
        }
    }
    readonly property bool controlsFocused: root.keyboardFocusItem !== null
                                            && root.keyboardFocusItem !== keys
                                            && root.focusInside(root.keyboardFocusItem)
    function focusInside(item) {
        for (let at = item; at; at = at.parent) {
            if (at === chrome || at === errorState || at === infoPanel || at === toast) return true
        }
        return false
    }
    // Tab and Shift+Tab: through the visible controls in order, then back to
    // the picture, where every shortcut works.
    function moveFocus(forward) {
        root.revealChrome()
        const from = root.activeFocusItem !== null ? root.activeFocusItem : keys
        let next = from.nextItemInFocusChain(forward)
        for (let guard = 0; next && next !== keys && !root.focusInside(next) && guard < 64; ++guard) {
            next = next.nextItemInFocusChain(forward)
        }
        (next ? next : keys).forceActiveFocus(Qt.TabFocusReason)
    }
    // A focused control that is hidden or switched off would keep Space and
    // Enter, or leave the keyboard on the window itself where no key works.
    // The picture takes it back. Popups keep their own focus.
    function reclaimFocus() {
        if (!root.visible || !root.active) return
        const at = root.activeFocusItem
        if (at === keys) return
        let lost = at === null || !at.visible || !at.enabled
        for (let up = keys.parent; up && !lost; up = up.parent) {
            if (up === at) lost = true
        }
        if (lost) keys.forceActiveFocus()
    }
    Connections {
        target: root.activeFocusItem
        ignoreUnknownSignals: true
        function onVisibleChanged() { Qt.callLater(root.reclaimFocus) }
        function onEnabledChanged() { Qt.callLater(root.reclaimFocus) }
    }

    readonly property bool chromeShown: root.chromePinned || root.pointerActive || root.infoOpen
                                        || root.controlsFocused
                                        || shortcutHelp.visible
                                        || actionMenu.visible || confirm.visible || permanentConfirm.visible || editorChooser.visible
                                        || renameSheet.visible
                                        || header.hovered || transport.hovered
                                        || previousButton.hovered || nextButton.hovered
                                        || toolbar.hovered || filmstrip.hovered
                                        || transport.scrubbing
                                        || (Session.isVideo && !root.playing && !root.slideshowRunning)
    readonly property bool pointerHidden: !root.chromeShown
                                          && (root.playing || root.fullScreen || root.slideshowRunning)

    // The folder's order, remembered across launches. Set before any file
    // opens, since the window is made first.
    Binding { target: Session; property: "sortOrder"; value: Settings.viewerSort }
    Binding { target: Session; property: "sortReversed"; value: Settings.viewerSortReversed }

    readonly property bool choosingEditor: editorChooser.visible
    // A sheet with its own keys: the viewer's shortcuts wait until it closes.
    readonly property bool sheetOpen: editorChooser.visible || renameSheet.visible || folderPicker.visible
    function showShortcutHelp() { shortcutHelp.open() }
    function showActionMenu() { actionMenu.popup(stage, stage.width / 2, stage.height / 2) }

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    // The theme's surface is pale, as in Catppuccin Latte.
    readonly property bool lightSurround: Osd.luminance(Theme.surfaceBackground) > 0.4
    // Behind a picture or video the surround is dark in every theme, like the
    // toolbar and scrims: a pale letterbox fights the picture and is cut off
    // by the dark top scrim. An empty or failed stage keeps the theme's
    // surface, as the header does. The theme's alpha still applies.
    readonly property bool darkBackdrop: root.lightSurround && root.stageShowsMedia
    readonly property color backdropTint: root.darkBackdrop ? Osd.backdrop : Theme.surfaceBackground

    function say(message) {
        root.status = message
        root.undoId = 0
        statusTimer.interval = 2600
        statusTimer.restart()
    }

    // A result that can be taken back: the toast offers Undo for a while,
    // as long as nothing newer has joined the undo history.
    property int undoId: 0
    function sayUndoable(message, id) {
        root.say(message)
        root.undoId = id
        if (id > 0) {
            statusTimer.interval = 6000
            statusTimer.restart()
        }
    }

    // Ctrl+Z and the toast's Undo: whatever happened last, marks or Trash.
    function undo() {
        if (!Settings.canUndo()) return
        const message = Settings.undo()
        if (message !== "") root.say(message)
    }

    // Called by the opt-in startup trace, before scene synchronization.
    function startupReadiness() {
        // A picture counts once it is fully opaque, not as its fade starts.
        if (root.imageReady && stillLoader.opacity >= 1 && !fadeIn.running) return 2
        const poster = Session.isVideo && videoPoster.visible && videoPoster.status === Image.Ready
        return (Session.isVideo && root.player && root.player.hasVideo ? 2 : 0)
            | (poster ? 8 : 0) | (Session.isVideo && videoOutput.visible ? 16 : 0)
    }

    function revealChrome() {
        root.pointerActive = true
        chromeTimer.restart()
    }

    function setFullScreen(enabled) {
        if (enabled === root.fullScreen) {
            return
        }
        if (enabled) {
            root.visibilityBeforeFullScreen = root.visibility
            root.visibility = Window.FullScreen
        } else {
            root.visibility = root.visibilityBeforeFullScreen === Window.FullScreen
                              ? Window.Windowed : root.visibilityBeforeFullScreen
        }
    }

    // Fill stays on for this window until asked again, so stepping through a
    // folder in a tile keeps covering it.
    function resetView() {
        zoomAnimation.stop()
        root.fitMode = root.fitMode === "fill" ? "fill" : "fit"
        root.viewScale = 0
        root.viewRotation = 0
        root.viewFlipHorizontal = false
        root.viewFlipVertical = false
        still.contentX = 0
        still.contentY = 0
        root.keepFillCentred()
    }

    // Zoom eases toward a goal rather than jumping. Each wheel notch, key,
    // button or double click moves the goal, and the picture follows it over
    // a short curve around the same point, so whatever is under the pointer
    // stays under it. Without a point, around the centre. A pinch follows the
    // fingers directly instead.
    property real zoomGoal: 0
    property point zoomAnchor: Qt.point(0, 0)
    property real easedScale: 0
    readonly property bool zooming: zoomAnimation.running

    function zoomTo(target, x, y, instant) {
        if (Session.isVideo || root.fitScale <= 0) {
            return
        }
        // Out as far as the fitted size, or the real size when a small
        // picture is scaled up to fit; in to 32 pixels per source pixel.
        const minimum = Math.min(root.fitScale, root.actualScale)
        const maximum = Math.max(root.fitScale * 2, 32 / root.dpr)
        root.zoomGoal = Math.max(minimum, Math.min(maximum, target))
        root.zoomAnchor = Qt.point(x === undefined ? still.width / 2 : x,
                                   y === undefined ? still.height / 2 : y)
        zoomBadge.flash()
        zoomAnimation.stop()
        if (instant === true) {
            root.applyScale(root.zoomGoal, root.zoomAnchor.x, root.zoomAnchor.y)
            root.settleZoom()
            return
        }
        zoomAnimation.from = root.effectiveScale
        zoomAnimation.to = root.zoomGoal
        zoomAnimation.start()
    }

    // Notches that arrive while the picture is still moving add to the goal,
    // not to wherever the picture happens to be on the way.
    function zoomBy(factor, x, y, instant) {
        const base = zoomAnimation.running ? root.zoomGoal : root.effectiveScale
        root.zoomTo(base * factor, x, y, instant)
    }

    function fitToWindow() {
        if (Session.isVideo || !root.imageReady) return
        root.viewScale = root.effectiveScale
        root.fitMode = "fit"
        root.zoomTo(root.fittedScale)
    }

    function setFitMode(mode) {
        if (Session.isVideo || !root.imageReady) return
        zoomAnimation.stop()
        root.fitMode = mode
        root.viewScale = 0
        still.contentX = 0
        still.contentY = 0
        zoomBadge.flash()
    }

    // Fill covers the window, cropping the edges that do not fit, centred.
    // Asking again goes back to fitting the whole picture.
    function toggleFill() {
        if (Session.isVideo || !root.imageReady) return
        if (root.fitMode === "fill" && root.viewScale === 0) {
            root.setFitMode("fit")
            return
        }
        root.setFitMode("fill")
        root.centreView()
    }

    function keepFillCentred() {
        if (root.fitMode === "fill" && root.viewScale === 0) Qt.callLater(root.centreView)
    }

    function centreView() {
        still.contentX = Math.max(0, (still.contentWidth - still.width) / 2)
        still.contentY = Math.max(0, (still.contentHeight - still.height) / 2)
    }

    function panImage(dx, dy) {
        if (Session.isVideo || root.effectiveScale <= root.fitScale * 1.001) return
        still.cancelFlick()
        still.contentX = Math.max(0, Math.min(still.contentWidth - still.width, still.contentX + dx))
        still.contentY = Math.max(0, Math.min(still.contentHeight - still.height, still.contentY + dy))
    }

    function copyPath(nameOnly) {
        const path = Session.deletionPath
        const text = nameOnly ? path.slice(path.lastIndexOf("/") + 1) : path
        if (text === "") return
        root.say(Actions.copyPlainText(text) ? (nameOnly ? "File name copied" : "Path copied")
                                            : "Could not copy text")
    }

    // One step of a zoom: the new scale, with the point under the anchor kept
    // where it was.
    function applyScale(scale, px, py) {
        const before = root.effectiveScale
        if (before <= 0) {
            return
        }
        const boxX = (still.contentX + px - frame.x) / before
        const boxY = (still.contentY + py - frame.y) / before
        root.viewScale = scale
        still.contentX = Math.max(0, Math.min(still.contentWidth - still.width,
                                              frame.x + boxX * scale - px))
        still.contentY = Math.max(0, Math.min(still.contentHeight - still.height,
                                              frame.y + boxY * scale - py))
    }

    // Arriving back at the fitted size goes back to following the window.
    function settleZoom() {
        if (Math.abs(root.viewScale - root.fittedScale) <= root.fittedScale * 0.001) {
            root.viewScale = 0
        }
    }

    NumberAnimation {
        id: zoomAnimation
        target: root
        property: "easedScale"
        duration: 180
        easing.type: Easing.OutCubic
        onFinished: root.settleZoom()
    }
    onEasedScaleChanged: {
        if (zoomAnimation.running) {
            root.applyScale(root.easedScale, root.zoomAnchor.x, root.zoomAnchor.y)
        }
    }

    function showActualSize(x, y) {
        if (Session.isVideo || !root.imageReady) return
        root.viewScale = root.effectiveScale
        root.fitMode = "fit"
        root.zoomTo(root.actualScale, x, y)
    }

    function toggleActualSize() {
        if (root.viewScale > 0
                && Math.abs(root.viewScale - root.actualScale) <= root.actualScale * 0.001) {
            root.fitToWindow()
        } else {
            root.showActualSize()
        }
    }

    // The toolbar's 1:1 / Fit button.
    function toggleFit() {
        if (root.viewScale > 0 || root.fitMode !== "fit") {
            root.fitToWindow()
        } else {
            root.showActualSize()
        }
    }

    function rotate(clockwise) {
        if (Session.isVideo || root.imageError) {
            return
        }
        // Under one mirror the picture turns the other way, so a clockwise
        // press still turns what is on screen clockwise.
        const mirrored = root.viewFlipHorizontal !== root.viewFlipVertical
        root.viewRotation = (root.viewRotation + (clockwise !== mirrored ? 90 : 270)) % 360
        zoomAnimation.stop()
        root.viewScale = 0
    }

    // Mirror the view, keeping the same part of a zoomed picture on screen.
    function flip(horizontal) {
        if (Session.isVideo || root.imageError) {
            return
        }
        still.cancelFlick()
        if (horizontal) {
            root.viewFlipHorizontal = !root.viewFlipHorizontal
            still.contentX = Math.max(0, still.contentWidth - still.width - still.contentX)
        } else {
            root.viewFlipVertical = !root.viewFlipVertical
            still.contentY = Math.max(0, still.contentHeight - still.height - still.contentY)
        }
        if (root.viewFlipHorizontal && root.viewFlipVertical) {
            root.viewFlipHorizontal = false
            root.viewFlipVertical = false
            root.viewRotation = (root.viewRotation + 180) % 360
        }
    }

    // A copy of what the view shows, beside the original, which stays as it
    // is. The copy then opens here, next to it.
    function saveViewCopy() {
        if (root.savingViewCopy) return
        if (!root.canSaveViewCopy) {
            if (!Session.isVideo && !root.viewTransformed) root.say("Rotate or flip the picture first")
            else if (Session.isRaw) root.say("Camera raws are not corrected here")
            else if (Session.isAnimated) root.say("Animations are not saved turned here")
            return
        }
        root.viewCopySerial = Session.openSerial()
        root.viewCopySource = Session.path
        root.viewCopyDescription = root.viewCopyKind
        root.viewCopyJob = ImageEdit.nextJobId()
        // A link's copy goes beside the link, in the folder being browsed.
        ImageEdit.saveViewCopy(Session.path, root.viewRotation / 90, root.viewFlipHorizontal,
                               root.viewFlipVertical, root.viewCopyJob, Session.deletionPath)
    }

    function fileNameOf(path) {
        return path.substring(path.lastIndexOf("/") + 1)
    }

    Connections {
        target: ImageEdit
        function onViewCopySaved(outputPath, note, jobId) {
            if (jobId !== root.viewCopyJob) return
            root.viewCopyJob = 0
            const shown = Session.showSaved(outputPath, root.viewCopySource, root.viewCopySerial)
            const saved = "Saved a " + root.viewCopyDescription + " copy"
            root.say((shown === "shown" ? saved + " beside the original"
                      : shown === "listed" ? saved + " of " + root.fileNameOf(root.viewCopySource)
                                             + " beside it"
                      : saved + " to " + outputPath)
                     + (note !== "" ? ". " + note : ""))
            if (note !== "") {
                statusTimer.interval = 5000
                statusTimer.restart()
            }
        }
        function onFailed(message, jobId) {
            if (jobId !== root.viewCopyJob) return
            root.viewCopyJob = 0
            root.say(message)
        }
    }

    // The file on screen, dragged into another app as the file itself: the
    // same data a library tile carries. Ctrl+drag on the picture or a plain
    // drag on the title starts it, so a plain drag still pans.
    readonly property var dragMimeData: Session.path !== "" ? Actions.fileDragData([Session.path]) : ({})
    property bool draggingOut: false
    function startFileDrag(handler) {
        if (Session.path === "" || root.draggingOut) return
        root.draggingOut = true
        const source = Session.isVideo ? videoOutput : frame
        const edge = 160
        const wide = source.width >= source.height
        const size = wide ? Qt.size(edge, Math.max(1, Math.round(edge * source.height / Math.max(1, source.width))))
                          : Qt.size(Math.max(1, Math.round(edge * source.width / Math.max(1, source.height))), edge)
        const begin = function (url) {
            // The grab is asynchronous; a release before it lands is no drag.
            if (!handler.active) {
                root.draggingOut = false
                return
            }
            if (url !== undefined) fileDrag.Drag.imageSource = url
            fileDrag.Drag.hotSpot = Qt.point(size.width / 2, size.height / 2)
            fileDrag.Drag.active = true
        }
        if (!source.visible || source.width < 1 || source.height < 1
                || !source.grabToImage(function (result) { begin(result.url) }, size)) {
            begin(undefined)
        }
    }
    function finishFileDrag() {
        root.draggingOut = false
        // The release that ended the drag went to the drop target, so the
        // handlers would otherwise stay active and miss the next drag.
        for (const handler of [stageFileDrag, titleFileDrag]) {
            handler.enabled = false
            handler.enabled = true
        }
    }

    // Files dropped here open here, as from the file manager, with a note
    // naming any skipped; each folder, and a document, goes to the library.
    function openDropped(urls) {
        const result = Session.openDropped(urls)
        if (result.error !== undefined) {
            root.say(result.error)
            return
        }
        if (result.handOff === true) Actions.openFiles(result.paths)
        for (const folder of result.folders) Actions.openFiles([folder])
        if (result.note !== "") root.say(result.note)
    }

    function step(direction) {
        slideshowTimer.stop()
        if (root.slideshowRunning) {
            root.stepSlideshow(direction)
            return
        }
        if (!Session.step(direction)) {
            root.say("This is the only file here")
        }
    }

    // The slideshow waits for each picture to be on screen before timing it.
    function armSlideshow() {
        if (root.slideshowRunning && !root.blockingActionOpen && !Session.isVideo && root.stillReady) {
            slideshowTimer.restart()
        }
    }
    onStillReadyChanged: root.armSlideshow()

    function playVideo() {
        // A file that failed stays stopped; mpv (P) may still play it.
        if (!root.player || root.videoUnplayable) return
        if (root.resumeAvailable) root.resumeVideo()
        else root.player.play()
    }

    function togglePlayback() {
        if (Session.isVideo && root.player) {
            if (root.videoUnplayable) return
            if (root.resumeAvailable) {
                root.resumeVideo()
            } else if (root.playing) {
                root.player.pause()
            } else {
                root.player.play()
            }
        } else if (Session.isAnimated) {
            root.animationPlaying = !root.animationPlaying
        }
    }

    function seekTo(milliseconds) {
        root.seekTarget(milliseconds, true)
    }

    function seekTarget(milliseconds, roundBoundary) {
        if (!root.player) {
            return
        }
        const duration = root.player.duration
        const maximum = duration > 0 ? duration - 1 : Math.max(0, milliseconds)
        root.resumeAvailable = false
        root.resumePending = false
        root.player.launchTarget = -1
        transport.noteSeek()
        root.player.position = Math.max(0, Math.min(maximum, roundBoundary
            ? Settings.videoSeekTarget(milliseconds, root.player.metaData.value(MediaMetaData.VideoFrameRate))
            : Math.round(milliseconds)))
    }

    // One frame back or forward, paused, as in mpv. Positions are whole
    // milliseconds, so aim for the middle of the frame rather than its start.
    // An animated GIF or WebP steps through its own frames, wrapping round.
    function stepFrame(direction) {
        if (!Session.isVideo && Session.isAnimated) {
            const animation = stillLoader.item
            if (!animation || animation.frameCount < 2) return
            root.animationPlaying = false
            const count = animation.frameCount
            const target = (animation.currentFrame + direction + count) % count
            // A GIF or WebP is read one frame after another: going back
            // rewinds to the first frame and reads on to the one wanted.
            let from = animation.currentFrame
            if (target < from) {
                animation.currentFrame = 0
                from = 0
            }
            for (let frame = from + 1; frame <= target; ++frame) animation.currentFrame = frame
            root.say("Frame " + (animation.currentFrame + 1) + " of " + count)
            return
        }
        if (!root.player || root.player.duration <= 0) return
        if (root.playing) root.player.pause()
        const rate = root.player.metaData.value(MediaMetaData.VideoFrameRate)
        const frame = rate > 0 ? 1000 / rate : 1000 / 30
        const current = Math.floor(root.player.position / frame)
        root.seekTo(Math.round((Math.max(0, current + direction) + 0.5) * frame))
    }

    function seek(milliseconds) {
        if (root.player && root.player.duration > 0) {
            root.seekTarget(root.player.position + milliseconds, false)
        }
    }

    function adjustVolume(amount) {
        Settings.videoVolume = Math.max(0, Math.min(1, Settings.videoVolume + amount))
        if (Settings.videoVolume > 0) {
            Settings.videoMuted = false
        }
        root.say(Settings.videoMuted ? "Muted" : "Volume " + Math.round(Settings.videoVolume * 100) + "%")
    }

    function resumeVideo() {
        if (!root.player) {
            return
        }
        root.seekTo(root.resumePosition)
        // A file stepped to can still be loading when Resume is pressed, and
        // a seek sent then is lost. Kept as the target, it is sent again
        // once playback shows it did not land.
        root.player.launchTarget = Math.round(root.resumePosition)
        root.player.launchRetries = 0
        root.player.play()
    }

    // The resume prompt put away without an answer: the video stays paused
    // where it opened, and the saved spot is kept for next time.
    function dismissResume() {
        root.resumeAvailable = false
        root.resumePending = false
    }

    function restartVideo() {
        if (!root.player) {
            return
        }
        root.seekTo(0)
        Settings.clearVideoPosition(Session.path)
        root.player.play()
    }

    function toggleVideoLoop() {
        if (!Session.isVideo) return
        root.loopVideo = !root.loopVideo
        root.say(root.loopVideo ? "Video loop on" : "Video loop off")
    }

    function setPlaybackRate(rate) {
        if (!Session.isVideo || !root.player) return
        root.player.playbackRate = Math.max(0.25, Math.min(4, rate))
        if (Settings.rememberPlaybackSpeed) {
            Settings.videoPlaybackRate = root.player.playbackRate
        }
        root.say(root.player.playbackRate === 1 ? "Normal speed"
                 : "Speed " + Number(root.player.playbackRate.toFixed(2)) + "×")
    }

    function cycleAudioTrack() {
        if (!Session.isVideo || !root.hasAudioChoices) return
        const index = (root.player.activeAudioTrack + 1) % root.player.audioTracks.length
        root.player.activeAudioTrack = index
        if (root.presentation) root.presentation.trackChanged()
        let label = "Track " + (index + 1)
        try {
            const track = root.player.audioTracks[index]
            const title = track.stringValue(MediaMetaData.Title)
            const language = track.stringValue(MediaMetaData.Language)
            if (title) label += ": " + title
            else if (language) label += ": " + language
        } catch (error) {
            // A value without stringValue keeps the ordinal.
        }
        root.say("Audio: " + label)
    }

    function adjustSubtitleOffset(amount) {
        if (!Session.isVideo || root.externalSubtitle === "") return
        root.subtitleOffsetMs = Math.max(-10000, Math.min(10000, root.subtitleOffsetMs + amount))
        root.say("Subtitle delay " + (root.subtitleOffsetMs > 0 ? "+" : "")
                 + (root.subtitleOffsetMs / 1000).toFixed(1) + " s")
    }

    // Off, then each embedded track, then each sidecar file.
    function subtitleChoices() {
        const choices = [{kind: "off", label: "Off", index: -1, path: ""}]
        if (root.player) {
            const tracks = root.player.subtitleTracks
            for (let i = 0; i < tracks.length; ++i) {
                let label = "Track " + (i + 1)
                try {
                    const language = tracks[i].stringValue(MediaMetaData.Language)
                    if (language && language.length > 0) {
                        label = language
                    }
                } catch (error) {
                    // A value without stringValue keeps the ordinal.
                }
                choices.push({kind: "embedded", label: label, index: i, path: ""})
            }
        }
        for (let i = 0; i < root.subtitleFiles.length; ++i) {
            choices.push({kind: "external", label: Subtitles.label(root.subtitleFiles[i]),
                          index: -1, path: root.subtitleFiles[i]})
        }
        return choices
    }

    function cycleSubtitles() {
        const choices = root.subtitleChoices()
        if (choices.length <= 1) {
            root.say("No subtitles for this video")
            return
        }
        root.subtitleChoice = (root.subtitleChoice + 1) % choices.length
        const choice = choices[root.subtitleChoice]
        const subtitleTrack = choice.kind === "embedded" ? choice.index : -1
        const trackChanged = root.player.activeSubtitleTrack !== subtitleTrack
        root.player.activeSubtitleTrack = subtitleTrack
        root.subtitleTrack = subtitleTrack
        if (trackChanged && root.presentation) root.presentation.trackChanged()
        root.externalSubtitle = choice.kind === "external" ? choice.path : ""
        root.say(choice.kind === "off" ? "Subtitles off" : "Subtitles: " + choice.label)
    }

    function setSlideshow(enabled) {
        if (enabled === root.slideshowRunning) {
            return
        }
        if (enabled && Session.count < 2) {
            root.say("Nothing else here to show")
            return
        }
        root.slideshowRunning = enabled
        if (enabled) {
            root.infoOpen = false
            root.pointerActive = false
            root.setFullScreen(true)
            if (Session.isVideo && !Settings.slideshowVideos) {
                root.advanceSlideshow()
            } else if (Session.isVideo && root.player) {
                root.seekTo(0)
                root.player.play()
            } else {
                root.armSlideshow()
            }
        } else {
            slideshowTimer.stop()
            root.setFullScreen(false)
        }
    }

    function resumeSlideshow() {
        if (!root.slideshowRunning || root.blockingActionOpen) return
        if (Session.isVideo && root.loadedMediaPath === Session.path) {
            if (!Settings.slideshowVideos) {
                root.advanceSlideshow()
            } else if (root.videoError !== "" || (root.player
                       && root.player.mediaStatus === MediaPlayer.EndOfMedia)) {
                slideshowTimer.restart()
            }
        } else {
            root.armSlideshow()
        }
    }

    function stepSlideshow(direction) {
        const total = Session.count
        for (let attempt = 1; attempt <= total; ++attempt) {
            const index = (Session.index + (direction < 0 ? -attempt : attempt) + total) % total
            if (!Settings.slideshowVideos && Session.isVideoAt(index)) continue
            if (index === Session.index) root.armSlideshow()
            else Session.jump(index)
            return
        }
        root.setSlideshow(false)
        root.say("No pictures here for a slideshow")
    }

    // The next file for the slideshow: any other one when shuffling, and
    // never a video when the settings leave them out.
    function advanceSlideshow() {
        if (root.blockingActionOpen) return
        const total = Session.count
        if (Settings.slideshowShuffle && total > 1) {
            const eligible = []
            for (let index = 0; index < total; ++index) {
                if (index === Session.index) {
                    continue
                }
                if (!Settings.slideshowVideos && Session.neighbourIsVideo(index - Session.index)) {
                    continue
                }
                eligible.push(index)
            }
            if (eligible.length > 0) {
                Session.jump(eligible[Math.floor(Math.random() * eligible.length)])
                return
            }
            // A sole eligible picture is where the ordered path would cycle
            // back; keep it on screen rather than reporting that none exist.
            if (!Session.isVideo || Settings.slideshowVideos) {
                slideshowTimer.restart()
                return
            }
        } else {
            root.stepSlideshow(1)
            return
        }
        root.setSlideshow(false)
        root.say("No pictures here for a slideshow")
    }

    function toggleFilmstrip() {
        Settings.viewerFilmstrip = !Settings.viewerFilmstrip
        root.revealChrome()
        root.say(Settings.viewerFilmstrip ? "Filmstrip shown" : "Filmstrip hidden")
    }

    function toggleFavorite() {
        Settings.toggleFavorite(Session.path)
        root.say(Settings.organizationError || (Settings.isFavorite(Session.path)
                 ? "Added to favourites" : "Removed from favourites"))
    }

    function rate(stars) {
        Settings.setRating([Session.path], stars)
        root.say(Settings.organizationError || (stars > 0
                 ? "Rated " + "★".repeat(stars) : "Rating cleared"))
    }

    // A file a move or copy is running for keeps its name and place until
    // the job ends, which is said.
    function refuseWhileTransferring() {
        if (root.transferringPaths.indexOf(Session.deletionPath) < 0) return false
        root.say("That file is already being moved or copied")
        return true
    }

    function requestTrash() {
        if (Session.path === "") {
            return
        }
        if (confirm.visible || permanentConfirm.visible || editorChooser.visible) return
        if (root.refuseWhileTransferring()) return
        // Bind the prompt to this file as it is now. A file swapped in under
        // the same name, or a symlink pointed elsewhere, while the prompt is
        // up is refused rather than trashed in its place.
        const target = Actions.captureFileAction(Session.deletionPath, Session.path)
        if (target.path === undefined) return
        target.viewedPath = Session.path
        // Undo brings it back, so the question can be skipped.
        if (Settings.trashWithoutAsking) {
            root.trashTarget(target, Session.index, Session.openSerial())
            return
        }
        confirm.target = target
        confirm.index = Session.index
        confirm.serial = Session.openSerial()
        confirm.path = target.path
        confirm.viewedPath = Session.path
        // An .xmp sidecar beside it goes to the Trash with it.
        confirm.title = Actions.sidecarCount(target.path) > 0 ? "Move this item and its sidecar to Trash?"
                                                              : "Move this item to Trash?"
        confirm.detail = confirm.path
        confirm.open()
    }

    function trashTarget(target, index, serial) {
        // A refusal is said by Actions.failed; the viewer stays on the
        // file now at that name.
        const record = Actions.trashCaptured(target)
        if (record.path === undefined) return
        record.index = index
        record.openSerial = serial
        Session.forget(target.viewedPath)
        root.sayUndoable("Moved to Trash", Settings.pushTrashUndo([record], Session))
    }

    // Rename in place, with the library's sheet; the file stays on screen
    // under its new name, and its favourite, rating, albums and tags follow.
    function requestRename() {
        if (Session.path === "" || root.blockingActionOpen) return
        if (root.refuseWhileTransferring()) return
        renameSheet.viewedPath = Session.path
        renameSheet.open(Session.deletionPath, root.fileNameOf(Session.deletionPath), Session.path)
    }

    function finishRename(oldPath, newPath, fileName, mediaPath) {
        const viewed = renameSheet.viewedPath
        // Marks are kept under the file's own path; a link's entry has its own.
        if (mediaPath !== "") Settings.relocatePath(viewed, mediaPath)
        if (oldPath !== viewed) Settings.relocatePath(oldPath, newPath)
        Session.renamed(viewed, mediaPath !== "" ? mediaPath : newPath, newPath)
        root.say("Renamed to " + fileName)
    }

    // Move or copy to a folder chosen in the desktop's folder picker. A move
    // takes the file out of this folder, so the next one is shown, as after
    // Trash.
    function requestTransfer(copy) {
        if (Session.path === "" || root.blockingActionOpen) return
        if (root.refuseWhileTransferring()) return
        const target = Actions.captureFileAction(Session.deletionPath, Session.path)
        if (target.path === undefined) return
        target.viewedPath = Session.path
        folderPicker.target = target
        folderPicker.copy = copy
        folderPicker.title = copy ? "Copy to folder" : "Move to folder"
        const path = Session.path
        folderPicker.currentFolder = "file://" + path.substring(0, path.lastIndexOf("/"))
                                         .split("/").map(encodeURIComponent).join("/")
        folderPicker.open()
    }

    // |folder| is a path or a file URL. The move or copy runs on a worker
    // and finishTransfer() takes it from there. The job's number, or 0 when
    // it was refused at once, which is said.
    property var transferJobs: ({})
    property int transfersRunning: 0
    // Files a move or copy is running for, which cannot be sent again yet.
    property var transferringPaths: []
    function transferTo(target, folder, copy) {
        const started = Actions.startTransfer(target, folder, copy)
        if (!started.ok) {
            root.say(started.error)
            return 0
        }
        const jobs = root.transferJobs
        jobs[started.job] = true
        root.transferJobs = jobs
        root.transfersRunning++
        root.transferringPaths = Actions.transferringPaths()
        root.say((copy ? "Copying " : "Moving ") + root.fileNameOf(target.path) + "…")
        return started.job
    }

    function finishTransfer(job, result) {
        if (!root.transferJobs[job]) return
        const jobs = root.transferJobs
        delete jobs[job]
        root.transferJobs = jobs
        root.transfersRunning--
        root.transferringPaths = Actions.transferringPaths()
        if (!result.ok) {
            root.say(result.error)
            return
        }
        const where = root.fileNameOf(result.folder) || result.folder
        // A sidecar that could not follow is said after the file's own line.
        const named = (result.renamed ? " as " + result.fileName : "")
                + (result.sidecarNote ? ". " + result.sidecarNote : "")
        if (result.copy) {
            root.say("Copied to " + where + named)
            return
        }
        // Marks under the file's own path, which a folder reached through a
        // link resolves, and under the folder entry too when that differs,
        // as after a rename.
        Settings.relocatePath(result.viewedPath, result.mediaPath !== "" ? result.mediaPath : result.path)
        if (result.source !== result.viewedPath) Settings.relocatePath(result.source, result.path)
        Session.forget(result.viewedPath)
        root.say("Moved to " + where + named)
    }

    Connections {
        target: Actions
        function onTransferFinished(job, result) { root.finishTransfer(job, result) }
    }

    function setSort(order) {
        Settings.viewerSort = order
        root.say("Sorted by " + root.sortOrders.find(function (row) { return row.id === order }).label.toLowerCase())
    }

    function requestPermanentDelete() {
        if (Session.path === "" || confirm.visible || permanentConfirm.visible || actionMenu.visible
                || editorChooser.visible) return
        if (root.refuseWhileTransferring()) return
        const entry = Session.deletionPath
        const viewedPath = Session.path
        const target = Actions.capturePermanentDelete(entry, viewedPath)
        if (target.parent === undefined) return
        if (!Settings.confirmPermanentDelete) {
            root.deletePermanently(target, viewedPath)
            return
        }
        permanentConfirm.path = entry
        permanentConfirm.target = target
        permanentConfirm.viewedPath = viewedPath
        // An .xmp sidecar beside it is deleted with it.
        permanentConfirm.title = target.sidecars.length > 0 ? "Permanently delete this file and its sidecar?"
                                                            : "Permanently delete this file?"
        permanentConfirm.detail = "This skips Trash and cannot be undone.\n\n" + entry
        permanentConfirm.open()
    }

    function deletePermanently(target, viewedPath) {
        const result = Actions.deleteCaptured(target)
        if (result.deleted) {
            Session.forget(viewedPath)
            root.say(result.sidecarsLeft.length === 0 ? "Permanently deleted"
                     : "Permanently deleted, but its sidecar is still there: " + result.sidecarsLeft.join(", "))
        }
    }

    // The keys a viewer is expected to have, and what the menu shows beside
    // each entry. They are this window's own: F is full screen here, as in
    // every player, rather than the library's Open containing folder.
    readonly property var viewerShortcuts: ShortcutCatalog.quickHints

    // Handed-off actions the menu offers. Only what is installed and suits the
    // medium is shown.
    readonly property var stillActions: ["develop", "choose-editor", "copy", "open-with", "omaframe", "annotate", "edit", "background", "send", "print", "files"]
    readonly property var videoActions: ["frame", "trim", "copy", "open-with", "play", "send", "files", "background"]
    // Where each goes, in order; "|" is a separator between kinds of thing.
    readonly property var shareOrder: ["copy", "copy-path", "copy-name", "|", "open-with", "play", "files",
                                       "|", "send", "print", "background"]
    readonly property var editOrder: ["develop", "choose-editor", "edit", "annotate", "omaframe", "|",
                                      "trim", "frame", "save-view-copy", "|",
                                      "rename", "move-to-folder", "copy-to-folder"]
    // The folder orders, as ViewerSort names them, under View > Sort.
    readonly property var sortOrders: [{id: "name", label: "Name"}, {id: "taken", label: "Date taken"},
                                       {id: "modified", label: "Date modified"}, {id: "size", label: "Size"}]

    // Rows in |order| that exist in |byId|, with separators only between
    // runs that both have something.
    function orderedRows(order, byId) {
        const result = []
        let pending = false
        for (const id of order) {
            if (id === "|") {
                pending = result.length > 0
                continue
            }
            if (!byId[id]) continue
            if (pending) result.push({separator: true})
            pending = false
            result.push(byId[id])
        }
        return result
    }

    // The menu, as a short top level with View, Share and Edit submenus.
    function menuModel() {
        void root.marksVersion
        const video = Session.isVideo
        const byId = {}
        const wanted = video ? root.videoActions : root.stillActions
        for (const row of Registry.actionsForKind(video, false, Session.path)) {
            if (wanted.indexOf(row.id) < 0) continue
            let label = row.label
            if (row.id === "copy" && video) label = "Copy file"
            if (row.id === "play") label = "Open in mpv"
            byId[row.id] = {id: row.id, label: label, available: row.available, hint: row.hint}
        }
        byId["copy-path"] = {id: "copy-path", label: "Copy path"}
        byId["copy-name"] = {id: "copy-name", label: "Copy file name"}
        byId["rename"] = {id: "rename", label: "Rename…"}
        // Not again while this file is still on its way.
        const moving = root.transferringPaths.indexOf(Session.deletionPath) >= 0
        byId["move-to-folder"] = {id: "move-to-folder", label: "Move to folder…", available: !moving}
        byId["copy-to-folder"] = {id: "copy-to-folder", label: "Copy to folder…", available: !moving}

        const view = []
        if (video) {
            view.push({id: "video-loop", label: "Loop video: " + (root.loopVideo ? "On" : "Off")})
            if (root.hasAudioChoices) {
                view.push({id: "audio-track", label: "Cycle audio track"})
            }
            if (root.externalSubtitle !== "") {
                view.push({id: "subtitles-earlier", label: "Subtitles earlier"})
                view.push({id: "subtitles-later", label: "Subtitles later"})
            }
        } else {
            // Nothing to fit or turn when the picture could not be shown.
            const viewable = !root.imageError
            view.push({id: "fit", label: "Fit", available: viewable})
            view.push({id: "fit-width", label: "Fit width", available: viewable})
            view.push({id: "fill", label: "Fill window", available: viewable})
            view.push({id: "actual", label: "Actual size", available: viewable})
            view.push({id: "fit-shrink", label: "Fit without enlarging", available: viewable})
            view.push({separator: true})
            view.push({id: "rotate", label: "Rotate", available: viewable})
            view.push({id: "flip-horizontal", label: "Flip horizontally", available: viewable})
            view.push({id: "flip-vertical", label: "Flip vertically", available: viewable})
            if (root.canSaveViewCopy) {
                byId["save-view-copy"] = {id: "save-view-copy", label: root.viewCopyLabel,
                                          available: !root.savingViewCopy}
            }
        }
        const sort = []
        if (Session.count > 1) {
            if (view.length > 0) view.push({separator: true})
            view.push({id: "filmstrip",
                       label: Settings.viewerFilmstrip ? "Hide filmstrip" : "Show filmstrip"})
            // A selection keeps the order it was opened in.
            if (!Session.selection) {
                view.push({submenu: "sort", label: "Sort"})
                for (const order of root.sortOrders) {
                    sort.push({id: "sort-" + order.id, label: order.label,
                               checked: Session.sortOrder === order.id})
                }
                sort.push({separator: true})
                sort.push({id: "sort-reverse", label: "Reverse order", checked: Session.sortReversed})
            }
        }
        const share = root.orderedRows(root.shareOrder, byId)
        const edit = root.orderedRows(root.editOrder, byId)

        const top = [{id: "library", label: "Open in library"}]
        if (!Session.isVideo) top.push({id: "similar", label: "Find similar in library"})
        if (Session.companionPath !== "") {
            top.push({id: "companion", label: Session.isRaw ? "View JPEG companion" : "View RAW companion"})
        }
        top.push({separator: true})
        if (view.length > 0) top.push({submenu: "view", label: "View"})
        if (share.length > 0) top.push({submenu: "share", label: "Share"})
        if (edit.length > 0) top.push({submenu: "edit", label: "Edit"})
        top.push({separator: true})
        if (Session.count > 1) {
            top.push({id: "slideshow",
                      label: root.slideshowRunning ? "Stop slideshow" : "Slideshow"})
        }
        top.push({id: "fullscreen", label: root.fullScreen ? "Exit full screen" : "Full screen"})
        top.push({id: "info", label: root.infoOpen ? "Hide details" : "Details"})
        top.push({id: "help", label: "Keyboard shortcuts"})
        top.push({separator: true})
        top.push({id: "tag", label: "Albums and tags…"})
        top.push({id: "favorite",
                  label: root.favorite ? "Remove from favourites" : "Add to favourites"})
        top.push({id: "trash", label: "Move to Trash"})
        return {top: top, view: view, share: share, edit: edit, sort: sort}
    }

    readonly property var menuGroups: root.menuModel()

    // Every action the menu holds, at any level, in order.
    function menuEntries() {
        const groups = root.menuGroups
        const all = []
        const add = function (rows, group) {
            for (const row of rows) {
                if (row.submenu) add(groups[row.submenu], row.submenu)
                else all.push(group ? Object.assign({group: group}, row) : row)
            }
        }
        add(groups.top, "")
        return all
    }

    // The top level is put together by hand: the submenus are Menus of their
    // own, which a Repeater cannot place among its rows.
    // View, which holds Sort, is built the same way.
    function rebuildMenu(menu) {
        // The rows are recomputed on many changes that leave them the same.
        const signature = JSON.stringify(menu.rows)
        if (signature === menu.builtRows) return
        menu.builtRows = signature
        const submenus = {view: viewMenu, share: shareMenu, edit: editMenu, sort: sortMenu}
        while (menu.count > 0) {
            const item = menu.itemAt(0)
            if (item && item.subMenu) menu.takeMenu(0)
            else menu.removeItem(item)
        }
        for (const row of menu.rows) {
            if (row.submenu) menu.addMenu(submenus[row.submenu])
            else menu.addItem(topMenuRow.createObject(menu.contentItem, {row: row}))
        }
    }
    function rebuildActionMenu() { root.rebuildMenu(actionMenu) }

    // The action runs once the menu has closed: rename, move and copy open
    // their own sheet or picker, which wait while the menu is up.
    property string pendingMenuAction: ""
    function performMenuAction(id) {
        root.pendingMenuAction = id
        actionMenu.close()
    }

    function perform(id) {
        const path = Session.path
        if (path === "") {
            return
        }
        switch (id) {
        case "video-loop":
            root.toggleVideoLoop()
            return
        case "audio-track":
            root.cycleAudioTrack()
            return
        case "subtitles-earlier":
        case "subtitles-later":
            root.adjustSubtitleOffset(id === "subtitles-earlier" ? -500 : 500)
            return
        case "copy-path":
        case "copy-name":
            root.copyPath(id === "copy-name")
            return
        case "fit":
            root.fitToWindow()
            return
        case "fill":
            root.toggleFill()
            return
        case "fit-width":
        case "fit-shrink":
            root.setFitMode(id === "fit-width" ? "width" : "shrink")
            return
        case "actual":
            root.showActualSize()
            return
        case "help":
            shortcutHelp.open()
            return
        case "companion":
            Session.switchCompanion()
            return
        case "develop":
        case "choose-editor":
            if (Session.isRaw) editorChooser.request(path, id === "choose-editor")
            return
        case "library":
            Session.openInLibrary()
            return
        case "similar":
            Session.findSimilarInLibrary()
            return
        case "rotate":
            root.rotate(true)
            return
        case "flip-horizontal":
        case "flip-vertical":
            root.flip(id === "flip-horizontal")
            return
        case "save-view-copy":
            root.saveViewCopy()
            return
        case "slideshow":
            root.setSlideshow(!root.slideshowRunning)
            return
        case "fullscreen":
            root.setFullScreen(!root.fullScreen)
            return
        case "filmstrip":
            root.toggleFilmstrip()
            return
        case "info":
            root.infoOpen = !root.infoOpen
            return
        case "favorite":
            root.toggleFavorite()
            return
        case "tag":
            // As Alt+T: the details hold the albums and tags.
            root.infoOpen = true
            Qt.callLater(infoPanel.focusTagField)
            return
        case "trash":
            root.requestTrash()
            return
        case "rename":
            root.requestRename()
            return
        case "move-to-folder":
        case "copy-to-folder":
            root.requestTransfer(id === "copy-to-folder")
            return
        case "sort-name":
        case "sort-taken":
        case "sort-modified":
        case "sort-size":
            root.setSort(id.substring(5))
            return
        case "sort-reverse":
            Settings.viewerSortReversed = !Settings.viewerSortReversed
            root.say(Settings.viewerSortReversed ? "Reverse order" : "Normal order")
            return
        case "play":
            Registry.runBatchWith("play", {"seek": (Math.max(0, root.player ? root.player.position : 0) / 1000).toFixed(3)}, [path])
            return
        case "frame": {
            if (!Session.isVideo || !root.player) {
                return
            }
            const position = Math.max(0, root.player.position)
            Registry.runBatchWith("frame", {"seek": (position / 1000).toFixed(3),
                                            "frame": root.frameStamp(position)}, [path])
            return
        }
        default:
            if (!Registry.appliesToKind(id, Session.isVideo, false, path)) {
                root.say(Session.isRaw && Registry.appliesToKind(id, false, false)
                         ? "That one cannot open camera raws"
                         : Session.isVideo ? "That one is for pictures" : "That one is for videos")
                return
            }
            Registry.run(id, path)
        }
    }

    function frameStamp(milliseconds) {
        const value = Math.max(0, Math.floor(milliseconds))
        const pad = function (number, width) { return String(number).padStart(width, "0") }
        const hours = Math.floor(value / 3600000)
        return (hours > 0 ? pad(hours, 2) + "h" : "")
               + pad(Math.floor((value % 3600000) / 60000), 2) + "m"
               + pad(Math.floor((value % 60000) / 1000), 2) + "s" + pad(value % 1000, 3)
    }

    // Asked by --render before it grabs. A video render waits for the frame
    // it holds, a second in, rather than the poster; one that never decodes
    // times out and writes nothing.
    property string renderView: ""
    function renderReady() {
        if (root.renderView !== "viewer-video") return true
        const player = root.player
        return root.videoError === "" && !!player && !!root.presentation && root.presentation.ready
               && player.position >= 1000 && player.playbackState !== MediaPlayer.PlayingState
    }

    // Renders hold a known state so the screenshot is the same every time.
    function openViewForRender(view) {
        root.renderView = view
        root.chromePinned = true
        if (view === "viewer-video") {
            // Back to the start, then held on a frame a second in.
            root.videoPausedForRender = true
            root.resumeAvailable = false
            if (root.player) {
                root.seekTo(0)
                root.player.play()
            }
        } else if (view === "viewer-info") {
            root.infoOpen = true
        } else if (view === "viewer-help") {
            shortcutHelp.open()
        } else if (view === "viewer-menu") {
            actionMenu.popup(moreButton, moreButton.width - actionMenu.implicitWidth,
                             moreButton.height + 6)
        }
    }

    // A new file: forget the previous one's zoom, rotation and playback.
    Connections {
        target: Session
        function onCurrentChanged() {
            const samePath = root.loadedMediaPath === Session.path
            if (samePath && root.loadedMediaVersion === Session.contentVersion) {
                return
            }
            actionMenu.close()
            if (root.loadedMediaPath !== "" && Session.path !== "") root.pictureShown = true
            root.loadedMediaPath = Session.path
            root.loadedMediaVersion = Session.contentVersion
            if (samePath && Session.isVideo && root.player) {
                // The local URL stays the same after a save. Clear the player
                // source for one turn so it opens the replacement file.
                root.reloadingVideo = true
                Qt.callLater(function () { root.reloadingVideo = false })
            }
            root.animationPlaying = true
            root.resetView()
            root.resumeAvailable = false
            root.resumePosition = 0
            root.resumePending = true
            root.externalSubtitle = ""
            root.subtitleChoice = 0
            root.subtitleTrack = -1
            root.subtitleOffsetMs = 0
            if (Session.isVideo) {
                Qt.callLater(root.startPlayer)
                root.subtitleFiles = Subtitles.files(Session.path)
            } else {
                root.subtitleFiles = []
            }
            if (root.infoOpen && Session.path !== "") {
                MediaInfo.inspect(Session.path, Session.isVideo)
            }
            // A cached picture is ready before this handler runs, so its
            // readiness never changes; arm once the bindings have settled.
            Qt.callLater(root.armSlideshow)
        }
        function onEmptied() {
            root.close()
        }
    }

    // The backend is created on the first video and kept for later ones.
    // Creating it takes about a frame, so it starts on the next turn, after the
    // window is loaded, and the poster and first decoded frame load side by side.
    function startPlayer() {
        if (Session.isVideo && !playerLoader.active) {
            Settings.prepareVideoPlayback()
            playerLoader.active = true
        }
    }

    onInfoOpenChanged: {
        if (root.infoOpen && Session.path !== "" && MediaInfo.path !== Session.path) {
            MediaInfo.inspect(Session.path, Session.isVideo)
        }
    }

    onVisibleChanged: {
        if (root.visible) {
            keys.forceActiveFocus()
            root.revealChrome()
        }
    }

    // A closed viewer forgets its file: the next open must not flash the last
    // picture, and a hidden window must not keep playing sound.
    onClosing: {
        root.fitMode = "fit"
        root.loopVideo = false
        root.slideshowRunning = false
        slideshowTimer.stop()
        if (root.player) {
            root.player.stop()
        }
        root.infoOpen = false
        root.undoId = 0
        confirm.close()
        permanentConfirm.close()
        actionMenu.close()
        shortcutHelp.close()
        Session.clear()
        root.pictureShown = false
    }

    Connections {
        target: Settings
        function onMarksChanged() { root.marksVersion++ }
        // Undo put back a file this window moved to Trash: show it again
        // where it was.
        function onTrashRestored(records, origin) {
            if (origin !== Session) return
            for (const record of records) {
                Session.restore(record.viewedPath !== undefined ? record.viewedPath : record.path,
                                record.path, record.index !== undefined ? record.index : 0,
                                record.openSerial !== undefined ? record.openSerial : -1)
            }
        }
        function onOrganizationErrorChanged() {
            if (root.visible && root.frontmost && Settings.organizationError !== "")
                root.say(Settings.organizationError)
        }
    }

    Connections {
        target: Actions
        function onFailed(message) { if (root.visible && root.frontmost) root.say(message) }
        function onReported(message) { if (root.visible && root.frontmost) root.say(message) }
    }

    Timer {
        id: chromeTimer
        interval: root.chromeTimeout
        onTriggered: root.pointerActive = false
    }

    Timer {
        id: statusTimer
        interval: 2600
        // Kept while its Undo has the keyboard, so it is not pulled away
        // from under a key about to press it.
        onTriggered: if (undoButton.activeFocus) restart(); else root.status = ""
    }

    Timer {
        id: slideshowTimer
        interval: Settings.slideshowIntervalSeconds * 1000
        onTriggered: if (root.slideshowRunning && root.visible) root.advanceSlideshow()
    }

    // The canvas: the theme's translucent surface, like the library. Full
    // screen there is nothing behind it worth showing, so it is solid there.
    Rectangle {
        anchors.fill: parent
        visible: root.fullScreen
        color: root.backdropTint
    }
    Chrome {
        objectName: "viewerBackdrop"
        anchors.fill: parent
        tint: root.backdropTint
    }

    Item {
        id: stage
        objectName: "viewerStage"
        anchors.fill: parent

        // Stills. Fitted on open, zoomed around the pointer, panned once
        // larger than the window, rotated for viewing without touching the file.
        Flickable {
            id: still
            objectName: "viewerStill"
            anchors.fill: parent
            visible: !Session.isVideo
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            // A drag follows the pointer; a flick glides a little and stops,
            // rather than sailing down a long screenshot.
            flickDeceleration: 4000
            maximumFlickVelocity: 4000
            interactive: root.effectiveScale > root.fitScale * 1.001
                         && (contentWidth > width + 0.5 || contentHeight > height + 0.5)
            contentWidth: Math.max(width, root.displayWidth)
            contentHeight: Math.max(height, root.displayHeight)
            // A filled picture stays centred as its tile or picture changes size.
            onWidthChanged: root.keepFillCentred()
            onHeightChanged: root.keepFillCentred()
            onContentWidthChanged: root.keepFillCentred()
            onContentHeightChanged: root.keepFillCentred()

            // A double click zooms to the real size and back; a picture
            // already shown at its real size zooms to twice that instead. Being
            // inside the Flickable, it hands the press over once it becomes a
            // drag, so a zoomed picture still pans.
            TapHandler {
                acceptedButtons: Qt.LeftButton
                onDoubleTapped: function (eventPoint) {
                    if (root.viewScale > 0) {
                        root.fitToWindow()
                        return
                    }
                    const at = stage.mapFromItem(null, eventPoint.scenePosition)
                    const actual = Math.abs(root.fitScale - root.actualScale)
                                   > root.actualScale * 0.01
                    root.zoomTo(actual ? root.actualScale : root.fitScale * 2, at.x, at.y)
                }
            }

            Item {
                id: frame
                objectName: "viewerFrame"
                width: root.displayWidth
                height: root.displayHeight
                x: (still.contentWidth - width) / 2
                y: (still.contentHeight - height) / 2
                // Across the screen, after the picture inside has turned.
                transform: Scale {
                    origin.x: frame.width / 2
                    origin.y: frame.height / 2
                    xScale: root.viewFlipHorizontal ? -1 : 1
                    yScale: root.viewFlipVertical ? -1 : 1
                }

                // On a pale surround, a hairline and a soft shadow keep a
                // white picture's edges visible. A light theme's surround is
                // dark behind media now, so this is for a theme that changes
                // that rule.
                Rectangle {
                    objectName: "viewerPictureEdge"
                    anchors.centerIn: parent
                    width: stillLoader.width + 2
                    height: stillLoader.height + 2
                    rotation: root.viewRotation
                    visible: root.stillReady && !root.imageError
                             && Osd.luminance(root.backdropTint) > 0.4
                    color: "transparent"
                    border.width: 1
                    border.color: Qt.rgba(0, 0, 0, 0.16)

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: -3
                        z: -1
                        radius: 3
                        color: "transparent"
                        border.width: 3
                        border.color: Qt.rgba(0, 0, 0, 0.05)
                    }
                }

                // The picture's own area is solid, so a transparent PNG shows
                // the theme's surface rather than the desktop through it.
                Rectangle {
                    objectName: "viewerPictureBacking"
                    anchors.centerIn: parent
                    width: stillLoader.width
                    height: stillLoader.height
                    rotation: root.viewRotation
                    visible: root.stillReady && !root.imageError
                    color: Theme.surfaceBackground

                    // Shows where a picture is transparent, as the library
                    // preview does. Settings can turn it off.
                    Checkerboard {
                        objectName: "viewerCheckerboard"
                        anchors.fill: parent
                        visible: Settings.transparencyCheckerboard
                    }
                }

                Loader {
                    id: stillLoader
                    objectName: "viewerStillLoader"
                    anchors.centerIn: parent
                    width: root.sourceWidth * root.effectiveScale
                    height: root.sourceHeight * root.effectiveScale
                    rotation: root.viewRotation
                    sourceComponent: Session.isAnimated ? animatedStill : staticStill
                    opacity: 1

                    NumberAnimation on opacity {
                        id: fadeIn
                        from: 0
                        to: 1
                        duration: 140
                        easing.type: Easing.OutQuad
                        running: false
                    }
                }
            }
        }

        Component {
            id: staticStill
            Image {
                objectName: "viewerImage"
                source: root.visible && !Session.isVideo ? Session.imageUrl : ""
                asynchronous: true
                // Wide-gamut pictures are converted to the screen's sRGB.
                // The preloaded neighbours match, so they share its cache.
                colorSpace.namedColorSpace: ColorSpace.SRgb
                autoTransform: true
                // Smooth up to twice the picture's real size, fitted or
                // zoomed; past that, crisp pixels, so they can be inspected.
                smooth: !root.pixelated
                mipmap: true
                fillMode: Image.Stretch
                // A preloaded neighbour is simply there; one that had to be
                // read fades in rather than popping, except the first one a
                // window opens with, which nothing was on screen before.
                property bool waited: false
                onStatusChanged: {
                    if (status === Image.Loading) {
                        waited = true
                    } else if (status === Image.Ready && waited && root.pictureShown) {
                        fadeIn.restart()
                    }
                    if (status !== Image.Loading) {
                        waited = false
                    }
                }

                // The full decode of a camera raw, over its preview, or a
                // large picture's full resolution over its reduced copy.
                // That one only shows while zoomed in: zoomed out, the
                // mipmapped copy looks better than a full-size texture
                // shrunk without mipmaps, which it would cost too much to
                // make.
                Image {
                    objectName: "viewerDetail"
                    anchors.fill: parent
                    source: root.visible && (root.detailWanted
                                             || root.detailPath === Session.path)
                            ? root.detailSource : ""
                    asynchronous: true
                    colorSpace.namedColorSpace: ColorSpace.SRgb
                    autoTransform: !Session.isRaw
                    smooth: parent.smooth
                    mipmap: Session.isRaw
                    fillMode: Image.Stretch
                    opacity: status === Image.Ready && (Session.isRaw || root.detailWanted) ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: 140 } }
                    onStatusChanged: {
                        if (status === Image.Ready) {
                            root.detailPath = Session.path
                        }
                    }
                }

                // A very large JPEG zoomed past its copy: only the part on
                // screen, at the screen's resolution.
                PictureArea {
                    objectName: "viewerArea"
                    viewport: still
                    wanted: root.visible && Session.areas && root.enlargedPastCopy
                    pictureScale: root.effectiveScale
                    devicePixelRatio: root.dpr
                    fullSize: Qt.size(root.sourceWidth, root.sourceHeight)
                    path: Session.path
                    urlFor: (rect, size) => Session.areaUrl(rect, size)
                    viewState: [root.viewRotation, root.viewFlipHorizontal, root.viewFlipVertical]
                    smooth: parent.smooth
                }
            }
        }

        Component {
            id: animatedStill
            AnimatedImage {
                objectName: "viewerAnimation"
                source: root.visible && !Session.isVideo ? Session.imageUrl : ""
                asynchronous: true
                autoTransform: true
                cache: false
                // Paused rather than stopped, so , and . can step its frames.
                playing: root.visible
                paused: !root.animationPlaying
                smooth: !root.pixelated
                fillMode: Image.Stretch
            }
        }

        // Original-resolution neighbours admitted by the session's shared
        // decoded-pixel budget. Their URLs match the displayed Image's cache.
        Repeater {
            model: [1, -1]
            Image {
                required property int modelData
                objectName: "viewerPrefetch" + modelData
                visible: false
                asynchronous: true
                colorSpace.namedColorSpace: ColorSpace.SRgb
                autoTransform: true
                source: root.visible ? (modelData === 1 ? Session.nextPreloadUrl
                                                       : Session.previousPreloadUrl) : ""
            }
        }

        // A recording shows its thumbnail until the first frame is decoded.
        Image {
            id: videoPoster
            objectName: "viewerVideoPoster"
            anchors.fill: parent
            visible: Session.isVideo && !root.videoUnplayable
                     && !(root.presentation && root.presentation.ready)
            fillMode: Image.PreserveAspectFit
            asynchronous: true
            smooth: true
            // The thumbnail provider applies the ratio from its URL once.
            sourceSize: Qt.size(Math.round(width), Math.round(height))
            source: root.mediaWanted && Session.isVideo && Session.path !== ""
                    ? "image://thumbs/" + root.dpr + "@40~" + Session.thumbnailVersion
                      + encodeURIComponent(Session.path)
                    : ""
        }

        Loader {
            id: playerLoader
            active: false
            sourceComponent: Component {
                MediaPlayer {
                    id: mediaPlayer
                    objectName: "viewerPlayer"
                    property string resumeIdentity: ""
                    // A --start time stays wanted until playback is seen at
                    // or past it, so a seek the backend loses is sent again.
                    property real launchTarget: -1
                    property int launchRetries: 0
                    // Opened before the window's first frame and not started yet.
                    property bool startHeld: false
                    function releaseStart() {
                        if (!startHeld) return
                        startHeld = false
                        // What loading would have done, then the play the
                        // source asked for unless that chose otherwise.
                        handleStatus()
                        if (playbackState === MediaPlayer.StoppedState && !root.resumeAvailable) play()
                    }
                    function applyLaunchStart() {
                        if (Session.pendingStartPosition(Session.path) < 0) return false
                        if (startHeld) return true
                        root.resumePending = false
                        root.resumeAvailable = false
                        if (seekable && duration > 0 && (mediaStatus === MediaPlayer.LoadedMedia
                                || mediaStatus === MediaPlayer.BufferingMedia || mediaStatus === MediaPlayer.BufferedMedia)) {
                            launchTarget = Math.min(duration, Session.takeStartPosition(Session.path))
                            launchRetries = 0
                            // A seek like any other: seek previews hold off.
                            transport.noteSeek()
                            position = launchTarget
                            play()
                        }
                        return true
                    }
                    function confirmLaunchStart() {
                        if (launchTarget < 0 || playbackState !== MediaPlayer.PlayingState) return
                        if (position >= launchTarget - 500 || launchRetries >= 2) {
                            launchTarget = -1
                            return
                        }
                        ++launchRetries
                        transport.noteSeek()
                        position = launchTarget
                    }
                    onSeekableChanged: applyLaunchStart()
                    onDurationChanged: applyLaunchStart()
                    property Connections launchConnection: Connections {
                        target: Session
                        function onStartPositionChanged() { mediaPlayer.applyLaunchStart() }
                    }
                    source: root.videoSource
                    videoOutput: root.presentation
                    // Lets the presentation keep the picture at the position
                    // after an early pause or a track change.
                    property Binding presentationPlayer: Binding {
                        target: root.presentation
                        property: "player"
                        value: mediaPlayer
                        when: root.presentation !== null
                    }
                    audioOutput: AudioOutput {
                        volume: Settings.videoVolume
                        muted: Settings.videoMuted || !root.audible
                    }
                    onSourceChanged: {
                        if (root.presentation) root.presentation.reset()
                        startHeld = false
                        launchTarget = -1
                        root.videoError = ""
                        if (source.toString() !== "") {
                            playbackRate = Settings.rememberPlaybackSpeed ? Settings.videoPlaybackRate : 1
                            mediaPlayer.resumeIdentity = Settings.videoIdentity(Session.path)
                            Mpris.track(mediaPlayer, root)
                            if (root.framed) play()
                            else startHeld = true
                        } else {
                            Mpris.release(mediaPlayer)
                        }
                    }
                    // A clip the backend cannot decode says so rather than
                    // sitting behind a dead play button. A slideshow moves on.
                    onErrorOccurred: function (error, errorString) {
                        fail(errorString !== "" ? errorString : "Could not play this file")
                    }
                    function fail(message) {
                        root.videoError = message
                        if (root.slideshowRunning) {
                            slideshowTimer.restart()
                        }
                    }
                    // A file with no stream, or no frame while it plays,
                    // raises no error, and its clock would run on as if
                    // playing. It stops, so MPRIS says so too.
                    property Connections presentationFailure: Connections {
                        target: root.presentation
                        function onFailureChanged() {
                            if (root.presentation.failure === "") return
                            mediaPlayer.stop()
                            mediaPlayer.fail(root.presentation.failure)
                        }
                    }
                    onPositionChanged: {
                        confirmLaunchStart()
                        if (root.videoPausedForRender && mediaPlayer.position >= 1000
                                && mediaPlayer.playbackState === MediaPlayer.PlayingState) {
                            mediaPlayer.pause()
                        }
                    }
                    // Remember the spot on pause; the timer covers long
                    // uninterrupted playback.
                    onPlaybackStateChanged: {
                        if (playbackState === MediaPlayer.PlayingState && root.resumeAvailable) {
                            pause()
                            return
                        }
                        if (playbackState === MediaPlayer.PausedState && duration > 0
                                && position >= 5000 && position < duration - 3000) {
                            Settings.setVideoPosition(Session.path, Math.round(position), mediaPlayer.resumeIdentity)
                        }
                    }
                    onMediaStatusChanged: handleStatus()
                    function handleStatus() {
                        if (startHeld) return
                        const explicitStart = applyLaunchStart()
                        if (mediaStatus === MediaPlayer.LoadedMedia && root.resumePending
                                && !root.slideshowRunning && !explicitStart) {
                            root.resumePending = false
                            const saved = Settings.videoPosition(Session.path)
                            if (saved >= 5000 && (duration <= 0 || saved < duration - 3000)) {
                                root.resumePosition = saved
                                root.resumeAvailable = true
                                pause()
                            }
                        }
                        if (mediaStatus !== MediaPlayer.EndOfMedia) {
                            return
                        }
                        if (root.slideshowRunning) {
                            root.advanceSlideshow()
                            return
                        }
                        if (root.loopVideo) {
                            root.restartVideo()
                            return
                        }
                        // Hold the first frame rather than a blank stage, so
                        // the play button reads as replay.
                        pause()
                        position = 0
                        Settings.clearVideoPosition(Session.path)
                        root.resumeAvailable = false
                    }
                }
            }
        }

        Timer {
            interval: 5000
            repeat: true
            running: root.visible && Session.isVideo && root.playing
            onTriggered: {
                const player = root.player
                if (player.duration > 0 && player.position >= 5000
                        && player.position < player.duration - 3000) {
                    Settings.setVideoPosition(Session.path, Math.round(player.position), player.resumeIdentity)
                }
            }
        }

        Item {
            id: videoOutput
            anchors.fill: parent
            // The last file's frame is kept only while this file's poster
            // loads, and never under an error: it is not this file's picture.
            visible: Session.isVideo && !root.videoUnplayable && !!root.presentation
                     && root.presentation.hasFrame
                     && (root.presentation.ready || videoPoster.status === Image.Loading)
            readonly property QtObject videoSink: videoSurface.item ? videoSurface.item.videoSink : null

            Loader {
                id: videoSurface
                anchors.fill: parent
                active: playerLoader.active
                sourceComponent: VideoOutput {
                    objectName: "viewerVideoOutput"
                    fillMode: VideoOutput.PreserveAspectFit
                }
            }
        }

        Text {
            objectName: "viewerSubtitles"
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: root.chromeShown && Session.isVideo
                                  ? transport.height + 40
                                    + (filmstrip.visible ? filmstrip.height + 10 : 0)
                                  : 36
            width: Math.max(0, parent.width - 120)
            visible: Session.isVideo && root.subtitleText !== ""
            text: root.subtitleText
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.family: Theme.fontFamily
            font.pixelSize: Math.max(16, Math.min(30, parent.height / 24))
            font.weight: Font.DemiBold
            color: "white"
            style: Text.Outline
            styleColor: "black"
            Behavior on anchors.bottomMargin { NumberAnimation { duration: 180 } }
        }

        // Gestures sit above the media without taking it over: the tap and
        // wheel handlers only watch, so a drag still pans a zoomed picture,
        // and the controls above accept their own clicks first.
        Item {
            id: gestures
            objectName: "viewerGestures"
            anchors.fill: parent

            // Pointer movement over the window brings the controls back.
            // Qt Quick repeats the hover every frame while anything on screen
            // changes, a playing video included, so only a real move counts.
            HoverHandler {
                property point last: Qt.point(-1, -1)
                // A zoomed picture can be dragged, and the hand says so.
                cursorShape: root.pointerHidden ? Qt.BlankCursor
                             : still.interactive ? (still.dragging ? Qt.ClosedHandCursor
                                                                   : Qt.OpenHandCursor)
                             : Qt.ArrowCursor
                onPointChanged: {
                    const at = point.position
                    if (Math.abs(at.x - last.x) >= 1 || Math.abs(at.y - last.y) >= 1) {
                        last = at
                        root.revealChrome()
                    }
                }
            }

            // On a video a click plays or pauses and a double click goes full
            // screen. Pictures take their clicks inside the pan area below:
            // a handler up here takes the press for itself, and a drag on a
            // zoomed picture would never reach it.
            // The resume prompt's buttons take only a passive grab, so their
            // clicks arrive here too and would pause what they just played.
            TapHandler {
                acceptedButtons: Qt.LeftButton
                enabled: Session.isVideo
                property bool onPrompt: false
                onPressedChanged: {
                    if (pressed) {
                        onPrompt = resumePrompt.visible
                                   && resumePrompt.contains(resumePrompt.mapFromItem(null, point.scenePressPosition))
                    }
                }
                onSingleTapped: if (!onPrompt) root.togglePlayback()
                onDoubleTapped: if (!onPrompt) root.setFullScreen(!root.fullScreen)
            }
            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: function (eventPoint) {
                    const at = stage.mapFromItem(null, eventPoint.scenePosition)
                    actionMenu.popup(stage, at.x, at.y)
                }
            }

            // The wheel zooms a picture; a touchpad scroll pans one that is
            // zoomed in, and a pinch zooms.
            WheelHandler {
                target: null
                enabled: !Session.isVideo
                // The default takes mice only, and Qt reports some wheels on
                // Wayland as a touchpad, which then never reached this.
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: function (event) {
                    const at = still.mapFromItem(null, point.scenePosition)
                    // Told apart by what the events do, not by the device's
                    // label: Qt can call a wheel a touchpad, and a wheel can
                    // carry pixel deltas. A touchpad swipe comes in phases
                    // with pixel deltas; a wheel notch has no phase.
                    const touchpad = event.phase !== Qt.NoScrollPhase
                                     && (event.pixelDelta.x !== 0 || event.pixelDelta.y !== 0)
                    if (touchpad && !(event.modifiers & Qt.ControlModifier)) {
                        if (root.viewScale > 0) {
                            still.contentX = Math.max(0, Math.min(still.contentWidth - still.width,
                                                                  still.contentX - event.pixelDelta.x))
                            still.contentY = Math.max(0, Math.min(still.contentHeight - still.height,
                                                                  still.contentY - event.pixelDelta.y))
                        }
                        event.accepted = true
                        return
                    }
                    const delta = event.angleDelta.y !== 0 ? event.angleDelta.y : event.pixelDelta.y
                    if (delta !== 0) {
                        root.zoomBy(Math.pow(1.15, delta / 120), at.x, at.y)
                    }
                    event.accepted = true
                }
            }

            PinchHandler {
                target: null
                enabled: !Session.isVideo
                property real last: 1
                onActiveChanged: last = 1
                onActiveScaleChanged: {
                    if (!active || last <= 0) {
                        return
                    }
                    const at = still.mapFromItem(null, centroid.scenePosition)
                    root.zoomBy(activeScale / last, at.x, at.y, true)
                    last = activeScale
                }
            }

            // Ctrl+drag takes the file itself into another app. Taken over
            // from the pan, which a plain drag keeps.
            DragHandler {
                id: stageFileDrag
                objectName: "viewerStageFileDrag"
                target: null
                acceptedButtons: Qt.LeftButton
                acceptedModifiers: Qt.ControlModifier
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                grabPermissions: PointerHandler.CanTakeOverFromItems
                                 | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                                 | PointerHandler.ApprovesTakeOverByHandlersOfSameType
                onActiveChanged: if (active) root.startFileDrag(stageFileDrag)
            }

            // Mouse side buttons use the viewer's existing file order. Keep
            // their scope here so normal clicks, menus and video controls can
            // still take their own input above this layer.
            MouseArea {
                objectName: "viewerSideButtonNavigation"
                anchors.fill: parent
                acceptedButtons: Qt.BackButton | Qt.ForwardButton
                enabled: Session.count > 1 && !actionMenu.visible && !confirm.visible && !permanentConfirm.visible
                         && !editorChooser.visible
                onClicked: function (mouse) {
                    root.step(mouse.button === Qt.BackButton ? -1 : 1)
                }
            }
        }

        // A file that will not open says why in the middle of the window,
        // with what can still be done with it.
        Item {
            id: errorState
            objectName: "viewerErrorState"
            anchors.centerIn: parent
            width: errorColumn.width
            height: errorColumn.implicitHeight
            visible: root.playbackError !== ""
            // Tab reaches these buttons too; every other key is the viewer's.
            Keys.forwardTo: [keys]

            // A press on the prompt stays here rather than also reaching the
            // tap layer underneath, where it would play or pause.
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.AllButtons
            }

            Column {
                id: errorColumn
                width: Math.min(440 * Theme.controlScale, stage.width - 48)
                spacing: 10

                Icon {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: !Session.isVideo || root.failureKnown
                    name: "warning"
                    size: 30
                    color: Theme.red
                }
                Text {
                    objectName: "viewerErrorTitle"
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: root.errorTitle
                    readonly property bool plain: Session.isVideo && !root.failureKnown
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round((plain ? 13 : 15) * Theme.textScale)
                    font.weight: plain ? Font.Normal : Font.DemiBold
                    color: plain ? Theme.red : Theme.brightForeground
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text
                }
                Text {
                    objectName: "viewerErrorDetail"
                    width: parent.width
                    visible: text !== ""
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: root.errorDetail
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(12 * Theme.textScale)
                    color: Theme.mutedText
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text
                }
                Item { width: 1; height: 2 }
                // Side by side where they fit, stacked in a narrow window or
                // at large text.
                Grid {
                    id: errorActions
                    anchors.horizontalCenter: parent.horizontalCenter
                    readonly property real oneRowWidth: {
                        let width = 0
                        let shown = 0
                        for (let i = 0; i < children.length; ++i) {
                            if (!children[i].visible) continue
                            width += children[i].implicitWidth
                            ++shown
                        }
                        return width + Math.max(0, shown - 1) * columnSpacing
                    }
                    // The row may reach past the text column, as it always
                    // has, but not past the stage.
                    columns: oneRowWidth <= stage.width - 48 ? 4 : 1
                    columnSpacing: 8
                    rowSpacing: 8
                    // Nothing is left to act on once the file has gone.
                    readonly property bool present: root.errorCause !== "missing"

                    PillButton {
                        objectName: "viewerErrorPlay"
                        // Not for a file that is no video at all, or is gone.
                        visible: Session.isVideo && Registry.available("play") && errorActions.present
                                 && root.errorCause !== "not-video" && root.errorCause !== "empty"
                        label: "Open in mpv"
                        onClicked: Registry.run("play", Session.path)
                    }
                    PillButton {
                        objectName: "viewerErrorOpenWith"
                        visible: errorActions.present && Registry.available("open-with")
                        label: "Open with…"
                        shortcut: "Ctrl+O"
                        onClicked: root.perform("open-with")
                    }
                    PillButton {
                        objectName: "viewerErrorShowInFolder"
                        visible: errorActions.present && Registry.available("files")
                        label: "Show in folder"
                        onClicked: root.perform("files")
                    }
                    PillButton {
                        objectName: "viewerErrorTrash"
                        visible: errorActions.present
                        label: "Move to Trash"
                        shortcut: "Del"
                        onClicked: root.requestTrash()
                    }
                }
            }
        }

        // A saved spot is offered rather than jumped to. The prompt takes the
        // keyboard while it shows, so Enter answers it rather than reaching
        // a viewer shortcut, and hands it back to the picture afterwards.
        Rectangle {
            id: resumePrompt
            objectName: "viewerResumePrompt"
            anchors.centerIn: parent
            width: resumeRow.implicitWidth + 16
            height: resumeRow.implicitHeight + 16
            // Solid, like the notices, so it reads over any frame.
            radius: Theme.cornerRadius > 0 ? Theme.cornerRadius + 2 : 4
            color: Osd.panelSolid
            border.width: 1
            border.color: Osd.border
            visible: Session.isVideo && root.resumeAvailable && !root.slideshowRunning
            Accessible.role: Accessible.Grouping
            Accessible.name: "Resume where you left off"
            onVisibleChanged: {
                if (visible) {
                    Qt.callLater(resumePrompt.takeFocus)
                } else if (resumeRow.activeFocusInside) {
                    // The key that answered may still be held: its repeats
                    // must not go on to open the library or pause.
                    root.promptKeyHeld = true
                    keys.forceActiveFocus()
                }
            }
            function takeFocus() {
                if (resumePrompt.visible && !root.blockingActionOpen && !root.sheetOpen)
                    resumeButton.forceActiveFocus(Qt.OtherFocusReason)
            }
            // The prompt's own keys stop in its row; every other key is the
            // viewer's, so F11 and the rest still work.
            Keys.forwardTo: [keys]

            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.AllButtons
            }

            Row {
                id: resumeRow
                readonly property bool activeFocusInside: resumeButton.activeFocus || restartButton.activeFocus
                // Tab moves between the two, Enter and Space press the
                // focused one and never reach Open in library, Escape leaves
                // the video paused at the start, and Left and Right step to
                // the next file rather than stopping at the prompt.
                function ownKey(event) {
                    if ((event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) !== 0)
                        return false
                    return [Qt.Key_Tab, Qt.Key_Backtab, Qt.Key_Escape, Qt.Key_Return, Qt.Key_Enter,
                            Qt.Key_Space, Qt.Key_Left, Qt.Key_Right].indexOf(event.key) >= 0
                }
                Keys.onPressed: function (event) {
                    if (!resumeRow.ownKey(event)) {
                        event.accepted = false
                        return
                    }
                    if (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab) {
                        (resumeButton.activeFocus ? restartButton : resumeButton).forceActiveFocus(Qt.TabFocusReason)
                    } else if (event.key === Qt.Key_Escape) {
                        root.dismissResume()
                    } else if (event.key === Qt.Key_Left || event.key === Qt.Key_Right) {
                        root.step(event.key === Qt.Key_Left ? -1 : 1)
                    }
                    event.accepted = true
                }
                Keys.onReleased: function (event) { event.accepted = resumeRow.ownKey(event) }
                Keys.onShortcutOverride: function (event) { event.accepted = resumeRow.ownKey(event) }
                anchors.centerIn: parent
                spacing: 8

                PillButton {
                    id: resumeButton
                    // Out of the window's Tab chain: Qt would move Tab along
                    // it before the prompt's own keys could keep it here.
                    activeFocusOnTab: false
                    objectName: "viewerResumeButton"
                    label: "Resume from " + transport.clock(root.resumePosition)
                    floating: true
                    osd: true
                    active: true
                    onClicked: root.resumeVideo()
                }
                PillButton {
                    id: restartButton
                    // Out of the window's Tab chain: Qt would move Tab along
                    // it before the prompt's own keys could keep it here.
                    activeFocusOnTab: false
                    objectName: "viewerRestartButton"
                    label: "Start over"
                    floating: true
                    osd: true
                    onClicked: root.restartVideo()
                }
            }
        }
    }

    // Everything below fades with the pointer.
    Item {
        id: chrome
        anchors.fill: parent
        opacity: root.chromeShown ? 1 : 0
        // At once when asked, so Tab can land on a control in the same turn.
        visible: opacity > 0 || root.chromeShown
        Behavior on opacity { NumberAnimation { duration: 220; easing.type: Easing.OutQuad } }
        // A focused control still hears the viewer's shortcuts.
        Keys.forwardTo: [keys]

        // Header: the file and where it sits in the folder, then the three
        // ways out of the picture.
        Item {
            id: header
            objectName: "viewerHeader"
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: 64
            readonly property bool hovered: headerHover.hovered

            HoverHandler { id: headerHover }

            // A dark scrim in every theme: a light one bleaches the top of
            // the frame. Strong enough behind the name for light text over a
            // white picture, gone by the bottom edge.
            Rectangle {
                objectName: "viewerHeaderScrim"
                anchors.fill: parent
                visible: root.stageShowsMedia
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Osd.scrimTop }
                    GradientStop { position: 0.55; color: Osd.scrimMiddle }
                    GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0) }
                }
            }

            Row {
                anchors.left: parent.left
                anchors.leftMargin: 18
                anchors.right: headerButtons.left
                anchors.rightMargin: 12
                anchors.top: parent.top
                anchors.topMargin: 14
                spacing: 10

                Icon {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.favorite
                    name: "star-filled"
                    size: 13
                    color: Theme.yellow
                }

                Text {
                    id: titleText
                    objectName: "viewerTitle"
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, parent.width - counterText.implicitWidth - 30)
                    text: Session.fileName
                    elide: Text.ElideMiddle
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(13 * Theme.textScale)
                    font.weight: Font.DemiBold
                    color: root.stageShowsMedia ? Osd.brightForeground : Theme.brightForeground
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text
                    Accessible.description: "Drag the name, or Ctrl+drag the picture, to copy the file into another app"

                    // The name is a handle for the file: drag it into a file
                    // manager, a browser or a chat.
                    HoverHandler {
                        cursorShape: titleFileDrag.active ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    }
                    DragHandler {
                        id: titleFileDrag
                        objectName: "viewerTitleFileDrag"
                        target: null
                        acceptedButtons: Qt.LeftButton
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                        onActiveChanged: if (active) root.startFileDrag(titleFileDrag)
                    }
                }

                Text {
                    id: counterText
                    objectName: "viewerCounter"
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Session.count > 1
                    text: (Session.index + 1) + " / " + Session.count
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(11 * Theme.textScale)
                    color: root.stageShowsMedia ? Osd.foreground : Theme.foreground
                }
            }

            Row {
                id: headerButtons
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.top: parent.top
                anchors.topMargin: 6
                spacing: 2

                IconButton {
                    objectName: "viewerInfoButton"
                    osd: root.stageShowsMedia
                    icon: "info"
                    toolTip: root.infoOpen ? "Hide details" : "Details"
                    shortcut: root.viewerShortcuts.info
                    active: root.infoOpen
                    onClicked: root.infoOpen = !root.infoOpen
                }
                IconButton {
                    objectName: "viewerLibraryButton"
                    osd: root.stageShowsMedia
                    icon: "grid"
                    toolTip: "Open in library"
                    shortcut: root.viewerShortcuts.library
                    onClicked: Session.openInLibrary()
                }
                IconButton {
                    id: moreButton
                    objectName: "viewerMoreButton"
                    osd: root.stageShowsMedia
                    icon: "more"
                    toolTip: "More"
                    active: actionMenu.visible
                    onClicked: actionMenu.visible
                               ? actionMenu.close()
                               : actionMenu.popup(moreButton,
                                                  moreButton.width - actionMenu.implicitWidth,
                                                  moreButton.height + 6)
                }
            }
        }

        IconButton {
            id: previousButton
            objectName: "viewerPrevious"
            osd: true
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            // Pictures step from the toolbar; a video's bar has no room for it.
            visible: Session.isVideo && Session.count > 1
            raised: true
            implicitWidth: 40
            implicitHeight: 40
            icon: "chevron-left"
            iconSize: 20
            toolTip: "Previous"
            shortcut: ShortcutCatalog.display([ShortcutCatalog.sequence("quick", Session.isVideo ? "step" : "previous")[0]])
            onClicked: root.step(-1)
        }
        IconButton {
            id: nextButton
            objectName: "viewerNext"
            osd: true
            anchors.right: parent.right
            // Clear of the details card while it is open.
            anchors.rightMargin: root.infoOpen ? infoPanel.width + 28 : 14
            anchors.verticalCenter: parent.verticalCenter
            visible: Session.isVideo && Session.count > 1
            raised: true
            implicitWidth: 40
            implicitHeight: 40
            icon: "chevron-right"
            iconSize: 20
            toolTip: "Next"
            shortcut: ShortcutCatalog.display([ShortcutCatalog.sequence("quick", Session.isVideo ? "step" : "previous")[1]])
            onClicked: root.step(1)
        }

        ViewerToolbar {
            id: toolbar
            objectName: "viewerToolbar"
            visible: !Session.isVideo
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 16
            compact: parent.width < 460
            viewControls: !root.imageError
            fitted: root.viewScale === 0 && root.fitMode === "fit"
            canStep: Session.count > 1
            slideshowRunning: root.slideshowRunning
            onZoomOut: root.zoomBy(1 / 1.25)
            onZoomIn: root.zoomBy(1.25)
            onToggleFit: root.toggleFit()
            onPrevious: root.step(-1)
            onNext: root.step(1)
            onSlideshow: root.setSlideshow(!root.slideshowRunning)
            onRotateLeft: root.rotate(false)
            onRotateRight: root.rotate(true)
            flipControls: parent.width >= 600
            flippedHorizontally: root.viewFlipHorizontal
            flippedVertically: root.viewFlipVertical
            canSaveCopy: root.canSaveViewCopy && !root.savingViewCopy
            // A still the editor can write: Save may appear after a turn or
            // flip, so its place is kept from the start.
            saveSlotReserved: !Session.isVideo && !Session.isRaw && !Session.isAnimated
                              && !root.imageError && Session.path !== ""
            saveCopyLabel: root.viewCopyLabel
            onFlipHorizontal: root.flip(true)
            onFlipVertical: root.flip(false)
            onSaveCopy: root.saveViewCopy()
            onTrash: root.requestTrash()
        }

        ViewerFilmstrip {
            id: filmstrip
            objectName: "viewerFilmstrip"
            // Hidden on a window too short to keep the picture in view, and
            // during a slideshow, which is about the one picture.
            visible: Settings.viewerFilmstrip && Session.count > 1 && !root.slideshowRunning
                     && parent.height >= 360
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 26 + (Session.isVideo ? transport.height : toolbar.height)
            width: Math.min(implicitWidth, parent.width - 32, 760)
            count: Session.count
            currentIndex: Session.index
            devicePixelRatio: root.dpr
            onChosen: function (index) {
                slideshowTimer.stop()
                Session.jump(index)
            }
        }

        ViewerTransport {
            id: transport
            objectName: "viewerTransport"
            // Nothing to seek in a video that did not open.
            visible: Session.isVideo && !root.slideshowRunning && !root.videoUnplayable
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 16
            width: Math.min(880, parent.width - 32)
            player: root.player
            source: Session.isVideo ? Session.path : ""
            previewsWanted: Session.isVideo && !root.slideshowRunning
            frameShown: !!root.presentation && root.presentation.ready
            devicePixelRatio: root.dpr
            fullScreen: root.fullScreen
            hasCaptions: (root.player && root.player.subtitleTracks.length > 0)
                         || root.subtitleFiles.length > 0
            captionsOn: root.subtitleChoice > 0
            captionsLabel: {
                const choices = root.subtitleChoices()
                return root.subtitleChoice < choices.length ? choices[root.subtitleChoice].label : ""
            }
            onPlayToggled: root.togglePlayback()
            onFullScreenToggled: root.setFullScreen(!root.fullScreen)
            onCaptionsCycled: root.cycleSubtitles()
            onRateRequested: function (rate) { root.setPlaybackRate(rate) }
            onSeekRequested: function (milliseconds) {
                root.seekTo(milliseconds)
            }
        }
    }

    // Zoom level, said briefly while it changes.
    Rectangle {
        id: zoomBadge
        objectName: "viewerZoomBadge"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        // Above the toolbar, which is up while the zoom is changing.
        anchors.bottomMargin: (toolbar.visible ? toolbar.height + 26 : 22)
                              + (filmstrip.visible && root.chromeShown ? filmstrip.height + 10 : 0)
        width: zoomText.implicitWidth + 20
        height: zoomText.implicitHeight + 10
        radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, height / 2) : 3
        color: Osd.panel
        border.width: 1
        border.color: Osd.border
        opacity: 0
        visible: opacity > 0

        function flash() {
            zoomBadge.opacity = 1
            zoomBadgeTimer.restart()
        }

        Behavior on opacity { NumberAnimation { duration: 180 } }

        Text {
            id: zoomText
            anchors.centerIn: parent
            text: root.viewScale > 0 ? root.zoomPercent + "%"
                  : (root.fitMode === "width" ? "Fit width" : root.fitMode === "fill" ? "Fill"
                     : root.fitMode === "shrink" ? "Fit without enlarging" : "Fit")
                    + "  ·  " + root.zoomPercent + "%"
            font.family: Theme.fontFamily
            font.pixelSize: Math.round(11 * Theme.textScale)
            color: Osd.brightForeground
        }
        Timer {
            id: zoomBadgeTimer
            interval: 1100
            onTriggered: zoomBadge.opacity = 0
        }
    }

    // Results, said where the eye already is.
    Rectangle {
        id: toast
        objectName: "viewerStatus"
        readonly property bool undoable: root.undoId > 0 && root.undoId === Settings.latestUndoId
        // Beside the details while they are open, not under them, so the
        // message and its Undo stay in sight and in reach. A window too
        // narrow for that puts it under the details, across the window,
        // and over their foot when they reach the bottom.
        readonly property real sideRoom: infoPanel.visible ? infoPanel.x - 8 : parent.width
        readonly property bool beside: !infoPanel.visible || sideRoom - 32 >= 200
        readonly property real room: beside ? sideRoom : parent.width
        x: Math.round((room - width) / 2)
        y: beside ? 58 : Math.max(58, Math.min(infoPanel.y + infoPanel.height + 8,
                                               infoPanel.bottomLimit - height))
        z: beside ? 0 : 1
        width: Math.max(0, Math.min(toastText.implicitWidth + 28
                                    + (undoable ? undoButton.implicitWidth - 6 : 0), room - 32))
        // Tall enough for Undo to be a whole button, not a word to aim at.
        height: Math.max(toastText.implicitHeight + 14, undoable ? undoButton.implicitHeight : 0)
        // Read out as it appears, the way a notification is.
        Accessible.role: Accessible.AlertMessage
        Accessible.name: root.status
        Accessible.ignored: !visible
        // A focused Undo still hears the viewer's shortcuts.
        Keys.forwardTo: [keys]
        radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, height / 2) : 3
        color: Osd.panelSolid
        border.width: 1
        border.color: Osd.border
        opacity: root.status !== "" ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 160; easing.type: Easing.OutQuad } }

        Text {
            id: toastText
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, parent.width - 28
                            - (toast.undoable ? undoButton.implicitWidth - 6 : 0))
            // A narrow toast beside the details wraps rather than losing
            // what it says.
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
            text: root.status
            font.family: Theme.fontFamily
            font.pixelSize: Math.round(12 * Theme.textScale)
            color: Osd.accent
            Accessible.ignored: true
        }

        // The toast's full height, and in the Tab order while it shows.
        IconButton {
            id: undoButton
            objectName: "viewerUndoButton"
            osd: true
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            visible: toast.undoable
            // Not behind a prompt, sheet or menu.
            enabled: !root.blockingActionOpen
            label: "Undo"
            toolTip: "Undo"
            shortcut: ShortcutCatalog.quickHints.undo
            onClicked: root.undo()
        }
    }

    // A picture that shows but is cut off says so while it is open, since
    // the grey part looks like the picture itself.
    Rectangle {
        id: pictureWarning
        objectName: "viewerPictureWarning"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 58 + (toast.visible ? toast.height + 8 : 0)
        width: Math.min(warningText.implicitWidth + 46, parent.width - 48)
        height: warningText.height + 12
        radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, height / 2) : 3
        color: Osd.panelSolid
        border.width: 1
        border.color: root.shade(Theme.yellow, 0.5)
        visible: !Session.isVideo && Session.pictureWarning !== "" && !root.imageError
        Accessible.role: Accessible.AlertMessage
        Accessible.name: "Cut off. " + Session.pictureWarning

        Row {
            anchors.left: parent.left
            anchors.leftMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            Icon {
                anchors.verticalCenter: parent.verticalCenter
                name: "warning"
                size: 14
                color: Theme.yellow
            }
            Text {
                id: warningText
                anchors.verticalCenter: parent.verticalCenter
                // Wrapped rather than cut short in a narrow window.
                width: pictureWarning.width - 46
                text: Session.pictureWarning
                wrapMode: Text.WordWrap
                maximumLineCount: 4
                elide: Text.ElideRight
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(12 * Theme.textScale)
                color: Osd.foreground
            }
        }
    }

    // Carries the outgoing drag; startFileDrag() sets its picture.
    Item {
        id: fileDrag
        objectName: "viewerFileDrag"
        Drag.dragType: Drag.Automatic
        Drag.supportedActions: Qt.CopyAction
        Drag.proposedAction: Qt.CopyAction
        Drag.mimeData: root.dragMimeData
        Drag.onDragFinished: root.finishFileDrag()
    }

    DropArea {
        id: dropTarget
        objectName: "viewerDropArea"
        anchors.fill: parent
        keys: ["text/uri-list"]
        enabled: !root.blockingActionOpen
        // The file this window is dragging out is not dropped back on it.
        onEntered: function (drag) {
            if (root.draggingOut || !drag.hasUrls) drag.accepted = false
            else drag.accept(Qt.CopyAction)
        }
        onDropped: function (drop) {
            if (root.draggingOut || !drop.hasUrls) return
            drop.accept(Qt.CopyAction)
            root.openDropped(drop.urls)
        }
    }
    DropHighlight {
        objectName: "viewerDropHighlight"
        shown: dropTarget.containsDrag && !root.draggingOut
        label: "Drop to open here"
    }

    ViewerInfoPanel {
        id: infoPanel
        objectName: "viewerInfoPanel"
        blockingActionOpen: root.blockingActionOpen
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.topMargin: 58
        anchors.rightMargin: 14
        // Clear of the toolbar, transport and filmstrip under it: a long
        // list of tags scrolls inside the panel instead.
        readonly property real bottomLimit: {
            let bottom = parent.height - 16
            for (const bar of [toolbar, transport, filmstrip]) {
                if (bar.visible && bar.x + bar.width > x) bottom = Math.min(bottom, bar.y - 8)
            }
            return bottom
        }
        height: Math.min(implicitHeight, Math.max(0, bottomLimit - y))
        visible: root.infoOpen
        fileName: Session.fileName
        folder: Session.folder
        filePath: Session.deletionPath
        resolvedPath: Session.path !== Session.deletionPath ? Session.path : ""
        technical: {
            const parts = []
            if (Session.isVideo) {
                if (root.player && root.player.duration > 0) {
                    parts.push(transport.clock(root.player.duration))
                }
            } else if (root.sourceWidth > 0) {
                parts.push(Math.round(root.sourceWidth) + " × " + Math.round(root.sourceHeight))
            }
            return parts.join("  ·  ")
        }
        sizeLabel: Session.sizeLabel
        dateLabel: Session.dateLabel
        rating: root.rating
        favorite: root.favorite
        lines: MediaInfo.path === Session.path ? MediaInfo.lines : []
        coordinates: MediaInfo.path === Session.path ? MediaInfo.coordinates : ""
        loading: MediaInfo.path === Session.path && MediaInfo.loading
        Keys.forwardTo: [keys]
        onRateRequested: function (stars) { root.rate(stars) }
        onFavoriteToggled: root.toggleFavorite()
        onFolderRequested: root.perform("files")
        onCopyPathRequested: root.copyPath(false)
        onCopyNameRequested: root.copyPath(true)
        onCopyLocationRequested: root.say(Actions.copyPlainText(coordinates) ? "Location copied"
                                                                         : "Could not copy the location")
    }

    Component {
        id: topMenuRow
        ViewerMenuItem {
            onTriggered: if (row.id) root.performMenuAction(row.id)
        }
    }

    ViewerMenu {
        id: actionMenu
        objectName: "viewerMenu"
        hostWindow: root
        // Modal, undimmed: the press that closes the menu is consumed here
        // rather than also landing on the picture under it.
        modal: true
        dim: false
        rows: root.menuGroups.top
        readonly property var entries: root.menuEntries()
        onRowsChanged: root.rebuildMenu(actionMenu)
        Component.onCompleted: root.rebuildMenu(actionMenu)
        onClosed: {
            if (!shortcutHelp.visible) root.restoreFocusAfterPrompt()
            const id = root.pendingMenuAction
            root.pendingMenuAction = ""
            if (id !== "") root.perform(id)
        }
        // The row that opens a submenu.
        delegate: ViewerMenuItem {}
    }

    // The submenus. Each fits the window on its own and scrolls like the top.
    ViewerMenu {
        id: viewMenu
        objectName: "viewerSubmenu_view"
        groupId: "view"
        parentViewerMenu: actionMenu
        title: "View"
        hostWindow: root
        rows: root.menuGroups.view
        onRowsChanged: root.rebuildMenu(viewMenu)
        Component.onCompleted: root.rebuildMenu(viewMenu)
        delegate: ViewerMenuItem {}
    }
    ViewerMenu {
        id: sortMenu
        objectName: "viewerSubmenu_sort"
        groupId: "sort"
        parentViewerMenu: viewMenu
        title: "Sort"
        hostWindow: root
        rows: root.menuGroups.sort
        Repeater {
            model: sortMenu.rows
            ViewerMenuItem {
                required property var modelData
                row: modelData
                onTriggered: root.performMenuAction(modelData.id)
            }
        }
    }
    ViewerMenu {
        id: shareMenu
        objectName: "viewerSubmenu_share"
        groupId: "share"
        parentViewerMenu: actionMenu
        title: "Share"
        hostWindow: root
        rows: root.menuGroups.share
        Repeater {
            model: shareMenu.rows
            ViewerMenuItem {
                required property var modelData
                row: modelData
                onTriggered: root.performMenuAction(modelData.id)
            }
        }
    }
    ViewerMenu {
        id: editMenu
        objectName: "viewerSubmenu_edit"
        groupId: "edit"
        parentViewerMenu: actionMenu
        title: "Edit"
        hostWindow: root
        rows: root.menuGroups.edit
        Repeater {
            model: editMenu.rows
            ViewerMenuItem {
                required property var modelData
                row: modelData
                onTriggered: root.performMenuAction(modelData.id)
            }
        }
    }

    ShortcutHelp {
        id: shortcutHelp
        objectName: "viewerShortcutHelp"
        video: Session.isVideo
        animated: Session.isAnimated
        audioChoices: root.hasAudioChoices
        sidecarSubtitles: root.externalSubtitle !== ""
        onClosed: root.restoreFocusAfterPrompt()
    }

    EditorChooser {
        id: editorChooser
        objectName: "editorChooser"
        onClosed: root.restoreFocusAfterPrompt()
    }

    ConfirmSheet {
        id: confirm
        objectName: "viewerConfirm"
        property var target: ({})
        property int index: 0
        property int serial: 0
        property string path: ""
        property string viewedPath: ""
        title: "Move this item to Trash?"
        confirmLabel: "Move to Trash"
        onAccepted: {
            const target = confirm.target
            const index = confirm.index
            const serial = confirm.serial
            confirm.target = ({})
            confirm.path = ""
            if (target.path === undefined) return
            root.trashTarget(target, index, serial)
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterPrompt()
    }

    RenameSheet {
        id: renameSheet
        objectName: "viewerRenameSheet"
        // The file the viewer showed, which a renamed link still points at.
        property string viewedPath: ""
        onRenamed: function (oldPath, newPath, fileName) {
            root.finishRename(oldPath, newPath, fileName, renameSheet.renamedMediaPath)
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterPrompt()
    }

    FolderDialog {
        id: folderPicker
        objectName: "viewerFolderPicker"
        property var target: ({})
        property bool copy: false
        onAccepted: {
            const target = folderPicker.target
            folderPicker.target = ({})
            if (target.path !== undefined) root.transferTo(target, selectedFolder.toString(), folderPicker.copy)
        }
        onRejected: folderPicker.target = ({})
        onVisibleChanged: if (!visible) root.restoreFocusAfterPrompt()
    }

    ConfirmSheet {
        id: permanentConfirm
        objectName: "viewerPermanentConfirm"
        property var target: ({})
        property string path: ""
        property string viewedPath: ""
        title: "Permanently delete this file?"
        confirmLabel: "Delete permanently"
        onAccepted: {
            const target = permanentConfirm.target
            const viewedPath = permanentConfirm.viewedPath
            permanentConfirm.path = ""
            permanentConfirm.target = ({})
            root.deletePermanently(target, viewedPath)
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterPrompt()
    }

    // The keyboard. One handler rather than window shortcuts: shifted pairs
    // were ambiguous as Shortcuts on a real keyboard, and a single place keeps
    // the medium-specific meanings readable.
    ViewerKeys {
        id: keys
        objectName: "viewerKeys"
        focus: true
        // The picture's place in the Tab order, after the last control.
        activeFocusOnTab: true
        viewer: root
        Accessible.role: Accessible.Graphic
        Accessible.name: Session.fileName !== "" ? Session.fileName : "Omaroll"
        Accessible.description: Session.count > 1 ? (Session.index + 1) + " of " + Session.count : ""
    }
}
