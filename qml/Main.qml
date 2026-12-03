import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import Omaroll

ApplicationWindow {
    id: root
    readonly property bool tooltipsBlocked: root.popupOpen
    property bool keyboardNavigation: false
    TapHandler { acceptedButtons: Qt.AllButtons; onPressedChanged: if (pressed) root.keyboardNavigation = false }

    width: 1180
    height: 780
    minimumWidth: 560
    minimumHeight: 420
    visible: true
    title: "Omaroll"

    // The window paints nothing. Chrome carries the theme's alpha, and every
    // thumbnail is drawn opaque on top of it.
    color: "transparent"

    // Called only by the opt-in startup trace, before scene synchronization.
    // A decode failure is settled for slideshow purposes, but is not ready media.
    function startupReadiness() {
        if (modalOpen || popupOpen) return 0
        if (detail.visible) {
            return detail.imageReady && InitialPaths.length > 0
                    && detail.path === InitialPaths[0] ? 2 : 0
        }
        return !Library.scanning && library.viewportReady() ? 4 : 0
    }

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    function formatCount(value) {
        return Number(value).toLocaleString(Qt.locale(), "f", 0)
    }

    // Destructive actions act on a path captured when the sheet opened, not on
    // whatever is selected when it is confirmed. A rescan or sort change can
    // move the selection under a modal, and trashing the wrong file is
    // unforgivable.
    property var pendingDeleteTarget: ({})
    property var pendingDuplicateKeep: ({})
    property var pendingDeleteBatch: []
    // While a collection rename is in flight the old name is gone from the
    // model before the new one is known, so the filter-clearing handlers are
    // held off and onSaved repoints the active filter instead.
    property bool renamingCollection: false
    property string renameFilterBefore: ""
    property int visibilityBeforeViewerFullScreen: Window.Windowed
    property bool viewerFolderOnly: false

    // A modal above the library, and possibly above the viewer. Whatever sits
    // under an open sheet is disabled outright: pointer handlers take passive
    // grabs, so a scrim alone does not stop a tap on a sheet's control from
    // also reaching the tile, pill or viewer button under it.
    readonly property bool modalOpen: confirm.visible || permanentConfirm.visible || matteSheet.visible
                                      || correctionSheet.visible
                                      || batchSheet.visible
                                      || compareSheet.visible
                                      || libraryBrowser.visible || settingsSheet.visible || shortcutHelp.visible
                                      || albumNameSheet.visible
                                      || exportSheet.visible || renameSheet.visible
                                      || tailscaleSheet.visible || textReviewSheet.visible
                                      || editorChooser.visible || folderDropConfirm.visible
                                      || launchRestore.visible
    readonly property bool anySheetOpen: modalOpen || detail.visible
    // The keyboard is in the sidebar, whose rows are albums, tags, dates and
    // folders. A file key pressed there must not act on whichever tile is
    // current in the grid: Shift+Del would delete a file nobody is looking at.
    readonly property bool sidebarFocused: {
        for (let item = activeFocusItem; item; item = item.parent) {
            if (item === folderSidebar) return true
        }
        return false
    }
    // A text field or editor has the keyboard: an inline rename, a field in
    // a sheet or popup. Letters with Alt belong to it, not the library.
    readonly property bool typing: activeFocusItem !== null && activeFocusItem.cursorPosition !== undefined
                                   && activeFocusItem.readOnly !== true
    // A popup menu is up; the press that closes it must not also land under it.
    readonly property bool folderSidebarFits: width >= 760
    readonly property bool folderSidebarVisible: Settings.showFolderSidebar && folderSidebarFits
    // Below the sidebar's width the choice is kept for a wider window, and
    // the button and F9 say why nothing appears rather than flip it unseen.
    function toggleFolderSidebar() {
        if (!root.folderSidebarFits) {
            root.say("Widen the window to show the folder sidebar")
            return
        }
        Settings.showFolderSidebar = !Settings.showFolderSidebar
    }
    readonly property bool popupOpen: folderSidebar.menuOpen || filters.menuOpen || albumActionMenu.visible || dateJump.visible || contextMenu.visible || detail.contextMenuOpen
    // A menu takes the keyboard while it is up and does not give it back to
    // the grid on its own, which left the arrow keys dead until a tile was
    // clicked.
    onPopupOpenChanged: {
        if (!popupOpen && !anySheetOpen) {
            // Jump to date dismissed: back to the pill that opened it.
            const opener = dateJump.takeOpener()
            if (root.canTakeFocusBack(opener)) opener.forceActiveFocus(Qt.OtherFocusReason)
            else if (folderSidebar.activeFocus) folderSidebar.focusAfterMenu()
            else library.forceActiveFocus()
        }
    }

    // The first-run library offers the window rules until they are installed
    // or turned down.
    function offersWindowRules(reason) {
        return reason === "library" && Theme.omarchyAvailable
            && Settings.windowRules === "available" && !Settings.windowRulesOfferDismissed
    }

    function say(message) {
        notice.text = message
        notice.undoId = 0
        noticeTimer.interval = 4200
        noticeTimer.restart()
    }

    // A result that can be taken back: the footer offers Undo for a while, as
    // long as nothing newer has joined the undo history.
    function sayUndoable(message, id) {
        root.say(message)
        notice.undoId = id
        if (id > 0) {
            noticeTimer.interval = 8000
            noticeTimer.restart()
        }
    }

    // Ctrl+Z and the footer's Undo: whatever happened last, marks or Trash.
    function undo() {
        if (!Settings.canUndo()) return
        const message = Settings.undo()
        if (message !== "") root.say(message)
    }

    function organizationStatus(message) {
        root.say(Settings.organizationError || message)
    }

    // The control that had the keyboard before a sheet, prompt or menu took
    // it, such as the header's Trash button or the preview's Trash action.
    // It gets the keyboard back when the sheet closes, if it can still take
    // it; otherwise the preview or the grid does, as before. It is taken as
    // the sheet opens: while one closes, focus passes through other items.
    property Item focusBeforeSheet: null
    property Item focusOutsideSheets: null
    onActiveFocusItemChanged: {
        if (activeFocusItem !== null && !root.modalOpen && !root.popupOpen
                && !root.insideSheet(activeFocusItem))
            root.focusOutsideSheets = activeFocusItem
    }
    // A sheet can take the keyboard as it shows, before modalOpen has
    // caught up with it.
    function insideSheet(item) {
        const sheets = [confirm, permanentConfirm, folderDropConfirm, launchRestore, matteSheet,
                        correctionSheet, batchSheet, compareSheet, libraryBrowser, settingsSheet,
                        albumNameSheet, exportSheet, renameSheet, tailscaleSheet, textReviewSheet,
                        editorChooser]
        for (let at = item; at; at = at.parent) {
            if (sheets.indexOf(at) >= 0) return true
        }
        return false
    }
    onModalOpenChanged: if (modalOpen) root.focusBeforeSheet = root.focusOutsideSheets
    // A control on the library's own chrome that can still take the keyboard.
    // The grid and the preview are left out: they put focus back on their
    // own current tile or action.
    function canTakeFocusBack(item) {
        if (!item || !item.visible || !item.enabled || !item.activeFocusOnTab) return false
        for (let at = item; at; at = at.parent) {
            if (at === library || at === detail) return false
            if (at === root.contentItem) return true
        }
        return false
    }

    function restoreFocusAfterSheet() {
        Qt.callLater(function () {
            const before = root.focusBeforeSheet
            if (!root.modalOpen && root.canTakeFocusBack(before)) {
                before.forceActiveFocus(Qt.OtherFocusReason)
            } else if (detail.visible) {
                detail.restoreFocus()
            } else if (!root.modalOpen) {
                library.forceActiveFocus()
            }
        })
    }

    function setViewerFullScreen(enabled) {
        if (enabled) {
            root.visibilityBeforeViewerFullScreen = root.visibility
            root.visibility = Window.FullScreen
        } else {
            root.visibility = root.visibilityBeforeViewerFullScreen === Window.FullScreen
                              ? Window.Windowed : root.visibilityBeforeViewerFullScreen
        }
    }

    function currentPath() { return Captures.pathAt(library.currentIndex) }

    function frameStamp(milliseconds) {
        const value = Math.max(0, Math.floor(milliseconds))
        const hours = Math.floor(value / 3600000)
        const minutes = Math.floor((value % 3600000) / 60000)
        const seconds = Math.floor((value % 60000) / 1000)
        const millis = value % 1000
        const pad = function (number, width) { return String(number).padStart(width, "0") }
        return (hours > 0 ? pad(hours, 2) + "h" : "")
               + pad(minutes, 2) + "m" + pad(seconds, 2) + "s" + pad(millis, 3)
    }

    function openExport(paths, knownVideo) {
        if (paths.length === 0) {
            return
        }
        if (!Registry.available("export")) {
            root.say("omarchy-transcode comes with Omarchy and is not on this system")
            return
        }
        const firstRow = Captures.rowOf(paths[0])
        if (firstRow < 0 || Captures.isDocumentAt(firstRow)) {
            root.say("PDF documents cannot be converted here")
            return
        }
        const video = knownVideo === undefined ? Captures.isVideoAt(firstRow) : knownVideo
        for (const path of paths) {
            const row = Captures.rowOf(path)
            if (row < 0 || Captures.isDocumentAt(row)
                    || Captures.isVideoAt(row) !== video) {
                root.say("Select only pictures or only videos to convert together")
                return
            }
        }
        exportSheet.open(paths, video)
    }

    // Every action funnels through here so a keystroke, a click in the detail
    // sidebar and a bulk operation all take the same path.
    function perform(id, path, knownVideo) {
        root.performForTargets(id, path, knownVideo, undefined)
    }

    function performForTargets(id, path, knownVideo, targetPaths) {
        if (path === "") {
            return
        }

        if (id === "copy-path" || id === "copy-name") {
            const entry = Captures.deletionPathAt(Captures.rowOf(path))
            const text = id === "copy-path" ? entry : entry.substring(entry.lastIndexOf("/") + 1)
            root.say(Actions.copyPlainText(text)
                     ? (id === "copy-path" ? "Copied path" : "Copied file name") : "Could not copy text")
            return
        }

        // A letter pressed on the wrong medium: say so rather than hand a PNG
        // to omacut or an mp4 to the matte composer.
        const row = Captures.rowOf(path)
        const video = knownVideo === undefined ? Captures.isVideoAt(row) : knownVideo
        const document = row >= 0 && Captures.isDocumentAt(row)
        if (id !== "open" && id !== "companion" && id !== "preview" && id !== "organize" && id !== "permanent-delete" && !Registry.appliesToKind(id, video, document, path)) {
            root.say(id === "develop" || id === "choose-editor" ? "That action is for camera raws"
                     : document ? "That action does not apply to documents"
                     : video ? "That one is for screenshots and pictures"
                     : Registry.appliesToKind(id, false, false) ? "That one cannot open camera raws"
                             : "That one is for recordings and videos")
            return
        }

        switch (id) {
        case "preview":
            if (detail.visible && detail.path === path) return
            root.openDetail(row, false)
            return
        case "organize":
            albumActionMenu.targetPaths = [path]
            root.popupAlbumMenuAtContextMenu()
            return
        case "companion": {
            const companion = Captures.companionPathAt(row)
            if (companion !== "") root.openPaths([companion])
            return
        }
        case "develop":
        case "choose-editor":
            editorChooser.request(path, id === "choose-editor")
            return
        case "matte":
            if (Matte.busy) { root.say("Background is still saving"); return }
            matteSheet.path = path
            matteSheet.fileName = path.substring(path.lastIndexOf("/") + 1)
            matteSheet.open()
            return
        case "corrections":
            correctionSheet.open(path, path.substring(path.lastIndexOf("/") + 1))
            return
        case "correctionsbatch": {
            const checked = targetPaths !== undefined ? targetPaths
                            : library.checkedCount > 1 ? library.checkedPaths() : []
            if (checked.length < 2) {
                root.say("Select two or more pictures to correct together")
                return
            }
            if (!root.allCorrectable(checked)) {
                root.say("Select only ordinary pictures to correct together")
                return
            }
            batchSheet.open(checked)
            return
        }
        case "similar":
            root.findSimilar(path)
            return
        case "compare": {
            const targets = targetPaths !== undefined ? targetPaths
                            : library.checkedCount > 1 ? library.checkedPaths() : []
            const still = root.comparisonPaths(path, targets)
            if (still.length < 2) {
                root.say("Select two or more pictures, or open one with copies to compare")
                return
            }
            compareSheet.open(still)
            return
        }
        case "tailscale":
            tailscaleSheet.open([path])
            return
        case "export":
            root.openExport([path], video)
            return
        case "rename":
            renameSheet.open(Captures.deletionPathAt(row), Captures.fileNameAt(row), path)
            return
        case "ocr":
            if (!TextIndex.available) {
                root.say("Text recognition needs tesseract")
                return
            }
            textReviewSheet.open(path, Captures.fileNameAt(row))
            return
        case "play":
            Registry.runBatchWith("play", {"seek": (Math.max(0, detail.visible && detail.path === path ? detail.playbackPosition : 0) / 1000).toFixed(3)}, [path])
            return
        case "frame": {
            if (!detail.visible || detail.path !== path || !video) {
                root.say("Open a video and choose the frame first")
                return
            }
            const position = Math.max(0, detail.playbackPosition)
            Registry.runBatchWith("frame",
                                  {"seek": (position / 1000).toFixed(3),
                                   "frame": root.frameStamp(position)},
                                  [path])
            return
        }
        case "favorite":
            Settings.toggleFavorite(path)
            root.organizationStatus(Settings.isFavorite(path) ? "Added to favourites" : "Removed from favourites")
            return
        case "hide":
            Settings.toggleHidden(path)
            root.organizationStatus(Settings.isHidden(path) ? "Hidden" : "Shown again")
            return
        case "trash":
            root.requestDelete(path)
            return
        case "permanent-delete":
            root.requestPermanentDelete([path])
            return
        case "open":
            Actions.open(path)
            return
        default:
            Registry.run(id, path)
        }
    }

    // Space runs the user's default action for the medium.
    function performPrimary(index) {
        if (index < 0) {
            return
        }
        const video = Captures.isVideoAt(index)
        const document = Captures.isDocumentAt(index)
        const action = document ? Registry.primaryActionForKind(false, true)
                                : (video ? Settings.videoPrimaryAction : Settings.imagePrimaryAction)
        if (action !== "preview" && (!Registry.available(action)
                || !Registry.appliesToKind(action, video, document, Captures.pathAt(index)))) {
            root.openDetail(index, false)
            root.say("Preferred action is unavailable; opened in Omaroll")
            return
        }
        root.perform(action, Captures.pathAt(index), video)
    }

    function dismissTopLayer() {
        if (launchRestore.visible) {
            // Unanswered: Settings keeps Restore, and the next launch asks again.
            launchRestore.close()
        } else if (confirm.visible) {
            confirm.close()
        } else if (permanentConfirm.visible) {
            permanentConfirm.close()
        } else if (folderDropConfirm.visible) {
            folderDropConfirm.close()
        } else if (editorChooser.visible) {
            editorChooser.close()
        } else if (exportSheet.visible) {
            exportSheet.close()
        } else if (renameSheet.visible) {
            renameSheet.close()
        } else if (tailscaleSheet.visible) {
            tailscaleSheet.close()
        } else if (textReviewSheet.visible) {
            textReviewSheet.close()
        } else if (libraryBrowser.visible) {
            libraryBrowser.close()
        } else if (settingsSheet.visible) {
            settingsSheet.close()
        } else if (matteSheet.visible) {
            matteSheet.close()
        } else if (correctionSheet.visible) {
            correctionSheet.close()
        } else if (batchSheet.visible) {
            batchSheet.close()
        } else if (compareSheet.visible) {
            compareSheet.close()
        } else if (albumNameSheet.visible) {
            albumNameSheet.close()
        } else if (detail.visible) {
            detail.dismiss()
        }
    }

    // A persisted Downloads filter with Downloads switched off would show
    // "Nothing matches" under a bar with no active pill.
    function reconcileFilter() {
        if (Captures.kindFilter === filters.kindDownload && !Settings.scanDownloads) {
            Captures.kindFilter = filters.kindAll
        }
    }
    Component.onCompleted: {
        root.reconcileFilter()
        if (InitialPaths.length > 0) {
            root.openPaths(InitialPaths)
        } else if (InitialFolderPath !== "") {
            root.openFolder(InitialFolderPath)
        }
        Qt.callLater(function () {
            if (!root.anySheetOpen && !root.popupOpen && !filters.searchActive) {
                library.forceActiveFocus()
            }
        })
    }
    Connections {
        target: Settings
        function onOrganizationErrorChanged() {
            if (Settings.organizationError !== "") root.say(Settings.organizationError)
        }
        function onScanDownloadsChanged() { root.reconcileFilter() }
        function onAlbumsChanged() {
            if (root.renamingCollection || Captures.albumFilter === "") {
                return
            }
            if (Settings.albumNames.indexOf(Captures.albumFilter) < 0) {
                Captures.setAlbumFilter("", [])
            } else {
                Captures.setAlbumFilter(Captures.albumFilter,
                                        Settings.albumPaths(Captures.albumFilter))
            }
        }
        function onTagsChanged() {
            if (root.renamingCollection || Captures.tagFilter === "") {
                return
            }
            if (Settings.tagNames.indexOf(Captures.tagFilter) < 0) {
                Captures.setTagFilter("", [])
                Captures.clearSmartCollection()
            } else {
                Captures.setTagFilter(Captures.tagFilter,
                                      Settings.tagPaths(Captures.tagFilter))
            }
        }
        function onSmartCollectionsChanged() {
            if (Captures.smartCollectionFilter !== ""
                    && Settings.smartCollectionNames.indexOf(
                        Captures.smartCollectionFilter) < 0) {
                Captures.clearSmartCollection()
            }
        }
    }

    // A laptop that slept through midnight fires no timer, so the labels are
    // checked whenever the window comes back.
    onActiveChanged: if (active) Library.checkDayRollover()

    // "Open with Omaroll" on a file: once the scan that includes it lands,
    // select it and open straight into its actions.
    property string pendingInitialPath: ""
    property var viewerPaths: []
    // A file a tracked action just saved: select it once the scan lands, but
    // stay in the grid rather than opening the viewer over whatever the user
    // is doing now. Filters are only cleared when they would hide it.
    property string pendingRevealPath: ""
    property string pendingRenamedCheck: ""
    function showAllMedia(folder) {
        Captures.setExplicitPaths([])
        // Leave a Find similar review first: leaving puts its saved scope
        // back, which the lines below then clear.
        Captures.similarOnly = false
        Captures.duplicatesOnly = false
        Captures.kindFilter = filters.kindAll
        Captures.searchText = ""
        Captures.favoritesOnly = false
        Captures.clearDateRange()
        Captures.setTagFilter("", [])
        Captures.cameraFilter = ""
        Captures.lensFilter = ""
        Captures.minimumRating = 0
        Captures.clearSmartCollection()
        Captures.setAlbumFilter("", [])
        Captures.folderFilter = folder === undefined ? "" : folder
    }
    function openFolder(path) {
        root.viewerPaths = []
        root.pendingInitialPath = ""
        root.showAllMedia(path)
        library.forceActiveFocus()
    }
    function openPath(path) {
        root.openPaths([path])
    }
    function openPaths(paths) {
        if (paths.length === 0) return
        root.pendingInitialPath = ""
        root.viewerPaths = paths.length > 1 ? Array.from(paths) : []
        // An explicit Open With request wins over a stale library filter.
        const folder = paths.length > 1 ? ""
                       : paths[0].substring(0, paths[0].lastIndexOf("/"))
        root.showAllMedia(folder)
        Captures.setExplicitPaths(paths)
        for (const path of paths) {
            if (Settings.isHidden(path)) Captures.showHidden = true
        }
        root.pendingInitialPath = paths[0]
        root.finishPendingOpen()
    }
    // Find similar, from the grid, the preview or a viewer: the similar
    // review narrowed to this picture's set. The view is put aside first, so
    // a kind, favourites, folder or search cannot split the set; leaving the
    // review (its chip, Escape or the mouse's Back button) puts it back.
    function findSimilar(path) {
        root.pendingInitialPath = ""
        if (detail.visible) detail.close()
        Captures.findSimilar(path)
        library.forceActiveFocus()
    }
    function finishPendingOpen() {
        const row = Captures.rowOf(root.pendingInitialPath)
        if (row >= 0) {
            root.pendingInitialPath = ""
            library.pick(row)
            root.viewerFolderOnly = root.viewerPaths.length === 0
            root.openDetail(row)
        }
    }
    function refreshOpenDetail() {
        if (!detail.visible || detail.path === "") {
            return
        }
        const row = Captures.rowOf(detail.path)
        if (row < 0) {
            return
        }
        const video = Captures.isVideoAt(row)
        const document = Captures.isDocumentAt(row)
        const animated = Captures.isAnimatedAt(row)
        if (detail.isVideo !== video || detail.isDocument !== document
                || detail.isAnimatedImage !== animated) {
            const path = detail.path
            detail.path = ""
            detail.isVideo = video
            detail.isDocument = document
            detail.isAnimatedImage = animated
            detail.path = path
            detail.open()
        }
        detail.fileName = Captures.fileNameAt(row)
        detail.kind = Captures.kindAt(row)
        detail.kindLabel = Captures.kindLabelAt(row)
        detail.dayLabel = Captures.dayLabelAt(row)
        detail.timeLabel = Captures.timeLabelAt(row)
        detail.sizeLabel = Captures.sizeLabelAt(row)
        detail.stamp = Captures.stampAt(row)
        detail.thumbnailVersion = Captures.thumbnailVersionAt(row)
        detail.canNavigate = root.adjacentViewerPath(detail.path, 1) !== ""
        if (!detail.isVideo && !detail.isDocument) {
            Qr.inspect(detail.path)
        }
    }
    Connections {
        target: Captures
        function onDataChanged() { root.refreshOpenDetail() }
        function onCountChanged() {
            if (root.pendingRenamedCheck !== "" && Captures.rowOf(root.pendingRenamedCheck) >= 0) {
                const renamed = root.pendingRenamedCheck
                root.pendingRenamedCheck = ""
                Qt.callLater(function() {
                    if (Captures.rowOf(renamed) >= 0 && !library.isChecked(renamed)) library.toggleChecked(renamed)
                })
            }
            if (detail.visible) {
                const detailRow = Captures.rowOf(detail.path)
                if (detailRow < 0) {
                    detail.close()
                    root.say("That file is no longer available")
                } else {
                    root.refreshOpenDetail()
                }
            }
            if (root.pendingRevealPath !== "") {
                let revealRow = Captures.rowOf(root.pendingRevealPath)
                if (revealRow < 0 && Library.rowOf(root.pendingRevealPath) >= 0) {
                    // Scanned in but hidden by the current view; bring the
                    // library to it the way "Open with" does.
                    root.showAllMedia(root.pendingRevealPath.substring(
                        0, root.pendingRevealPath.lastIndexOf("/")))
                    revealRow = Captures.rowOf(root.pendingRevealPath)
                }
                if (revealRow >= 0) {
                    const revealPath = root.pendingRevealPath
                    root.pendingRevealPath = ""
                    // GridView preserves the old current item while proxy rows
                    // move, one polish after this signal. Select the new file
                    // after that adjustment so it cannot overwrite us.
                    Qt.callLater(function () {
                        const stableRow = Captures.rowOf(revealPath)
                        if (stableRow >= 0) {
                            library.pick(stableRow)
                        }
                    })
                }
            }
            if (root.pendingInitialPath === "") {
                return
            }
            const row = Captures.rowOf(root.pendingInitialPath)
            if (row >= 0) {
                root.finishPendingOpen()
            }
        }
    }

    // Bulk marks set rather than toggle: "Favourite" on a mixed selection
    // favourites everything, and only a fully favourited one reverts.
    // marksVersion is read inside allChecked() purely so bindings that call
    // it re-evaluate when a mark changes; reads inside a called function are
    // captured as dependencies.
    property int marksVersion: 0
    function allChecked(predicate) {
        void root.marksVersion
        const paths = library.checkedPaths()
        return paths.length > 0 && paths.every(predicate)
    }
    function checkedHasDocuments() {
        const count = library.checkedCount
        if (count === 0) {
            return false
        }
        return library.checkedPaths().some(function (path) {
            const row = Captures.rowOf(path)
            return row >= 0 && Captures.isDocumentAt(row)
        })
    }
    // Stars go to the file in the viewer, else the selection, else the
    // highlighted tile. Zero clears.
    function rate(stars) {
        const paths = detail.visible ? [detail.path]
                      : library.checkedCount > 0 ? library.checkedPaths()
                                                 : [root.currentPath()]
        if (paths.length === 0 || paths[0] === "") {
            return
        }
        Settings.setRating(paths, stars)
        root.organizationStatus(stars > 0 ? "Rated " + "★".repeat(stars)
                           : "Rating cleared")
    }
    function markChecked(which) {
        const paths = library.checkedPaths()
        if (which === "favorite") {
            const on = !root.allChecked(function (p) { return Settings.isFavorite(p) })
            Settings.setFavorite(paths, on)
            root.organizationStatus((on ? "Added " : "Removed ") + paths.length + (on ? " to favourites" : " from favourites"))
        } else {
            const on = !root.allChecked(function (p) { return Settings.isHidden(p) })
            Settings.setHidden(paths, on)
            root.organizationStatus(on ? "Hidden " + paths.length : "Shown " + paths.length + " again")
        }
    }
    Connections {
        target: Settings
        function onMarksChanged() {
            root.marksVersion++
            // The star in the viewer's sidebar follows a favourite toggled
            // while it is open.
            detail.favorite = Settings.isFavorite(detail.path)
            detail.rating = Settings.rating(detail.path)
            detail.caption = Settings.caption(detail.path)
        }
        // Files back from the Trash, from here or from a viewer window.
        function onTrashRestored(records, origin) { Library.refresh() }
    }

    function captureTrashTarget(path) {
        const entry = Captures.deletionPathAt(Captures.rowOf(path))
        const target = Actions.captureFileAction(entry, path)
        if (target.path !== undefined) target.viewedPath = path
        return target
    }

    function requestDelete(path) {
        if (path === "") return
        const target = root.captureTrashTarget(path)
        if (target.path === undefined) return
        root.pendingDeleteTarget = target
        root.pendingDeleteBatch = []
        root.pendingDuplicateKeep = ({})
        // Undo brings it back, so the question can be skipped.
        if (Settings.trashWithoutAsking) {
            root.trashPending()
            return
        }
        // An .xmp sidecar beside it goes to the Trash with it.
        confirm.title = Actions.sidecarCount(target.path) > 0 ? "Move this item and its sidecar to Trash?"
                                                              : "Move this item to Trash?"
        confirm.detail = target.path
        confirm.open()
    }

    function requestDeleteBatch(paths, title, detail) {
        if (paths.length === 0) return
        const targets = []
        for (const path of paths) {
            const target = root.captureTrashTarget(path)
            if (target.path === undefined) return
            targets.push(target)
        }
        root.pendingDeleteTarget = ({})
        root.pendingDeleteBatch = targets
        root.pendingDuplicateKeep = ({})
        // Only plain Delete skips the question; "keep one" still asks.
        if (Settings.trashWithoutAsking && title === undefined) {
            root.trashPending()
            return
        }
        // The .xmp sidecars that go with them, from the same lookup Trash
        // makes for each file.
        let sidecars = 0
        if (title === undefined) {
            for (const target of targets) sidecars += Actions.sidecarCount(target.path)
        }
        confirm.title = title === undefined
                        ? "Move " + paths.length + " items"
                          + (sidecars > 0 ? " and " + (sidecars === 1 ? "a sidecar" : sidecars + " sidecars") : "")
                          + " to Trash?"
                        : title
        confirm.detail = detail === undefined
                         ? paths.length + " files. They stay recoverable from your file manager."
                         : detail
        confirm.open()
    }

    function requestPermanentDelete(paths) {
        if (paths.length === 0 || root.modalOpen || root.popupOpen) return
        // Copy the targets now. A rescan or selection change cannot retarget the prompt.
        const targets = []
        const seen = new Set()
        for (const path of paths) {
            const entry = Captures.deletionPathAt(Captures.rowOf(path))
            if (entry === "" || seen.has(entry)) continue
            seen.add(entry)
            const deletion = Actions.capturePermanentDelete(entry, path)
            if (deletion.parent === undefined) return
            targets.push({path: entry, viewedPath: path, deletion: deletion})
        }
        if (targets.length === 0) return
        if (!Settings.confirmPermanentDelete) {
            root.deletePermanently(targets)
            return
        }
        permanentConfirm.paths = targets
        // The .xmp sidecars captured with them are deleted too.
        let sidecars = 0
        for (const target of targets) sidecars += target.deletion.sidecars.length
        permanentConfirm.title = targets.length === 1
                                 ? (sidecars > 0 ? "Permanently delete this file and its sidecar?"
                                                 : "Permanently delete this file?")
                                 : "Permanently delete " + targets.length + " files"
                                   + (sidecars > 0 ? " and " + (sidecars === 1 ? "a sidecar" : sidecars + " sidecars") : "")
                                   + "?"
        const names = targets.slice(0, 3).map(function(target) { return target.path.substring(target.path.lastIndexOf("/") + 1) })
        permanentConfirm.detail = "This skips Trash and cannot be undone.\n\n"
                                 + (targets.length === 1 ? targets[0].path : names.join("\n")
                                    + (targets.length > 3 ? "\nand " + (targets.length - 3) + " more selected files" : ""))
        permanentConfirm.open()
    }

    function deletePermanently(paths) {
        let deleted = 0
        const failed = []
        const sidecarsLeft = []
        for (const target of paths) {
            const result = Actions.deleteCaptured(target.deletion)
            if (result.deleted) {
                deleted++
                for (const name of result.sidecarsLeft) sidecarsLeft.push(name)
            } else {
                failed.push(target.viewedPath)
            }
        }
        if (deleted > 0) {
            // A sidecar that stayed is said with the result, not replaced by it.
            root.say((deleted === paths.length
                      ? "Permanently deleted " + deleted + (deleted === 1 ? " file" : " files")
                      : "Permanently deleted " + deleted + " of " + paths.length + " files; some could not be deleted")
                     + (sidecarsLeft.length === 0 ? ""
                        : (sidecarsLeft.length === 1 ? ", but a sidecar is still there: "
                                                     : ", but some sidecars are still there: ")
                          + sidecarsLeft.join(", ")))
        }
        // Failed targets remain selected so a partial result is visible and retryable.
        library.clearChecked()
        for (const path of failed) library.toggleChecked(path)
        Library.refresh()
    }

    function keepSelectedDuplicate(path) {
        if (!Duplicates.ready) {
            root.say("Wait for the exact-copy check to finish")
            return
        }
        const others = Duplicates.otherCopies(path)
        if (others.length === 0) {
            root.say("No other exact copies remain")
            return
        }
        const keep = root.captureTrashTarget(path)
        if (keep.path === undefined) return
        const name = path.substring(path.lastIndexOf("/") + 1)
        root.requestDeleteBatch(others,
                                "Keep " + name + " and trash " + others.length
                                + (others.length === 1 ? " copy?" : " copies?"),
                                "Only byte-for-byte identical copies are moved. They remain recoverable from your file manager.")
        if (confirm.visible) root.pendingDuplicateKeep = keep
    }

    // The compare render waits for the similar-picture scan, then opens the
    // first set it found. Sets kept from before the scan may name files that
    // have gone since.
    property bool compareWhenSimilar: false
    function openRenderCompare() {
        if (!root.compareWhenSimilar || Similarities.scanning || Similarities.groupCount === 0
                || library.count === 0) return
        const set = Similarities.groupPaths(Captures.pathAt(0))
        if (set.length < 2) return
        root.compareWhenSimilar = false
        compareSheet.open(set)
    }
    Connections {
        target: Similarities
        enabled: root.compareWhenSimilar
        function onGroupsChanged() { Qt.callLater(root.openRenderCompare) }
        function onScanningChanged() { Qt.callLater(root.openRenderCompare) }
    }

    // Asked by --render before it grabs: false while a view still waits on
    // a scan or its pictures. Each ask tries the compare again, so one that
    // came too early, with the grid between models, is not lost.
    property bool renderingCompare: false
    function renderReady() {
        if (root.compareWhenSimilar) root.openRenderCompare()
        if (root.compareWhenSimilar) return false
        return !root.renderingCompare || compareSheet.imagesReady()
    }

    // Called by --render so a screenshot can be taken of a specific view
    // without anyone having to drive the UI by hand.
    function openViewForRender(view) {
        if (view === "compare") {
            // A real similar set from the demo library, once the scan finds
            // it. Asked for before the grid fills, it still waits.
            root.renderingCompare = true
            root.compareWhenSimilar = true
            Captures.similarOnly = true
            root.openRenderCompare()
            return
        }
        if (library.count === 0) {
            return
        }
        library.currentIndex = 0
        if (view === "grid-filenames") {
            Settings.showGridFilenames = true
        } else if (view === "context-menu") {
            root.openContextMenu(0, 100, 100)
        } else if (view === "selection-menu") {
            library.toggleChecked(Captures.pathAt(0))
            library.toggleChecked(Captures.pathAt(1))
            root.openContextMenu(0, 100, 100)
        } else if (view === "detail") {
            root.openDetail(0)
        } else if (view === "slideshow") {
            root.openDetail(0, false)
            detail.slideshowPausedForRender = true
            detail.slideshowRunning = true
            detail.showInfo = false
        } else if (view === "video") {
            for (let row = 0; row < library.count; row++) {
                if (Captures.isVideoAt(row)) {
                    library.currentIndex = row
                    root.openDetail(row)
                    detail.videoPausedForRender = true
                    break
                }
            }
        } else if (view === "document") {
            // The demo library's PDF, so the page surfaces are rendered and
            // reviewed like every other view.
            for (let row = 0; row < library.count; row++) {
                if (Captures.isDocumentAt(row)) {
                    library.currentIndex = row
                    root.openDetail(row)
                    break
                }
            }
        } else if (view === "matte") {
            root.perform("matte", Captures.pathAt(0))
        } else if (view === "corrections") {
            root.perform("corrections", Captures.pathAt(0))
        } else if (view === "export") {
            root.perform("export", Captures.pathAt(0))
        } else if (view === "rename") {
            root.perform("rename", Captures.pathAt(0))
        } else if (view === "ocr") {
            root.perform("ocr", Captures.pathAt(0))
        } else if (view === "duplicates") {
            Captures.duplicatesOnly = true
        } else if (view === "similar") {
            Captures.similarOnly = true
        } else if (view === "sidebar") {
            Settings.showFolderSidebar = true
            const folder = Captures.pathAt(0).substring(0, Captures.pathAt(0).lastIndexOf("/"))
            Settings.pinFolderPath(folder)
            libraryBrowser.showFolder(folder)
        } else if (view === "browser") {
            libraryBrowser.open()
        } else if (view === "settings") {
            settingsSheet.open()
        } else if (view === "editors") {
            editorChooser.openFor("Camera photo.ARW")
        } else if (view === "pins") {
            const path = Captures.pathAt(0)
            Settings.pinFolderPath(path.substring(0, path.lastIndexOf("/")))
        }
    }

    Chrome {
        anchors.fill: parent
    }

    // Header
    Item {
        id: header
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 58
        enabled: !root.anySheetOpen && !albumActionMenu.visible

        // What the title and status want: the status at its natural width,
        // up to a cap, so the selection count is never cut short. In a narrow
        // window with a selection the app's name gives way to the count.
        readonly property real statusNeed: Math.min(statusText.implicitWidth, 280)
        readonly property real requiredWidth: {
            let width = settingsButton.implicitWidth + headerActions.spacing
            if (library.checkedCount > 0) {
                for (const button of [selectionActions, bulkTrash, bulkClear])
                    width += button.implicitWidth + headerActions.spacing
            }
            return width
        }
        readonly property bool appTitleShown: library.checkedCount === 0
            || header.width - 20 - (appTitle.implicitWidth + 25 + statusNeed) - 16 - 20
               - requiredWidth >= 0
        readonly property real titleNeed: (appTitleShown ? appTitle.implicitWidth + 25 : 0) + statusNeed

        // The selection's actions, in the order they give way. Each shows only
        // while it fits beside the title, a usable search field and the fixed
        // buttons, measured rather than guessed from the window width; the
        // rest stay in Actions and on their keys.
        // Room left of the buttons that always show, after the title and a
        // search field; without a selection the search keeps a usable width.
        readonly property real spare: header.width - 20 - header.titleNeed - 16 - 16 - 20
                                      - header.requiredWidth - 140
        // On a narrow window Help, then the folder toggle, give way before
        // the title or the selection count would be cut; F1 and F9 stay.
        readonly property bool foldersFit: spare >= folderToggle.implicitWidth + headerActions.spacing
        readonly property bool helpFits: spare >= folderToggle.implicitWidth + helpButton.implicitWidth
                                                  + 2 * headerActions.spacing
        readonly property var bulkShown: {
            if (library.checkedCount === 0) return []
            const optional = [albumActionButton, bulkSend, bulkCopy, bulkFavourite, bulkHide,
                              bulkExport, bulkTailscale]
            // The search keeps 200 before any optional action takes room.
            let room = header.spare - 60
            if (header.foldersFit) room -= folderToggle.implicitWidth + headerActions.spacing
            if (header.helpFits) room -= helpButton.implicitWidth + headerActions.spacing
            const shown = []
            for (const button of optional) {
                const need = button.implicitWidth + headerActions.spacing
                const fits = button.offered && need <= room
                if (fits) room -= need
                else if (button.offered) room = -1
                shown.push(fits)
            }
            return shown
        }

        Row {
            id: headerTitle
            anchors.left: parent.left
            anchors.leftMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, Math.min(header.titleNeed, header.width - headerActions.width - 52))
            spacing: 12

            Text {
                anchors.verticalCenter: parent.verticalCenter
                id: appTitle
                visible: header.appTitleShown
                text: "Omaroll"
                font.family: Theme.fontFamily
                font.pixelSize: 17
                font.weight: Font.Bold
                color: Theme.brightForeground
                Behavior on color { ColorAnimation { duration: 180; easing.type: Easing.OutQuad } }
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                visible: header.appTitleShown
                width: 1
                height: 16
                color: root.shade(Theme.foreground, 0.18)
            }

            Text {
                id: statusText
                anchors.verticalCenter: parent.verticalCenter
                objectName: "libraryStatus"
                width: Math.max(0, headerTitle.width - (header.appTitleShown ? appTitle.width + 25 : 0))
                elide: Text.ElideRight
                text: {
                    if (Duplicates.scanning && Captures.duplicatesOnly) {
                        return Duplicates.total > 0
                               ? "Finding exact duplicates · " + Duplicates.completed
                                 + " of " + Duplicates.total
                               : "Finding exact duplicates"
                    }
                    if (Similarities.scanning && Captures.similarOnly) {
                        return Similarities.total > 0
                               ? "Finding similar pictures · " + Similarities.completed
                                 + " of " + Similarities.total
                               : "Finding similar pictures"
                    }
                    if (TextIndex.indexing && Captures.appliedSearchText !== "") {
                        return TextIndex.total > 0
                               ? "Searching image text · " + TextIndex.completed
                                 + " of " + TextIndex.total
                               : "Searching image text…"
                    }
                    if (Library.scanning && Captures.count === 0) {
                        return "Scanning…"
                    }
                    if (library.checkedCount > 0) {
                        return library.checkedCount + " selected"
                    }
                    if (MediaMetadata.indexing) {
                        return MediaMetadata.total > 0
                               ? "Reading media details · " + MediaMetadata.completed
                                 + " of " + MediaMetadata.total
                               : "Reading media details…"
                    }
                    if (TextIndex.backgroundRunning && TextIndex.indexing
                            && TextIndex.indexedCount < TextIndex.eligibleCount) {
                        return "Text indexed " + TextIndex.indexedCount + " of "
                               + TextIndex.eligibleCount
                    }
                    if (Captures.count === 0) {
                        return "Nothing to show"
                    }
                    const shown = Captures.count
                    const total = Captures.sourceCount
                    // "1 of 420 items": the noun follows the number it sits
                    // next to, which is the total once a filter narrows it.
                    const noun = (shown === total ? shown : total) === 1 ? " item" : " items"
                    return shown === total
                           ? root.formatCount(shown) + noun
                           : root.formatCount(shown) + " of " + root.formatCount(total) + noun
                }
                font.family: Theme.fontFamily
                font.pixelSize: 13
                color: library.checkedCount > 0 ? Theme.accent : Theme.mutedText
                Behavior on color { ColorAnimation { duration: 180; easing.type: Easing.OutQuad } }
            }
        }

        // The search field, the primary control, between the title and the
        // buttons. FilterBar owns it and draws it here.
        Item {
            id: searchSlot
            objectName: "headerSearchSlot"
            anchors.left: headerTitle.right
            anchors.leftMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, Math.min(440, headerActions.x - 16 - x))
            height: 30
        }

        Row {
            id: headerActions
            anchors.right: parent.right
            anchors.rightMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            // Framed like Help and Settings beside it; filled while the
            // sidebar shows.
            PillButton {
                id: folderToggle
                objectName: "folderSidebarToggle"
                anchors.verticalCenter: parent.verticalCenter
                visible: header.foldersFit
                label: "Folders"
                accessibleName: "Folder sidebar"
                checkable: true
                enabled: !root.popupOpen
                toolTip: root.folderSidebarFits ? "Toggle folder sidebar"
                                                : "The window is too narrow for the folder sidebar"
                shortcut: "F9"
                active: root.folderSidebarVisible
                onClicked: root.toggleFolderSidebar()
            }
            PillButton {
                id: selectionActions
                objectName: "selectionActionsButton"
                anchors.verticalCenter: parent.verticalCenter
                visible: library.checkedCount > 0
                label: "Actions"
                onClicked: {
                    root.prepareContextMenu(library.checkedPaths())
                    contextMenu.popup(this, 0, height + 4)
                }
            }
            // Bulk actions appear only while a selection exists, so the resting
            // header stays quiet. Each acts on every checked file at once.
            PillButton {
                id: bulkSend
                readonly property bool offered: true
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[1] === true
                label: "Send"
                shortcut: Registry.shortcutFor("send")
                onClicked: Registry.runBatch("send", library.checkedPaths())
            }
            PillButton {
                id: bulkExport
                readonly property bool offered: Registry.available("export") && !root.checkedHasDocuments()
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[5] === true
                label: "Export"
                shortcut: Registry.shortcutFor("export")
                onClicked: root.openExport(library.checkedPaths())
            }
            PillButton {
                id: bulkTailscale
                readonly property bool offered: Registry.available("tailscale")
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[6] === true
                label: "Tailscale"
                onClicked: tailscaleSheet.open(library.checkedPaths())
            }
            PillButton {
                id: albumActionButton
                readonly property bool offered: true
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[0] === true
                label: "Organize"
                onClicked: {
                    albumActionMenu.targetPaths = library.checkedPaths().slice()
                    if (albumActionMenu.visible) albumActionMenu.close()
                    else albumActionMenu.popup(albumActionButton, 0, albumActionButton.height + 4)
                }
            }
            PillButton {
                id: bulkCopy
                readonly property bool offered: true
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[2] === true
                label: "Copy"
                shortcut: Registry.shortcutFor("copy")
                onClicked: Actions.copyUris(library.checkedPaths())
            }
            PillButton {
                id: bulkFavourite
                readonly property bool offered: true
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[3] === true
                label: root.allChecked(function (p) { return Settings.isFavorite(p) })
                       ? "Unfavourite" : "Favourite"
                shortcut: Registry.shortcutFor("favorite")
                onClicked: root.markChecked("favorite")
            }
            PillButton {
                id: bulkHide
                readonly property bool offered: true
                anchors.verticalCenter: parent.verticalCenter
                visible: header.bulkShown[4] === true
                label: root.allChecked(function (p) { return Settings.isHidden(p) })
                       ? "Unhide" : "Hide"
                shortcut: Registry.shortcutFor("hide")
                onClicked: root.markChecked("hide")
            }
            PillButton {
                id: bulkTrash
                anchors.verticalCenter: parent.verticalCenter
                visible: library.checkedCount > 0
                label: "Trash " + library.checkedCount
                shortcut: Registry.shortcutFor("trash")
                onClicked: root.requestDeleteBatch(library.checkedPaths())
            }
            PillButton {
                id: bulkClear
                anchors.verticalCenter: parent.verticalCenter
                visible: library.checkedCount > 0
                label: "Clear"
                onClicked: library.clearChecked()
            }

            PillButton {
                anchors.verticalCenter: parent.verticalCenter
                visible: library.checkedCount === 0 && Captures.duplicatesOnly
                         && Duplicates.ready
                         && library.currentIndex >= 0 && Duplicates.groupCount > 0
                         && Duplicates.otherCopies(root.currentPath()).length > 0
                label: "Keep selected"
                toolTip: "Trash the other byte-for-byte identical copies"
                onClicked: root.keepSelectedDuplicate(root.currentPath())
            }

            DayHeader {
                id: datePill
                objectName: "datePill"
                anchors.verticalCenter: parent.verticalCenter
                // Only where it fits beside a usable search field.
                visible: shown && header.width - 20 - header.titleNeed - 16 - 200 - 16 - 20
                                  - folderToggle.implicitWidth - helpButton.implicitWidth
                                  - settingsButton.implicitWidth - 3 * headerActions.spacing
                                  >= implicitWidth + headerActions.spacing
                maximumWidth: Math.max(80, root.width * 0.24)
                // In a date sort it is the way to a month: named Jump to date
                // while the top section's own header is in view.
                interactive: Captures.sectionRows.mode === 1 && Captures.count > 0
                label: library.currentDayLabel !== "" ? library.currentDayLabel
                       : interactive ? "Jump to date" : ""
                shown: Captures.count > 0 && library.checkedCount === 0
                onClicked: dateJump.popupBelow(datePill, library.currentMonthKey())
            }

            PillButton {
                id: helpButton
                anchors.verticalCenter: parent.verticalCenter
                visible: header.helpFits
                label: "Help"
                shortcut: ShortcutCatalog.display(ShortcutCatalog.sequence("library", "help"))
                onClicked: root.showShortcutHelp()
            }

            PillButton {
                id: settingsButton
                objectName: "settingsButton"
                anchors.verticalCenter: parent.verticalCenter
                icon: "settings"
                label: "Settings"
                accessibleName: "Settings"
                toolTip: "Settings"
                onClicked: settingsSheet.open()
            }
        }
    }

    FilterBar {
        id: filters
        objectName: "filters"
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        enabled: !root.anySheetOpen && !albumActionMenu.visible
        browserOpen: libraryBrowser.visible
        searchSlot: searchSlot
        chipInset: root.folderSidebarVisible ? folderSidebar.width : 0
        onMessage: function (text) { root.say(text) }
        // Leaving the search field must land focus back on the grid, or the
        // arrow keys go nowhere until a tile is clicked.
        onDone: library.forceActiveFocus()
        onBrowseRequested: libraryBrowser.open()
    }

    // Jump to date in the controls row, beside the sort, when the header
    // has no room for its pill (a narrow window): the sidebar's Dates is
    // hidden there too, so this is the pointer's way to a month.
    DayHeader {
        id: rowDatePill
        objectName: "rowDatePill"
        parent: filters
        x: filters.rowSpareRight - implicitWidth
        y: 7 + Math.round((26 - implicitHeight) / 2)
        z: 1
        visible: filters.visible && !datePill.visible && datePill.shown && interactive
                 && filters.rowSpareRight - filters.rowSpareLeft >= implicitWidth
        maximumWidth: Math.max(80, filters.rowSpareRight - filters.rowSpareLeft)
        interactive: datePill.interactive
        label: datePill.label
        shown: datePill.shown
        onClicked: dateJump.popupBelow(rowDatePill, library.currentMonthKey())
    }

    Item {
        id: folderShortcuts
        anchors.top: filters.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: !root.folderSidebarVisible
        height: visible && pins.hasPins ? 42 : 0
        enabled: !root.anySheetOpen

        PinnedFolders {
            id: pins
            objectName: "pinnedFolders"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            height: parent.height
            onChosen: function(path) { root.openFolder(path) }
        }
    }

    Rectangle {
        id: divider
        anchors.top: folderShortcuts.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        height: 1
        color: root.shade(Theme.foreground, 0.10)
        Behavior on color { ColorAnimation { duration: 180 } }
    }

    FolderSidebar {
        id: folderSidebar
        objectName: "folderSidebar"
        // Under the filter controls, beside the chips row rather than below
        // it, so choosing a row does not move the sidebar under the pointer.
        anchors.top: filters.top
        anchors.topMargin: filters.visible ? filters.controlsHeight : 0
        anchors.left: parent.left
        anchors.bottom: footer.top
        width: paneWidth
        visible: root.folderSidebarVisible
        enabled: !root.anySheetOpen && (!root.popupOpen || menuOpen)
        onChosen: function(path) { libraryBrowser.showFolder(path) }
        onAllMediaChosen: libraryBrowser.showAll()
        onAddFolderRequested: libraryBrowser.addFolder()
        onGridFocusRequested: library.forceActiveFocus()
        onMessage: function(text) { root.say(text) }
        onRenameCollectionRequested: function (mode, name) {
            root.renameCollection(mode, name)
            root.renameReturn = {kind: mode, name: name}
        }
        onDeleteCollectionRequested: function (mode, name) { root.deleteCollection(mode, name) }
        onVisibleChanged: if (!visible && activeFocus) library.forceActiveFocus()
    }

    // The mouse's Back button leaves a Find similar review, over the grid or
    // its empty state. The handler takes only that button, so every other
    // press goes through to the grid below.
    Item {
        anchors.fill: library
        z: 1
        TapHandler {
            objectName: "findSimilarBack"
            acceptedButtons: Qt.BackButton
            enabled: Captures.findingSimilar && !root.anySheetOpen
            onTapped: Captures.similarOnly = false
        }
    }

    TextSearchNotice {
        objectName: "textSearchNoticeBox"
        // A note about the grid's results: not over the preview or a sheet,
        // where it covered the preview's zoom bar.
        visible: wanted && !root.anySheetOpen
        onSettingsRequested: settingsSheet.openSection("search")
        anchors.bottom: library.bottom
        anchors.horizontalCenter: library.horizontalCenter
        anchors.bottomMargin: 10
        width: Math.min(implicitWidth, library.width - 24)
        z: 2
    }

    DecoderCrashNotice {
        anchors.top: library.top
        anchors.horizontalCenter: library.horizontalCenter
        anchors.topMargin: 10
        width: Math.min(implicitWidth, library.width - 24)
        z: 2
        // Above the grid, so sheets and menus would not stop a stray click.
        enabled: !root.anySheetOpen && !root.popupOpen
    }

    CaptureGrid {
        id: library
        objectName: "library"
        anchors.top: divider.bottom
        anchors.left: root.folderSidebarVisible ? folderSidebar.right : parent.left
        anchors.right: parent.right
        anchors.bottom: footer.top
        anchors.topMargin: 8
        anchors.leftMargin: 14
        anchors.rightMargin: 14
        anchors.bottomMargin: 4
        focus: !root.anySheetOpen
        enabled: !root.anySheetOpen && !root.popupOpen
        // Tab walks the sections the way it walks tabs in a browser, while
        // the grid has the keyboard. The search field, sheets and menus keep
        // their own Tab because the grid never sees it then.
        onSectionStepRequested: function (step) {
            if (root.folderSidebarVisible) folderSidebar.focusTree()
            else filters.cycleSection(step)
        }
        onCompareRequested: function (paths) { compareSheet.open(paths.filter(root.isComparableImage)) }

        model: Captures
        visible: Captures.count > 0

        onChosen: function (index) { root.performPrimary(index) }
        // Del with a selection asks about the whole selection, like the
        // header's Trash button; the highlighted tile alone otherwise.
        onDeleteRequested: function (path) {
            if (library.checkedCount > 0) {
                root.requestDeleteBatch(library.checkedPaths())
            } else {
                root.requestDelete(path)
            }
        }
        // Enter and a double click read a PDF in the document viewer; the
        // preview is still in its menu, and it opens there with no viewer.
        onDetailRequested: function (index) {
            // Until the first lookup answers, the viewer is looked up on the
            // way; only a confirmed absence keeps the PDF here.
            if (Captures.isDocumentAt(index)
                    && !(Actions.documentAppKnown && Actions.documentApp === "")) {
                root.perform("open-document", Captures.pathAt(index))
            } else {
                root.openDetail(index, false)
            }
        }
        onContextRequested: function(index, x, y) { root.openContextMenu(index, x, y) }
    }

    function allCorrectable(paths) {
        return paths.every(function(path) {
            const row = Captures.rowOf(path)
            return row >= 0 && !Captures.isVideoAt(row) && !Captures.isDocumentAt(row)
                   && Registry.appliesToKind("corrections", false, false, path)
        })
    }

    function isComparableImage(path) {
        const row = Captures.rowOf(path)
        return row >= 0 && !Captures.isVideoAt(row) && !Captures.isDocumentAt(row)
    }

    function comparisonPaths(path, targets) {
        // Keep menus current when duplicate/similarity groups finish indexing.
        void Duplicates.groupCount
        void Similarities.groupCount
        let candidates = targets
        if (candidates.length < 2) {
            const copies = Duplicates.groupPaths(path)
            candidates = copies.length > 1 ? copies : Similarities.groupPaths(path)
        }
        return candidates.filter(root.isComparableImage)
    }

    function previewSelection(path) {
        const checked = library.checkedCount > 1 ? library.checkedPaths() : []
        return checked.indexOf(path) >= 0 ? checked : []
    }

    function singleEntries(path) {
        const index = Captures.rowOf(path)
        if (index < 0) return []
        const rows = Registry.actionsForKind(Captures.isVideoAt(index), Captures.isDocumentAt(index), path)
            .filter(function(row) {
                return ["qr", "correctionsbatch", "frame"].indexOf(row.id) < 0
                    && (row.id !== "compare" || root.comparisonPaths(path, [path]).length > 1)
            }).map(function(row) {
                if (row.id === "favorite") row.label = Settings.isFavorite(path) ? "Unfavourite" : "Favourite"
                if (row.id === "hide") row.label = Settings.isHidden(path) ? "Unhide" : "Hide"
                return row
            })
        rows.push({id: "copy-path", label: "Copy path", available: true, group: "File", shortcut: "Ctrl+Shift+C"},
                  {id: "copy-name", label: "Copy file name", available: true, group: "File"})
        rows.unshift({id: "preview", label: Captures.isDocumentAt(index) ? "Preview in Omaroll" : "Open in Omaroll",
                      available: true, group: "File"})
        root.insertOrganize(rows, {available: true})
        return rows
    }

    // "Albums and tags…" heads the Organize group, above Move to Trash,
    // with its key.
    function insertOrganize(rows, extra) {
        const row = Object.assign({id: "organize", label: "Albums and tags…", group: "Organize",
                                   shortcut: ShortcutCatalog.display(ShortcutCatalog.sequence("library", "organize"))},
                                  extra)
        const at = rows.findIndex(function (other) { return other.group === "Organize" })
        if (at < 0) rows.push(row)
        else rows.splice(at, 0, row)
    }

    function selectionEntries(paths) {
        if (paths.length === 0) return []
        if (paths.length === 1) return root.singleEntries(paths[0])
        const rows = [
            {id: "copy", label: "Copy files", group: "File", available: Registry.available("copy"), hint: "wl-clipboard"},
            {id: "send", label: "Send with LocalSend", group: "Tools and sharing", available: Registry.available("send"), hint: "localsend"},
            {id: "tailscale", label: "Send to a machine", group: "Tools and sharing", available: Registry.available("tailscale"), hint: "tailscale"}]
        const first = Captures.rowOf(paths[0])
        const canExport = paths.every(function(path) {
            const row = Captures.rowOf(path)
            return row >= 0 && !Captures.isDocumentAt(row)
                   && Captures.isVideoAt(row) === Captures.isVideoAt(first)
        })
        if (paths.length > 1 && paths.every(root.isComparableImage))
            rows.push({id: "compare", label: "Compare side by side", group: "Edit and finish", available: true, shortcut: Registry.shortcutFor("compare")})
        if (paths.every(function(path) {
            const row = Captures.rowOf(path)
            return row >= 0 && Registry.appliesToKind("print", Captures.isVideoAt(row), Captures.isDocumentAt(row), path)
        })) rows.push({id: "print", label: "Print selected files", group: "File", available: Registry.available("print"), hint: "cups"})
        if (canExport) rows.push({id: "export", label: "Convert / resize", group: "Edit and finish", available: Registry.available("export"), hint: "Omarchy"})
        if (paths.length > 1 && root.allCorrectable(paths)) rows.push({id: "correctionsbatch", label: "Correct selected pictures", group: "Edit and finish", available: true})
        root.insertOrganize(rows, {})
        rows.push({id: "favorite", label: paths.every(function(p) { return Settings.isFavorite(p) }) ? "Unfavourite" : "Favourite", group: "Organize"},
                  {id: "hide", label: paths.every(function(p) { return Settings.isHidden(p) }) ? "Unhide" : "Hide", group: "Organize"},
                  {id: "trash", label: "Move to Trash", group: "Organize"})
        return rows.map(function(row) { row.shortcut = row.shortcut || Registry.shortcutFor(row.id); return row })
    }

    function prepareContextMenu(paths) {
        contextMenu.targets = paths.slice()
        const path = contextMenu.targets[0]
        const index = Captures.rowOf(path)
        const batch = contextMenu.targets.length > 1
        contextMenu.selectionMode = batch
        const rows = root.selectionEntries(contextMenu.targets)
        contextMenu.entries = [{id: "title", label: batch ? contextMenu.targets.length + " selected files" : path.substring(path.lastIndexOf("/") + 1), available: false, hint: "", group: "Title"}]
            .concat(contextMenu.grouped(rows))
        // Append the asynchronous action without rebuilding or moving existing rows.
        if (!batch) {
            const qr = Registry.actionsForKind(Captures.isVideoAt(index), Captures.isDocumentAt(index), path)
                .find(function(row) { return row.id === "qr" })
            if (qr) contextMenu.entries = contextMenu.entries.concat([
                {separator: true, conditional: true}, Object.assign({}, qr, {conditional: true})])
            Qr.inspect(path)
        }
    }

    function openContextMenu(index, x, y) {
        const path = Captures.pathAt(index)
        if (path === "") return
        root.prepareContextMenu(library.isChecked(path) ? library.checkedPaths() : [path])
        contextMenu.popup(root.contentItem, x, y)
    }

    // The context menu's x and y are relative to whatever it popped up from,
    // which is the Actions button when opened from the header.
    function openOrganize() {
        const paths = library.checkedCount > 0 ? library.checkedPaths().slice()
                    : root.currentPath() !== "" ? [root.currentPath()] : []
        if (paths.length === 0) {
            root.say("Pick a file to organize")
            return
        }
        albumActionMenu.targetPaths = paths
        albumActionMenu.popup(library, 8, 8)
    }

    function popupAlbumMenuAtContextMenu() {
        const from = contextMenu.parent || root.contentItem
        const point = from.mapToItem(root.contentItem, contextMenu.x, contextMenu.y)
        albumActionMenu.popup(root.contentItem, point.x, point.y)
    }

    function performContextAction(id, paths, batch) {
        if (!batch && paths.length === 1) { root.performForTargets(id, paths[0], undefined, paths); return }
        switch (id) {
        case "organize":
            albumActionMenu.targetPaths = paths.slice()
            root.popupAlbumMenuAtContextMenu(); break
        case "copy": Actions.copyUris(paths); break
        case "print": Registry.runBatch("print", paths); break
        case "send": Registry.runBatch("send", paths); break
        case "tailscale": tailscaleSheet.open(paths); break
        case "export": root.openExport(paths); break
        case "compare":
        case "correctionsbatch": root.performForTargets(id, paths[0], undefined, paths); break
        case "favorite": Settings.setFavorite(paths, !paths.every(function(p) { return Settings.isFavorite(p) })); break
        case "hide": Settings.setHidden(paths, !paths.every(function(p) { return Settings.isHidden(p) })); break
        case "trash": root.requestDeleteBatch(paths); break
        }
    }

    ActionMenu {
        id: contextMenu
        objectName: "libraryContextMenu"
        property var targets: []
        property bool selectionMode: false
        conditionalEntriesVisible: !selectionMode && targets.length === 1
                                   && Qr.path === targets[0] && Qr.detected
        onTriggered: function(id) { root.performContextAction(id, targets.slice(), selectionMode) }
        onClosed: {
            if (!detail.visible) Qr.clear()
            if (!root.anySheetOpen && !root.popupOpen) library.forceActiveFocus()
        }
    }

    function adjacentViewerPath(path, direction) {
        if (root.viewerPaths.length > 0) {
            const start = root.viewerPaths.indexOf(path)
            if (start < 0) return ""
            for (let step = 1; step < root.viewerPaths.length; step++) {
                const index = (start + direction * step + root.viewerPaths.length)
                              % root.viewerPaths.length
                const candidate = root.viewerPaths[index]
                if (Captures.rowOf(candidate) >= 0) return candidate
            }
            return ""
        }
        return root.viewerFolderOnly
               ? Captures.adjacentPathInFolder(path, direction)
               : Captures.adjacentPath(path, direction)
    }

    function openDetail(index, folderOnly) {
        if (index < 0) {
            return
        }
        if (folderOnly !== undefined) {
            root.viewerFolderOnly = folderOnly
            root.viewerPaths = []
        }
        // The player and the still both bind on path together with isVideo.
        // Clearing the path first means neither ever sees the new path paired
        // with the previous kind, which handed an image to the video player
        // for a moment on every step from a recording to a picture.
        detail.finishCaptionEdit()
        detail.path = ""
        detail.isVideo = Captures.isVideoAt(index)
        detail.isDocument = Captures.isDocumentAt(index)
        detail.isAnimatedImage = Captures.isAnimatedAt(index)
        detail.path = Captures.pathAt(index)
        detail.fileName = Captures.fileNameAt(index)
        detail.kind = Captures.kindAt(index)
        detail.kindLabel = Captures.kindLabelAt(index)
        detail.dayLabel = Captures.dayLabelAt(index)
        detail.timeLabel = Captures.timeLabelAt(index)
        detail.sizeLabel = Captures.sizeLabelAt(index)
        detail.stamp = Captures.stampAt(index)
        detail.thumbnailVersion = Captures.thumbnailVersionAt(index)
        detail.favorite = Settings.isFavorite(detail.path)
        detail.rating = Settings.rating(detail.path)
        detail.caption = Settings.caption(detail.path)
        detail.canNavigate = root.adjacentViewerPath(detail.path, 1) !== ""
        detail.open()
        if (detail.isVideo || detail.isDocument) {
            Qr.clear()
        } else {
            Qr.inspect(detail.path)
        }
    }

    function navigateDetail(direction) {
        // Shuffled slideshow picks any other eligible picture rather than the
        // next one in order.
        if (detail.slideshowRunning && Settings.slideshowShuffle) {
            const count = root.viewerPaths.length || Captures.count
            const eligible = []
            for (let index = 0; index < count; ++index) {
                const candidate = root.viewerPaths.length ? root.viewerPaths[index]
                                                          : Captures.pathAt(index)
                if (candidate === detail.path) {
                    continue
                }
                if (root.viewerFolderOnly
                        && candidate.substring(0, candidate.lastIndexOf("/"))
                           !== detail.path.substring(0, detail.path.lastIndexOf("/"))) {
                    continue
                }
                const candidateRow = Captures.rowOf(candidate)
                if (candidateRow < 0) {
                    continue
                }
                if (!Settings.slideshowVideos && Captures.isVideoAt(candidateRow)) {
                    continue
                }
                eligible.push(candidateRow)
            }
            if (eligible.length > 0) {
                const row = eligible[Math.floor(Math.random() * eligible.length)]
                library.pick(row)
                root.openDetail(row)
                return
            }
            detail.setSlideshow(false)
            return
        }
        let path = root.adjacentViewerPath(detail.path, direction)
        let row = Captures.rowOf(path)
        if (detail.slideshowRunning && !Settings.slideshowVideos) {
            let checked = 0
            const limit = root.viewerPaths.length || Captures.count
            while (row >= 0 && Captures.isVideoAt(row) && checked < limit) {
                path = root.adjacentViewerPath(path, direction)
                row = Captures.rowOf(path)
                checked++
            }
            if (row < 0 || Captures.isVideoAt(row)) {
                detail.setSlideshow(false)
                return
            }
        }
        if (row < 0) {
            return
        }
        library.pick(row)
        root.openDetail(row)
    }

    // Empty state. Nothing found yet, nothing matching the search or the
    // filters, and an empty folder or album are different problems with
    // different ways out, so each says which it is and offers that way out.
    readonly property bool libraryEmpty: Captures.sourceCount === 0 && !Library.scanning

    // The empty state's words and buttons for an emptyReason from Captures.
    // Kept apart from the layout so the branching can be checked directly.
    function emptyState(reason) {
        const kinds = {}
        kinds[filters.kindScreenshot] = "screenshots"
        kinds[filters.kindRecording] = "recordings"
        kinds[filters.kindPicture] = "pictures"
        kinds[filters.kindVideo] = "videos"
        kinds[filters.kindDownload] = "downloads"
        kinds[filters.kindDocument] = "PDFs"
        // Clear search and Clear filters leave a saved view, since its filters
        // are what they clear, and keep the folder, album, tag or dates.
        const scope = Captures.albumFilter !== "" ? " in this album"
                      : Captures.tagFilter !== "" ? " with this tag"
                      : Captures.folderFilter !== "" ? " in this folder"
                      : (Captures.dateFrom !== "" || Captures.modifiedAfter !== "")
                        ? " in these dates" : ""
        const where = Captures.smartCollectionFilter !== "" ? " in this saved view" : scope
        if (reason === "library") {
            const actions = ["add-folder", "open-file"]
            if (!DemoMode) actions.push("demo")
            if (MimeDefaults.known && !MimeDefaults.imagesDefault) actions.push("set-default")
            return {
                title: "No media yet",
                detail: (Theme.omarchyAvailable
                         ? (Settings.screenshotKey !== ""
                            ? "Take a screenshot with " + Settings.screenshotKey
                              + ", or record from the Capture menu. "
                            : "Take a screenshot or record from the Capture menu. ")
                         : "")
                        + "Anything in your Pictures and Videos folders shows up here, "
                        + "and so does any folder you add. Your files stay where they are; "
                        + "Omaroll never moves or copies them.",
                actions: actions
            }
        }
        if (reason === "duplicates") {
            return { title: "No exact duplicates",
                     detail: "Files are compared by content. Nothing is removed automatically.",
                     actions: ["show-all"] }
        }
        if (reason === "similar" && Captures.similarTo !== "") {
            return { title: "No similar pictures found",
                     detail: "Nothing else in the library looks like "
                             + Captures.similarTo.substring(Captures.similarTo.lastIndexOf("/") + 1)
                             + (Similarities.strictness < 2 ? ". Loose strictness finds more." : "."),
                     actions: ["show-all"] }
        }
        if (reason === "similar") {
            return { title: "No similar pictures",
                     detail: "Pictures are compared visually. Review every suggestion before removing anything.",
                     actions: ["show-all"] }
        }
        if (reason === "search") return root.searchEmptyState(where)
        if (reason === "filters") {
            const parts = []
            if (Captures.kindFilter !== filters.kindAll && kinds[Captures.kindFilter])
                parts.push("only " + kinds[Captures.kindFilter])
            if (Captures.favoritesOnly) parts.push("favourites")
            if (Captures.minimumRating > 0) parts.push(Captures.minimumRating + " stars and up")
            if (Captures.cameraFilter !== "") parts.push("taken with " + Captures.cameraFilter)
            if (Captures.lensFilter !== "") parts.push("lens " + Captures.lensFilter)
            if (Captures.appliedSearchText.trim() !== "")
                parts.push("matching \u201c" + Captures.appliedSearchText.trim() + "\u201d")
            return { title: Captures.smartCollectionFilter !== ""
                            ? "Nothing matches this saved view's filters" + scope
                            : "Nothing matches these filters" + scope,
                     detail: parts.length > 0 ? "Showing " + parts.join(", ") + "." : "",
                     actions: ["clear-filters"] }
        }
        // The folder, album, tag, dates or saved view itself has nothing.
        if (Captures.smartCollectionFilter !== "")
            return { title: "No items match this saved view",
                     detail: "Choose another view from Browse.", actions: ["show-all"] }
        if (Captures.tagFilter !== "")
            return { title: "This tag has no available items",
                     detail: "Choose another view from Browse.", actions: ["show-all"] }
        if (Captures.albumFilter !== "")
            return { title: "This album is empty",
                     detail: "Choose Whole library from Browse, select files, then use Organize. "
                             + "Unavailable files remain remembered.",
                     actions: ["show-all"] }
        if (Captures.folderFilter !== "")
            return { title: "No media in this folder",
                     detail: "The folder may be empty, unavailable, or contain no supported media.",
                     actions: ["show-all"] }
        if (Captures.dateFrom !== "" || Captures.modifiedAfter !== "")
            return { title: "No media in this date range",
                     detail: "Choose other dates from Browse.", actions: ["show-all"] }
        return { title: "Nothing to show",
                 detail: Captures.showHidden ? ""
                         : "Hidden items stay out of the library until Show hidden media is on in Settings.",
                 actions: [] }
    }

    // An empty search: what search looks at, a close word from the library
    // when there is one, and the text setting while pictures' text is off
    // or not all read, since a missing match may only be unread.
    function searchEmptyState(where) {
        const actions = Captures.didYouMean !== "" ? ["did-you-mean", "clear-search"] : ["clear-search"]
        const unread = TextIndex.available ? TextIndex.unreadCount : 0
        if (unread > 0) actions.push("text-settings")
        return { title: "Nothing matches \u201c" + Captures.appliedSearchText.trim() + "\u201d" + where,
                 detail: "Search looks at names, tags, albums, folders, cameras, captions and the text in "
                         + "pictures and PDFs."
                         + (!TextIndex.available ? " Text in pictures is not searched without Tesseract."
                            : unread > 0 ? " The text in " + unread + (unread === 1 ? " picture" : " pictures")
                                           + " has not been read yet." : ""),
                 actions: actions }
    }

    function emptyAction(id) {
        switch (id) {
        case "did-you-mean":
            Captures.searchText = Captures.didYouMean
            break
        case "text-settings":
            settingsSheet.openSection("search")
            return
        case "clear-search":
            Captures.searchText = ""
            break
        case "clear-filters":
            Captures.clearRefinements()
            break
        case "show-all":
            root.showAllMedia()
            break
        case "add-folder":
            emptyFolderDialog.open()
            break
        case "open-file":
            Actions.chooseFilesToOpen()
            break
        case "demo":
            Actions.openDemo()
            break
        case "set-default":
            MimeDefaults.applyAsync(false, "all")
            break
        }
        if (id.indexOf("clear") === 0 || id === "show-all") library.forceActiveFocus()
    }

    // Until the scan answers, say it is looking rather than show the empty
    // state.
    LoadingState {
        objectName: "libraryLoadingState"
        anchors.centerIn: library
        width: Math.min(440, library.width - 40)
        waiting: Captures.sourceCount === 0 && Library.scanning
    }

    // A search with nothing yet while text is still being read is not a
    // final answer, so it says so rather than look like one.
    LoadingState {
        objectName: "searchReadingState"
        anchors.centerIn: library
        width: Math.min(440, library.width - 40)
        readonly property bool documents: typeof DocumentText !== "undefined" && DocumentText.indexing
        waiting: Captures.count === 0 && !Library.scanning && Captures.searchReadsText
                 && (TextIndex.indexing || documents)
        text: "No matches yet. " + (TextIndex.indexing && TextIndex.total > 0
                                   ? "Reading the text in pictures, " + TextIndex.completed + " of "
                                     + TextIndex.total + "…"
                                   : "Reading the text in PDFs…")
    }

    Column {
        id: emptyState
        objectName: "libraryEmptyState"
        anchors.centerIn: library
        width: Math.min(440, library.width - 40)
        spacing: 10
        visible: Captures.count === 0 && !Library.scanning
                 && !(TextIndex.indexing && Captures.searchReadsText)
                 && !(typeof DocumentText !== "undefined" && DocumentText.indexing
                      && Captures.searchReadsText)
                 && !(Captures.duplicatesOnly && Duplicates.scanning)
                 && !(Captures.similarOnly && Similarities.scanning)
        readonly property string reason: visible ? Captures.emptyReason : ""
        readonly property var content: {
            void MimeDefaults.known
            void MimeDefaults.imagesDefault
            return root.emptyState(reason)
        }
        onVisibleChanged: {
            if (visible && Captures.emptyReason === "library" && !MimeDefaults.known)
                MimeDefaults.refresh()
        }

        Text {
            objectName: "libraryEmptyTitle"
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: emptyState.content.title
            font.family: Theme.fontFamily
            font.pixelSize: 16
            font.weight: Font.DemiBold
            color: Theme.brightForeground
            Accessible.role: Accessible.Heading
            Accessible.name: text
        }

        Text {
            objectName: "libraryEmptyDetail"
            width: parent.width
            visible: text !== ""
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: emptyState.content.detail
            font.family: Theme.fontFamily
            font.pixelSize: 13
            color: Theme.mutedText
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }

        Item { width: 1; height: 4; visible: emptyActions.count > 0 }

        // Side by side where they fit, two by two, or one above the other, in
        // a narrow window. Wrapped, every button takes the widest one's
        // width, so the rows line up rather than leave a ragged grid.
        Grid {
            id: emptyGrid
            objectName: "emptyActionsGrid"
            anchors.horizontalCenter: parent.horizontalCenter
            readonly property real widest: {
                let widest = 0
                for (let i = 0; i < emptyActions.count; ++i) {
                    const button = emptyActions.itemAt(i)
                    if (button) widest = Math.max(widest, button.implicitWidth)
                }
                return widest
            }
            readonly property bool wrapped: columns < emptyActions.count
            readonly property real rowWidth: {
                let total = Math.max(0, emptyActions.count - 1) * columnSpacing
                for (let i = 0; i < emptyActions.count; ++i) {
                    const button = emptyActions.itemAt(i)
                    if (button) total += button.implicitWidth
                }
                return total
            }
            readonly property real pairWidth: 2 * widest + columnSpacing
            columns: rowWidth <= library.width - 40 ? Math.max(1, emptyActions.count)
                     : pairWidth <= library.width - 40 ? 2 : 1
            columnSpacing: 8
            rowSpacing: 8

            Repeater {
                id: emptyActions
                model: emptyState.content.actions
                PillButton {
                    required property string modelData
                    required property int index
                    objectName: "emptyAction_" + modelData
                    width: emptyGrid.wrapped ? emptyGrid.widest : implicitWidth
                    // Off behind a sheet: a sheet button over one must not press it too.
                    enabled: !root.anySheetOpen && (modelData !== "set-default" || !MimeDefaults.busy)
                    active: index === 0
                    label: ({ "did-you-mean": "Did you mean \u201c" + Captures.didYouMean + "\u201d?",
                              "text-settings": "Text search settings",
                              "clear-search": "Clear search", "clear-filters": "Clear filters",
                              "show-all": "Show the whole library", "add-folder": "Add folder",
                              "open-file": "Open file", "demo": "Try the demo library",
                              "set-default": MimeDefaults.busy ? "Setting as default…"
                                                               : "Set as default viewer" })[modelData]
                    toolTip: ({ "set-default": "Open pictures and videos with Omaroll from the file manager",
                                "demo": "A fictional library in a new window" })[modelData] || ""
                    onClicked: root.emptyAction(modelData)
                }
            }
        }

        // Offered once: without these rules a stock Omarchy tiles and dims
        // the viewer. Installing or Not now ends the offer for good.
        Column {
            objectName: "windowRulesOffer"
            width: parent.width
            visible: root.offersWindowRules(emptyState.reason)
            topPadding: 8
            spacing: 6
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: "Float the viewer and keep it opaque, the way Omarchy treats imv and mpv?"
                font.family: Theme.fontFamily
                font.pixelSize: 12
                color: Theme.mutedText
            }
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 8
                PillButton {
                    objectName: "windowRulesOfferInstall"
                    enabled: !root.anySheetOpen
                    label: "Install window rules"
                    toolTip: "Add Omaroll's rules to your Hyprland config. Settings can remove them."
                    onClicked: root.say(Settings.installWindowRules())
                }
                PillButton {
                    objectName: "windowRulesOfferDismiss"
                    enabled: !root.anySheetOpen
                    label: "Not now"
                    toolTip: "Settings can add them later"
                    onClicked: Settings.dismissWindowRulesOffer()
                }
            }
        }
    }

    Connections {
        target: MimeDefaults
        function onFinished(ok, summary) {
            // Settings shows its own result beside the button.
            if (!settingsSheet.visible) root.say(summary)
        }
    }

    FolderDialog {
        id: emptyFolderDialog
        title: "Add a folder to Omaroll"
        onAccepted: {
            root.say(Settings.addLibraryFolder(selectedFolder)
                     ? "Folder added. Omaroll is scanning it now."
                     : "That folder is already added, unavailable, or is your home folder")
        }
    }

    // Footer
    Item {
        id: footer
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        height: 32

        Rectangle {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: 1
            color: root.shade(Theme.foreground, 0.10)
        }

        Text {
            objectName: "footerStatus"
            anchors.left: parent.left
            anchors.leftMargin: 20
            anchors.right: notice.undoable ? footerUndo.left : helpHint.left
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            // A transcode runs for minutes with its output invisible, so the
            // in-flight names stay pinned here between transient notices.
            readonly property string making: {
                const pending = Actions.pendingOutputs
                if (pending.length === 0) {
                    return ""
                }
                const name = pending[0].substring(pending[0].lastIndexOf("/") + 1)
                return "Making " + name
                       + (pending.length > 1 ? " and " + (pending.length - 1) + " more…" : "…")
            }
            text: notice.text !== ""
                  ? notice.text
                  : making !== ""
                  ? making
                  : ""
            font.family: Theme.fontFamily
            font.pixelSize: 11
            color: notice.text !== "" && notice.text === Settings.organizationError ? Theme.red
                   : notice.text !== "" || making !== "" ? Theme.accent : Theme.mutedText
            Behavior on color { ColorAnimation { duration: 180 } }
            // A result is read out as it appears, the way a notification is.
            Accessible.role: notice.text !== "" ? Accessible.AlertMessage : Accessible.StaticText
            Accessible.name: text
        }

        FooterHints {
            objectName: "footerHints"
            selectedCount: library.checkedCount
            anchors.left: parent.left
            anchors.leftMargin: 20
            anchors.right: helpHint.left
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            height: 16
            visible: notice.text === "" && Actions.pendingOutputs.length === 0 && !root.libraryEmpty
        }

        // Undo for the result on the left, such as a move to Trash: a whole
        // button the footer's height, reached with Tab as well as Ctrl+Z.
        IconButton {
            id: footerUndo
            objectName: "footerUndoButton"
            anchors.right: helpHint.left
            anchors.rightMargin: 10
            anchors.top: parent.top
            anchors.topMargin: 1
            anchors.bottom: parent.bottom
            visible: notice.undoable
            // Not behind a sheet or menu, where Tab could still reach it.
            enabled: !root.anySheetOpen && !root.popupOpen
            label: "Undo"
            toolTip: "Undo"
            shortcut: ShortcutCatalog.sequence("library", "undo")[0]
            onClicked: {
                root.undo()
                library.forceActiveFocus()
            }
        }

        Text {
            id: helpHint
            anchors.right: parent.right
            anchors.rightMargin: 20
            anchors.verticalCenter: parent.verticalCenter
            text: Library.scanning ? "Scanning…" : ShortcutCatalog.sequence("library", "help")[0] + " Help"
            MouseArea { anchors.fill: parent; anchors.margins: -6; cursorShape: Qt.PointingHandCursor; onClicked: root.showShortcutHelp() }
            font.family: Theme.fontFamily
            font.pixelSize: 11
            color: Theme.mutedText
        }
    }

    DetailSheet {
        id: detail
        canCompare: root.comparisonPaths(detail.path,
            root.previewSelection(detail.path)).length > 1
        onRateRequested: function (stars) { root.rate(stars) }
        onCaptionEdited: function (text) {
            Settings.setCaption(detail.path, text)
            root.organizationStatus(text !== "" ? "Caption saved" : "Caption removed")
        }
        onStatusRequested: function (message) { root.say(message) }
        onUndoableStatusRequested: function (message, undoId) { root.sayUndoable(message, undoId) }
        objectName: "detail"
        selectionLabel: root.viewerPaths.indexOf(detail.path) < 0 ? ""
                        : (root.viewerPaths.indexOf(detail.path) + 1)
                          + " of " + root.viewerPaths.length + " selected files"
        enabled: !root.modalOpen && !root.popupOpen
        qrDetected: Qr.path === detail.path && Qr.detected
        onVisibleChanged: if (!visible) Qr.clear()
        onNavigateRequested: function (direction) { root.navigateDetail(direction) }
        onFullScreenRequested: function (enabled) { root.setViewerFullScreen(enabled) }
        // Anything that leaves the file where it is keeps the viewer open,
        // with the result said inside it. Favouriting a picture and being
        // dropped back into the grid read as a mistake. What removes the
        // file from view (trash, hide), opens another sheet (matte) or hands
        // off to an editor still closes it.
        readonly property var keepsViewer: ["preview", "play", "view", "open-document", "frame", "background", "export", "favorite",
                                            "copy", "copy-path", "copy-name", "ocr", "qr", "send", "tailscale", "files", "open-with"]
        onActionTriggered: function (id) {
            const targets = ["compare", "correctionsbatch"].indexOf(id) >= 0
                ? root.previewSelection(detail.path) : undefined
            if (id === "matte" && Matte.busy) { root.say("Background is still saving"); return }
            if (detail.keepsViewer.indexOf(id) < 0) {
                detail.close()
            }
            root.performForTargets(id, detail.path, detail.isVideo, targets)
        }
        status: notice.text
    }
    AlbumNameSheet {
        id: albumNameSheet
        objectName: "albumNameSheet"
        onSaved: function (name, count, mode) {
            if (mode === "albumRename") {
                if (root.renameFilterBefore === albumNameSheet.renameFrom) {
                    Captures.setAlbumFilter(name, Settings.albumPaths(name))
                }
                root.renamingCollection = false
                root.renameFilterBefore = ""
                if (root.renameReturn) root.renameReturn = {kind: "album", name: name}
                root.say("Renamed album to " + name)
                return
            }
            if (mode === "tagRename") {
                if (root.renameFilterBefore === albumNameSheet.renameFrom) {
                    Captures.setTagFilter(name, Settings.tagPaths(name))
                }
                root.renamingCollection = false
                root.renameFilterBefore = ""
                if (root.renameReturn) root.renameReturn = {kind: "tag", name: name}
                root.say("Renamed tag to " + name)
                return
            }
            if (mode === "smart") {
                const view = Settings.smartCollection(name)
                Captures.applyView(name, view,
                                   view.tag ? Settings.tagPaths(String(view.tag)) : [])
                root.say("Saved smart collection " + name)
            } else if (mode === "tag" && count === 0) {
                Captures.setTagFilter(name, Settings.tagPaths(name))
                root.say("Created tag " + name)
            } else if (count === 0) {
                Captures.folderFilter = ""
                Captures.setAlbumFilter(name, Settings.albumPaths(name))
                root.say("Created album " + name)
            } else {
                root.say("Added " + count + (count === 1 ? " item" : " items")
                         + " to " + name)
            }
        }
        // A cancelled rename must not leave the filter handlers held off.
        onVisibleChanged: if (!visible) {
            root.renamingCollection = false
            root.renameFilterBefore = ""
            const back = root.renameReturn
            root.renameReturn = null
            if (back) {
                // Later, once modalOpen and the sidebar's enabled state have
                // caught up with the sheet closing.
                Qt.callLater(function () {
                    if (folderSidebar.visible && folderSidebar.enabled && !root.modalOpen)
                        folderSidebar.focusCollection(back.kind, back.name)
                    else
                        root.restoreFocusAfterSheet()
                })
            } else {
                root.restoreFocusAfterSheet()
            }
        }
    }

    // Rename and delete for an album or tag, from Browse or the sidebar.
    // A rename from a sidebar row's menu gives the keyboard back to that
    // row, under its new name.
    property var renameReturn: null
    function renameCollection(mode, name) {
        root.renameReturn = null
        root.renamingCollection = true
        root.renameFilterBefore = mode === "album" ? Captures.albumFilter : Captures.tagFilter
        albumNameSheet.openRename(mode, name)
    }
    // Saved views that open the album or tag go with it; Undo brings both
    // back.
    function deleteCollection(mode, name, confirmed) {
        const before = Settings.latestUndoId
        // A tag's nested tags go with it, so that is asked first.
        const nested = mode === "tag" ? Settings.nestedTagCount(name) : 0
        if (nested > 0 && confirmed !== true) {
            root.pendingCollectionDelete = {mode: mode, name: name}
            confirm.title = "Delete tag " + name + " and "
                            + (nested === 1 ? "1 nested tag?" : nested + " nested tags?")
            confirm.detail = "No file is changed; keywords read from files are hidden here. Ctrl+Z puts it all back."
            // Once the row menu that asked has closed and handed back the
            // keyboard, so the question keeps it.
            Qt.callLater(confirm.open)
            return
        }
        const views = mode === "album" ? Settings.deleteAlbum(name) : Settings.deleteTag(name)
        const message = "Deleted " + mode + " " + name + root.deletedAlso(nested, views)
        const undoId = Settings.latestUndoId !== before ? Settings.latestUndoId : 0
        if (Settings.organizationError !== "") root.say(Settings.organizationError)
        else root.sayUndoable(message, undoId)
    }

    // What else a deletion took, as " and 2 nested tags" or
    // ", 1 nested tag and the saved view that used it".
    function deletedAlso(nested, views) {
        const parts = []
        if (nested > 0) parts.push(nested === 1 ? "1 nested tag" : nested + " nested tags")
        if (views === 1) parts.push("the saved view that used it")
        else if (views > 1) parts.push(views + " saved views that used it")
        if (parts.length === 0) return ""
        if (parts.length === 1) return " and " + parts[0]
        return ", " + parts[0] + " and " + parts[1]
    }

    DateJumpMenu {
        id: dateJump
        host: root
        onJumpRequested: function (key) {
            if (!library.positionAtMonth(key)) root.say("Nothing from then in this view")
            library.forceActiveFocus()
        }
        onFilterRequested: function (from, to, label) {
            Captures.setDateRange(from, to, 0)
            root.say("Showing " + label)
            library.forceActiveFocus()
        }
    }

    AlbumActionMenu {
        id: albumActionMenu
        host: root
        nameSheet: albumNameSheet
        grid: library
    }

    MatteSheet {
        id: matteSheet
        objectName: "matteSheet"
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    CorrectionSheet {
        id: correctionSheet
        objectName: "correctionSheet"
        onCopied: root.say("Region copied to the clipboard")
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    BatchCorrectionSheet {
        id: batchSheet
        objectName: "batchCorrectionSheet"
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    CompareSheet {
        id: compareSheet
        objectName: "compareSheet"
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
        onFinished: function (message, undoId) {
            root.sayUndoable(message, undoId)
            library.clearChecked()
            Library.refresh()
        }
    }

    ExportSheet {
        id: exportSheet
        objectName: "exportSheet"
        onExported: function (count, description) {
            root.say("Converting " + (count === 1 ? "1 file" : count + " files")
                     + " to " + description)
            library.clearChecked()
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    RenameSheet {
        id: renameSheet
        objectName: "renameSheet"
        onRenamed: function (oldPath, newPath, fileName) {
            if (library.isChecked(oldPath)) {
                library.toggleChecked(oldPath)
                root.pendingRenamedCheck = renameSheet.renamedMediaPath
            }
            Settings.relocatePath(oldPath, newPath)
            Library.addExtraFiles([newPath])
            root.viewerPaths = root.viewerPaths.map(function (path) {
                return path === oldPath ? newPath : path
            })
            root.pendingRevealPath = renameSheet.renamedMediaPath
            root.say("Renamed to " + fileName)
            Library.refresh()
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    TailscaleSheet {
        id: tailscaleSheet
        objectName: "tailscaleSheet"
        onSent: function (machine, count) {
            root.say("Sending " + (count === 1 ? "1 file" : count + " files") + " to " + machine)
        }
        // Opened over the viewer, it took the keyboard; hand it back.
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }
    TextReviewSheet {
        id: textReviewSheet
        objectName: "textReviewSheet"
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    LibraryBrowserSheet {
        id: libraryBrowser
        objectName: "libraryBrowser"
        // Browse restores focus after it closes. Open the next sheet on the
        // following event-loop turn so its text field wins that handoff.
        onCreateAlbumRequested: Qt.callLater(function () { albumNameSheet.open([]) })
        onCreateTagRequested: Qt.callLater(function () { albumNameSheet.open([], "tag") })
        onRenameCollectionRequested: Qt.callLater(function () { root.renameCollection(mode, name) })
        onSaveSmartCollectionRequested: Qt.callLater(function () {
            albumNameSheet.open([], "smart", Captures.currentView())
        })
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    EditorChooser {
        id: editorChooser
        objectName: "editorChooser"
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    SettingsSheet {
        id: settingsSheet
        objectName: "settingsSheet"
        onRescanRequested: Library.refresh()
        onCreateAlbumRequested: {
            settingsSheet.close()
            albumNameSheet.open([])
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    ConfirmSheet {
        id: confirm
        objectName: "confirm"
        confirmLabel: root.pendingCollectionDelete.name !== undefined ? "Delete" : "Move to Trash"
        onAccepted: {
            const target = root.pendingCollectionDelete
            if (target.name !== undefined) root.deleteCollection(target.mode, target.name, true)
            else root.trashPending()
        }
        onVisibleChanged: {
            if (visible) return
            root.restoreFocusAfterSheet()
            // After onAccepted, which follows the close.
            Qt.callLater(function () { root.pendingCollectionDelete = ({}) })
        }
    }
    // A tag delete waiting on the same question, {mode, name}.
    property var pendingCollectionDelete: ({})

    // Moves what the Trash prompt was asked about, once it is confirmed or
    // when Settings says not to ask.
    function trashPending() {
        if (root.pendingDuplicateKeep.path !== undefined) {
            Actions.moveDuplicateCopiesToTrash(root.pendingDuplicateKeep, root.pendingDeleteBatch)
            root.say("Checking exact copies before moving them")
        } else if (root.pendingDeleteBatch.length > 0) {
            const records = []
            const failed = []
            for (const target of root.pendingDeleteBatch) {
                const record = Actions.trashCaptured(target)
                if (record.path !== undefined) records.push(record)
                else failed.push(target.viewedPath)
            }
            const moved = records.length
            // The whole batch is one step, so one Undo puts it all back.
            const undoId = Settings.pushTrashUndo(records, null)
            if (moved > 0) {
                root.sayUndoable(moved === root.pendingDeleteBatch.length
                         ? "Moved " + moved + (moved === 1 ? " item" : " items") + " to Trash"
                         : "Moved " + moved + " of " + root.pendingDeleteBatch.length + " items to Trash",
                         undoId)
            }
            library.clearChecked()
            for (const path of failed) library.toggleChecked(path)
            if (failed.length > 0) root.sayUndoable("Moved " + moved + " of " + root.pendingDeleteBatch.length
                                          + " items to Trash; " + failed.length + " could not be moved",
                                          undoId)
            Library.refresh()
        } else {
            const record = Actions.trashCaptured(root.pendingDeleteTarget)
            if (record.path !== undefined) {
                root.sayUndoable("Moved to Trash", Settings.pushTrashUndo([record], null))
                Library.refresh()
            }
        }
        root.pendingDeleteTarget = ({})
        root.pendingDeleteBatch = []
        root.pendingDuplicateKeep = ({})
    }

    ConfirmSheet {
        id: permanentConfirm
        objectName: "permanentConfirm"
        property var paths: []
        confirmLabel: "Delete permanently"
        onAccepted: {
            const targets = permanentConfirm.paths.slice()
            permanentConfirm.paths = []
            root.deletePermanently(targets)
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    // Files dragged in from another app open in the viewer, as from the file
    // manager; folders are offered as library folders first. The library's
    // own tiles are not dropped back on it.
    function openDropped(urls) {
        const sorted = Actions.sortDrop(urls)
        if (sorted.folders.length > 0) {
            // Asked here first; the files open once it is answered, so the
            // viewer cannot come up over the question.
            folderDropConfirm.folders = sorted.folders
            folderDropConfirm.folderUrls = sorted.folderUrls
            folderDropConfirm.pendingFiles = sorted.files
            root.raise()
            root.requestActivate()
            folderDropConfirm.open()
        } else if (sorted.files.length > 0) {
            Actions.openFiles(sorted.files)
        }
        if (sorted.note !== "") root.say(sorted.note)
        else if (sorted.files.length === 0 && sorted.folders.length === 0) root.say("Nothing there to open")
    }

    function addDroppedFolders(folders, urls) {
        let added = 0
        for (const url of urls) {
            if (Settings.addLibraryFolder(url)) ++added
        }
        if (folders.length === 1) {
            root.say(added === 1 ? "Folder added. Omaroll is scanning it now."
                                 : "That folder is already added, unavailable, or is your home folder")
            if (added === 1) root.openFolder(folders[0])
        } else {
            root.say(added === folders.length ? "Added " + added + " folders. Omaroll is scanning them now."
                     : added > 0 ? "Added " + added + " of " + folders.length
                                   + " folders; the rest are already added, unavailable, or your home folder"
                     : "Those folders are already added, unavailable, or your home folder")
        }
    }

    ConfirmSheet {
        id: folderDropConfirm
        objectName: "folderDropConfirm"
        property var folders: []
        property var folderUrls: []
        // Dropped with the folders; opened when the question is answered.
        property var pendingFiles: []
        title: folders.length === 1 ? "Add this folder to Omaroll?"
                                    : "Add these " + folders.length + " folders to Omaroll?"
        detail: folders.join("\n") + "\n\nOmaroll watches " + (folders.length === 1 ? "it" : "them")
                + " for pictures and videos. Nothing is moved or copied."
        confirmLabel: folders.length === 1 ? "Add folder" : "Add folders"
        onAccepted: {
            const folders = folderDropConfirm.folders
            const urls = folderDropConfirm.folderUrls
            folderDropConfirm.folders = []
            folderDropConfirm.folderUrls = []
            root.addDroppedFolders(folders, urls)
        }
        onVisibleChanged: {
            if (visible) return
            root.restoreFocusAfterSheet()
            const files = folderDropConfirm.pendingFiles
            folderDropConfirm.pendingFiles = []
            if (files.length > 0) Actions.openFiles(files)
        }
    }

    // Damaged or clearly incomplete organization, found at launch. Asked once,
    // after the first frame so the check never delays the window; Escape asks
    // again next launch, and Settings keeps the restore button meanwhile.
    property bool launchFramed: false
    property bool launchRestoreAsked: false
    Connections {
        target: root
        enabled: !root.launchFramed
        function onFrameSwapped() {
            root.launchFramed = true
            // A damaged file with no backup to offer is still said, once.
            if (Settings.launchWarning === "" && Settings.organizationError !== "")
                root.say(Settings.organizationError)
            Qt.callLater(root.offerLaunchRestore)
        }
    }
    onVisibleChanged: if (visible) Qt.callLater(root.offerLaunchRestore)
    function offerLaunchRestore() {
        if (root.launchRestoreAsked || !root.launchFramed || !root.visible || Settings.launchWarning === "")
            return
        if (root.anySheetOpen) {
            // Asked once the sheet in the way is closed.
            launchRestoreRetry.start()
            return
        }
        root.launchRestoreAsked = true
        launchRestore.detail = Settings.launchWarning
        launchRestore.open()
    }
    Timer {
        id: launchRestoreRetry
        interval: 1000
        onTriggered: root.offerLaunchRestore()
    }
    Connections {
        target: Settings
        function onLaunchWarningChanged() { root.offerLaunchRestore() }
    }

    ConfirmSheet {
        id: launchRestore
        objectName: "launchRestore"
        title: "Restore your organization?"
        confirmLabel: "Restore backup"
        cancelLabel: Settings.organizationError !== "" ? "Not now" : "Keep as is"
        onAccepted: {
            const result = Settings.restoreLastGoodBackup()
            if (result.ok) {
                Captures.setAlbumFilter("", [])
                Captures.setTagFilter("", [])
                Captures.clearSmartCollection()
            }
            root.say(result.message)
        }
        onCancelled: {
            const error = Settings.keepCurrentOrganization()
            if (error === "") return
            // Nothing was decided: ask again with the reason, so it can be
            // retried or the backup restored without a restart.
            launchRestore.detail = error + "\n\n" + Settings.launchWarning
            launchRestore.open()
        }
        onVisibleChanged: if (!visible) root.restoreFocusAfterSheet()
    }

    DropArea {
        id: libraryDrop
        objectName: "libraryDropArea"
        anchors.fill: parent
        keys: ["text/uri-list"]
        // Not under a sheet, the detail view or an open menu.
        enabled: !root.anySheetOpen && !root.popupOpen
        onEntered: function (drag) {
            if (!drag.hasUrls || drag.source !== null) drag.accepted = false
            else drag.accept(Qt.CopyAction)
        }
        onDropped: function (drop) {
            if (!drop.hasUrls || drop.source !== null) return
            drop.accept(Qt.CopyAction)
            root.openDropped(drop.urls)
        }
    }
    DropHighlight {
        objectName: "libraryDropHighlight"
        shown: libraryDrop.containsDrag
        label: "Drop files to open them, or folders to add them"
    }

    // Transient status line, so a result or a missing handler is reported where
    // the user is already looking rather than swallowed.
    QtObject {
        id: notice
        property string text: ""
        // The undo step this notice reports, while it is still the latest.
        property int undoId: 0
        readonly property bool undoable: notice.text !== "" && notice.undoId > 0
                                         && notice.undoId === Settings.latestUndoId
    }

    Timer {
        id: noticeTimer
        interval: 4200
        // Kept while its Undo has the keyboard.
        onTriggered: if (footerUndo.activeFocus) restart(); else notice.text = ""
    }

    Connections {
        target: Actions
        function onDuplicateCleanupFinished(moved, skipped, trashed) {
            const undoId = Settings.pushTrashUndo(trashed, null)
            if (skipped.length === 0) root.sayUndoable("Moved " + moved + " exact copies to Trash", undoId)
            else if (undoId > 0) notice.undoId = undoId
            library.clearChecked()
            Library.refresh()
        }
        function onFailed(message) { root.say(message) }
        function onReported(message) { root.say(message) }
        // A finished transcode lands next to its source, not at the top, so
        // show where it went: select it once the rescan brings it in.
        function onOutputSettled(path, saved) {
            if (saved) {
                Library.addExtraFiles([path])
                root.pendingRevealPath = path
            }
        }
        // The file was made earlier: open straight onto it. Selection plus a
        // footer line was too subtle to read as anything happening at all.
        function onOutputAlreadyDone(path) {
            Library.addExtraFiles([path])
            root.openPath(path)
        }
    }

    Connections {
        target: ImageEdit
        function onSaved(outputPath, jobId) {
            Library.addExtraFiles([outputPath])
            Library.refresh()
            root.say("Saved a corrected copy beside the original")
        }
        function onBatchFinished(succeeded, failed, results, jobId) {
            const outputs = []
            for (const result of results) {
                if (result.output !== "") outputs.push(result.output)
            }
            Library.addExtraFiles(outputs)
            Library.refresh()
            root.say(failed > 0
                     ? "Corrected " + succeeded + " of " + (succeeded + failed) + " files"
                     : "Saved corrected copies beside the originals")
        }
    }

    Connections {
        target: Matte
        function onSaved(outputPath) {
            Library.addExtraFiles([outputPath])
            Library.refresh()
        }
        function onFinished(outputPath, saved, copied) {
            if (copied) root.say(saved ? "Image copied and saved beside the original" : "Image copied")
        }
        function onFailed(message) { root.say(message) }
    }

    function showShortcutHelp() {
        shortcutHelp.context = detail.visible ? "preview" : "library"
        // A key that means one thing for a video and another for a picture
        // (M, 0) is listed only for the kind on screen.
        shortcutHelp.video = detail.visible && detail.isVideo
        shortcutHelp.open()
    }
    ShortcutHelp {
        id: shortcutHelp
        objectName: "libraryShortcutHelp"
        onClosed: root.restoreFocusAfterSheet()
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "help")
        enabled: !root.modalOpen && !root.popupOpen
        onActivated: root.showShortcutHelp()
    }

    // Shortcuts. All disabled while a sheet is open, which owns its own keys.
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "copy-path")
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("copy-path", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("matte")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("matte", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("corrections")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("corrections", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("correctionsbatch")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("correctionsbatch", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("compare")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("compare", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("trim")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("trim", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("play")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("play", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("annotate")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("annotate", root.currentPath())
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "develop")
        enabled: !root.anySheetOpen && !root.popupOpen && !filters.searchActive && !root.sidebarFocused
        onActivated: root.perform("develop", root.currentPath())
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "choose-editor")
        enabled: !root.anySheetOpen && !root.popupOpen && !filters.searchActive && !root.sidebarFocused
        onActivated: root.perform("choose-editor", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("ocr")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("ocr", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("export")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: library.checkedCount > 0
                     ? root.openExport(library.checkedPaths())
                     : root.perform("export", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("rename")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("rename", root.currentPath())
    }
    // With a selection, the keys that have a bulk form act on all of it, as
    // the header buttons and a drag do; otherwise on the highlighted tile.
    Shortcut {
        sequences: [Registry.shortcutFor("copy")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: library.checkedCount > 0 ? Actions.copyUris(library.checkedPaths())
                                              : root.perform("copy", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("send")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: library.checkedCount > 0 ? Registry.runBatch("send", library.checkedPaths())
                                              : root.perform("send", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("favorite")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: library.checkedCount > 0 ? root.markChecked("favorite")
                                              : root.perform("favorite", root.currentPath())
    }
    // Undo the destructive organization marks, from the grid or the viewer.
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "undo")
        enabled: !root.modalOpen && !root.popupOpen && !filters.searchActive
                 && !detail.captionEditing && Settings.undoAvailable
        onActivated: root.undo()
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "delete")
        autoRepeat: false
        enabled: !root.anySheetOpen && !root.popupOpen && !filters.searchActive && !root.sidebarFocused
        onActivated: root.requestPermanentDelete(library.checkedCount > 0
                      ? library.checkedPaths() : [root.currentPath()])
    }
    // Ctrl rather than a bare H, which the grid uses for vim-style movement.
    // Modified keys are not swallowed by the search field, so guard it.
    Shortcut {
        sequences: [Registry.shortcutFor("hide")]
        enabled: !root.anySheetOpen && !root.popupOpen && !filters.searchActive && !root.sidebarFocused
        onActivated: library.checkedCount > 0 ? root.markChecked("hide")
                                              : root.perform("hide", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("files")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("files", root.currentPath())
    }
    Shortcut {
        sequences: [Registry.shortcutFor("open-with")]
        enabled: !root.anySheetOpen && !root.popupOpen && !root.sidebarFocused
        onActivated: root.perform("open-with", root.currentPath())
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "refresh")
        enabled: !root.anySheetOpen && !root.popupOpen
        onActivated: Library.refresh()
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "search")
        enabled: !root.anySheetOpen && !root.popupOpen
        onActivated: filters.focusSearch()
    }
    // Number keys jump between sections, in the order the filter bar shows them.
    Repeater {
        model: 8
        Item {
            id: sectionKey
            required property int index
            Shortcut {
                sequences: [ShortcutCatalog.sequence("library", "sections")[sectionKey.index]]
                enabled: !root.anySheetOpen && !root.popupOpen
                onActivated: filters.selectSection(sectionKey.index)
            }
        }
    }
    // Alt with a digit rates. Plain digits already jump between sections,
    // and the viewer keeps 0 and 1 for zoom, so the modifier is the same in
    // both places.
    Repeater {
        model: 6
        Item {
            id: ratingKey
            required property int index
            Shortcut {
                sequences: [ShortcutCatalog.sequence("library", "rating")[ratingKey.index]]
                enabled: !root.modalOpen && !root.popupOpen && !filters.searchActive && !root.sidebarFocused
                onActivated: root.rate(ratingKey.index)
            }
        }
    }
    // Organize for the selection, or the current tile, with its filter
    // field taking the keyboard.
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "organize")
        enabled: !root.anySheetOpen && !root.popupOpen && !filters.searchActive && !root.typing && !root.sidebarFocused
        onActivated: root.openOrganize()
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "select-all")
        enabled: !root.anySheetOpen && !root.popupOpen
        onActivated: library.checkAll()
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "folders")
        autoRepeat: false
        enabled: !root.anySheetOpen && !root.popupOpen && !filters.searchActive
        onActivated: root.toggleFolderSidebar()
    }
    // Tile size, the way every browser and file manager does it.
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "larger")
        enabled: !root.anySheetOpen && !root.popupOpen
        onActivated: Settings.tileWidth += library.tileStep
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "smaller")
        enabled: !root.anySheetOpen && !root.popupOpen
        onActivated: Settings.tileWidth -= library.tileStep
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "reset")
        enabled: !root.anySheetOpen && !root.popupOpen
        onActivated: Settings.tileWidth = 240
    }
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "quit")
        onActivated: Qt.quit()
    }
    // The desktop's file chooser, from the library or its preview, as the
    // empty library's Open file button does.
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "open-file")
        enabled: !root.modalOpen && !root.popupOpen
        autoRepeat: false
        onActivated: Actions.chooseFilesToOpen()
    }
    // Sheets can move focus into a child control, so Escape is owned here at
    // window scope. With no sheet, the search field still owns its Escape.
    Shortcut {
        sequences: ShortcutCatalog.sequence("library", "escape")
        enabled: !root.popupOpen && (root.anySheetOpen || !filters.searchActive)
        onActivated: {
            // Unwind the viewer's editor/menu before the preview.
            // A nested sheet keeps Escape until it closes.
            if (!root.modalOpen && detail.visible && detail.dismissTransient()) {
                return
            }
            if (root.anySheetOpen) {
                root.dismissTopLayer()
            } else if (library.checkedCount > 0) {
                library.clearChecked()
            } else if (Captures.findingSimilar) {
                Captures.similarOnly = false
            } else {
                root.close()
            }
        }
    }
}
