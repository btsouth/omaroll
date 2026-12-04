import QtQuick
import QtQuick.Window
import QtQuick.Controls.Basic
import QtQuick.Dialogs

FocusScope {
    id: root

    property int section: 0
    property string query: ""
    property string folderMessage: ""
    readonly property bool compact: height < 560
    readonly property int minimumChoicesHeight: 120
    readonly property var dateChoices: {
        const rows = []
        for (const month of Captures.dateBuckets) {
            rows.push({type: "month", value: month.key, label: month.label,
                       count: month.count, from: month.from, to: month.to})
            for (const day of Captures.dateDays(month.key)) {
                rows.push({type: "day", value: day.date, label: day.label,
                           count: day.count, from: day.date, to: day.date})
            }
        }
        return rows
    }
    // Cameras first, then lenses, each most used first. Rows carry their
    // type so one list can filter on either field.
    readonly property var cameraChoices: {
        const rows = []
        for (const camera of Captures.cameras) {
            rows.push({type: "camera", value: camera.name, label: camera.name,
                       count: camera.count})
        }
        for (const lens of Captures.lenses) {
            rows.push({type: "lens", value: lens.name, label: lens.name, count: lens.count})
        }
        return rows
    }
    readonly property bool hasCameras: Captures.cameras.length > 0
                                       || Captures.lenses.length > 0
    readonly property var sourceChoices: section === 0 ? Captures.folders
                                         : section === 1 ? Settings.albumNames
                                         : section === 2 ? dateChoices
                                         : section === 3 ? Settings.tagNames
                                         : section === 5 ? cameraChoices
                                         : Settings.smartCollectionNames
    readonly property var filteredChoices: {
        if (query === "") {
            return sourceChoices
        }
        const folded = query.toLocaleLowerCase()
        const result = []
        for (let index = 0; index < sourceChoices.length; index++) {
            const value = sourceChoices[index]
            const label = typeof value === "object" ? String(value.label) : String(value)
            if (label.toLocaleLowerCase().includes(folded)) {
                result.push(value)
            }
        }
        return result
    }
    signal createAlbumRequested()
    signal createTagRequested()
    signal saveSmartCollectionRequested()
    signal renameCollectionRequested(string mode, string name)

    // Each kind of choice under its own title, so the rows
    // read as groups rather than one wall of pills.
    component GroupTitle: Text {
        width: parent ? parent.width : 0
        font.family: Theme.fontFamily
        font.pixelSize: Math.round(12 * Theme.textScale)
        font.weight: Font.DemiBold
        color: Theme.foreground
        Accessible.role: Accessible.Heading
        Accessible.name: text
    }

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    function formatCount(value) {
        return Number(value).toLocaleString(Qt.locale(), "f", 0)
    }

    function open() {
        section = Captures.albumFilter !== "" ? 1
                  : Captures.dateFrom !== "" || Captures.modifiedAfter !== "" ? 2
                  : Captures.tagFilter !== "" ? 3
                  : Captures.cameraFilter !== "" || Captures.lensFilter !== "" ? 5
                  : Captures.smartCollectionFilter !== "" ? 4 : 0
        folderSearch.text = ""
        query = ""
        folderMessage = ""
        visible = true
        Qt.callLater(function () {
            root.syncCurrentChoice()
            folderSearch.forceActiveFocus()
        })
    }

    // Escape answers the delete question first, then closes Browse.
    function close() {
        if (deleteConfirm.visible) deleteConfirm.close()
        else visible = false
    }
    function addFolder() { folderDialog.open() }

    function clearLibraryView() {
        Captures.duplicatesOnly = false
        Captures.similarOnly = false
        Captures.folderFilter = ""
        Captures.setAlbumFilter("", [])
        Captures.setTagFilter("", [])
        Captures.cameraFilter = ""
        Captures.lensFilter = ""
        Captures.minimumRating = 0
        Captures.clearDateRange()
        Captures.clearSmartCollection()
    }

    function showAll() {
        clearLibraryView()
        close()
    }

    // Facets combine: each choice replaces only its own kind, so a folder,
    // a date and a camera narrow together. Whole library and saved views
    // start over; the chips under the filter bar clear one facet at a time.
    function showDuplicates() {
        Captures.duplicatesOnly = true
        close()
    }

    function showSimilar() {
        Captures.similarOnly = true
        close()
    }

    function showFolder(path) {
        Captures.folderFilter = path
        close()
    }

    function showAlbum(name) {
        Captures.setAlbumFilter(name, Settings.albumPaths(name))
        close()
    }

    function showDate(choice) {
        Captures.setDateRange(choice.from, choice.to, 0)
        close()
    }

    function showTag(name) {
        Captures.setTagFilter(name, Settings.tagPaths(name))
        close()
    }

    function showCamera(choice) {
        if (choice.type === "lens") {
            Captures.lensFilter = String(choice.value)
        } else {
            Captures.cameraFilter = String(choice.value)
        }
        close()
    }

    function showSmart(name) {
        clearLibraryView()
        const view = Settings.smartCollection(name)
        Captures.applyView(name, view,
                           view.tag ? Settings.tagPaths(String(view.tag)) : [])
        close()
    }

    function isoDate(date) {
        const pad = function (value) { return String(value).padStart(2, "0") }
        return date.getFullYear() + "-" + pad(date.getMonth() + 1) + "-" + pad(date.getDate())
    }

    function showRecent(days, modified) {
        const today = new Date()
        const first = new Date(today.getFullYear(), today.getMonth(), today.getDate() - days + 1)
        Captures.setDateRange(isoDate(first), isoDate(today), modified ? 1 : 0)
        close()
    }

    function showSinceLastVisit() {
        if (Settings.previousVisit === "") {
            showRecent(1, true)
            return
        }
        Captures.setModifiedAfter(Settings.previousVisit)
        close()
    }

    function openCurrentChoice() {
        if (!choices.currentItem || !choices.currentItem.visible) {
            return
        }
        root.openChoice(choices.currentIndex)
    }

    function nameForPath(path) {
        const parts = path.split("/").filter(function (part) { return part !== "" })
        return parts.length > 0 ? parts[parts.length - 1] : path
    }

    function contextForPath(path) {
        const parts = path.split("/").filter(function (part) { return part !== "" })
        if (parts.length < 2) {
            return path
        }
        return parts.slice(Math.max(0, parts.length - 3), parts.length - 1).join(" / ")
    }

    function firstMatchIndex() {
        return choices.count > 0 ? 0 : -1
    }

    function currentChoiceIndex() {
        const selected = section === 0 ? Captures.folderFilter
                         : section === 1 ? Captures.albumFilter
                         : section === 3 ? Captures.tagFilter
                         : section === 4 ? Captures.smartCollectionFilter
                         : section === 5 ? (Captures.cameraFilter !== ""
                                            ? Captures.cameraFilter : Captures.lensFilter) : ""
        if (selected !== "") {
            for (let index = 0; index < filteredChoices.length; index++) {
                const choice = filteredChoices[index]
                const value = typeof choice === "object" ? String(choice.value) : String(choice)
                if (value === selected) {
                    return index
                }
            }
        }
        return firstMatchIndex()
    }

    function syncCurrentChoice() {
        choices.currentIndex = currentChoiceIndex()
        if (choices.currentIndex >= 0) {
            choices.positionViewAtIndex(choices.currentIndex, ListView.Center)
        }
    }

    function moveChoice(direction) {
        if (choices.count === 0) {
            return
        }
        choices.currentIndex = (choices.currentIndex + direction + choices.count) % choices.count
        choices.positionViewAtIndex(choices.currentIndex, ListView.Contain)
    }

    function openChoice(index) {
        if (index < 0 || index >= choices.count) {
            return
        }
        const choice = choices.model[index]
        if (section === 0) showFolder(String(choice))
        else if (section === 1) showAlbum(String(choice))
        else if (section === 2) showDate(choice)
        else if (section === 3) showTag(String(choice))
        else if (section === 5) showCamera(choice)
        else showSmart(String(choice))
    }

    // With |confirmedName|, the tag the delete question named: that one goes,
    // whatever row is current now.
    function deleteCurrentChoice(confirmedName) {
        const confirmed = confirmedName !== undefined && confirmedName !== null && confirmedName !== ""
        const index = choices.currentIndex
        if (section === 0 || section === 2 || section === 5
                || (!confirmed && (index < 0 || index >= choices.count))) {
            return
        }
        if (confirmed && section !== 3) return
        const name = confirmed ? String(confirmedName) : String(choices.model[index])
        // Saved views that open a deleted album or tag go with it.
        let views = 0
        // A tag's nested tags go with it, so that is asked first.
        const nested = section === 3 ? Settings.nestedTagCount(name) : 0
        if (nested > 0 && !confirmed) {
            deleteConfirm.name = name
            deleteConfirm.title = "Delete tag " + name + " and "
                                  + (nested === 1 ? "1 nested tag?" : nested + " nested tags?")
            deleteConfirm.open()
            return
        }
        if (section === 1) views = Settings.deleteAlbum(name)
        else if (section === 3) views = Settings.deleteTag(name)
        else Settings.deleteSmartCollection(name)
        const also = []
        if (nested > 0) also.push(nested === 1 ? "1 nested tag" : nested + " nested tags")
        if (views === 1) also.push("the saved view that used it")
        else if (views > 1) also.push(views + " saved views that used it")
        folderMessage = "Deleted " + name
                        + (also.length === 1 ? " and " + also[0]
                           : also.length === 2 ? ", " + also[0] + " and " + also[1] : "")
                        + (section === 4 ? "" : ". Ctrl+Z in the library puts it back.")
        Qt.callLater(syncCurrentChoice)
    }

    function renameCurrentChoice() {
        const index = choices.currentIndex
        if (index < 0 || index >= choices.count || (root.section !== 1 && root.section !== 3)) {
            return
        }
        const name = String(choices.model[index])
        root.close()
        root.renameCollectionRequested(root.section === 1 ? "album" : "tag", name)
    }

    visible: false
    anchors.fill: parent
    focus: visible
    onQueryChanged: Qt.callLater(syncCurrentChoice)
    onSectionChanged: Qt.callLater(function () {
        root.syncCurrentChoice()
    })

    WheelHandler {
        target: null
        enabled: root.visible
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: function (event) { event.accepted = true }
    }

    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.6)

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
            onClicked: function (mouse) {
                if (mouse.button === Qt.LeftButton) {
                    root.close()
                }
            }
        }
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(640 * Theme.controlScale, root.width - (root.compact ? 28 : 50))
        height: Math.min(680, root.height - (root.compact ? 28 : 50))
        radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 4
        color: root.shade(Theme.background, 0.98)
        border.width: 1
        border.color: root.shade(Theme.foreground, 0.20)

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
        }

        Item {
            id: contentArea
            anchors.fill: parent
            anchors.margins: root.compact ? 14 : 22
            readonly property int spacing: root.compact ? 8 : 12

            // Wrapped source controls scroll here so the choices list keeps a
            // usable height in the smallest supported window.
            Flickable {
                id: controlsFlickable
                objectName: "libraryControls"
                width: parent.width
                height: Math.min(controlsColumn.implicitHeight,
                                 Math.max(0, parent.height - root.minimumChoicesHeight
                                             - facetGroup.height - searchBox.height
                                             - 3 * parent.spacing))
                contentWidth: width
                contentHeight: controlsColumn.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                function revealFocusedControl() {
                    const focused = root.Window.window ? root.Window.window.activeFocusItem : null
                    let ancestor = focused
                    while (ancestor && ancestor !== controlsColumn) ancestor = ancestor.parent
                    if (!focused || ancestor !== controlsColumn) return
                    const top = focused.mapToItem(controlsColumn, 0, 0).y
                    const bottom = top + focused.height
                    const maximum = Math.max(0, contentHeight - height)
                    if (top < contentY) contentY = Math.max(0, top)
                    else if (bottom > contentY + height) contentY = Math.min(maximum, bottom - height)
                }

                Connections {
                    target: root.Window.window
                    function onActiveFocusItemChanged() {
                        if (root.visible) Qt.callLater(controlsFlickable.revealFocusedControl)
                    }
                }

                Column {
                    id: controlsColumn
                    width: controlsFlickable.width
                    spacing: root.compact ? 10 : 16

                    Row {
                        width: parent.width
                        spacing: 10

                        Text {
                            width: parent.width - closeButton.width - 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: "Browse library"
                            font.family: Theme.fontFamily
                            font.pixelSize: Math.round(15 * Theme.textScale)
                            font.weight: Font.DemiBold
                            color: Theme.brightForeground
                        }

                        PillButton {
                            id: closeButton
                            label: "Close"
                            onClicked: root.close()
                        }
                    }

                    Text {
                        width: parent.width
                        text: (root.hasCameras
                               ? "Browse folders, dates, albums, tags, cameras, saved views, and review sets."
                               : "Browse folders, dates, albums, tags, saved views, and review sets.")
                              + " Choices combine, so a folder and a date narrow together."
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(11 * Theme.textScale)
                        color: Theme.mutedText
                    }

                    Column {
                        objectName: "browseGroupViews"
                        width: parent.width
                        spacing: 6

                        GroupTitle { text: "Views" }

                        Flow {
                            width: parent.width
                            spacing: 7

                            PillButton {
                                label: "Whole library"
                                active: Captures.folderFilter === "" && Captures.albumFilter === ""
                                        && Captures.tagFilter === "" && Captures.dateFrom === ""
                                        && Captures.dateTo === "" && Captures.modifiedAfter === ""
                                        && Captures.cameraFilter === "" && Captures.lensFilter === ""
                                        && Captures.minimumRating === 0
                                        && Captures.smartCollectionFilter === ""
                                        && !Captures.duplicatesOnly && !Captures.similarOnly
                                onClicked: root.showAll()
                            }
                            PillButton {
                                label: "Exact duplicates"
                                active: Captures.duplicatesOnly
                                onClicked: root.showDuplicates()
                            }
                            PillButton {
                                label: "Similar pictures"
                                active: Captures.similarOnly
                                onClicked: root.showSimilar()
                            }
                            PillButton {
                                label: "Save current view"
                                onClicked: {
                                    root.close()
                                    root.saveSmartCollectionRequested()
                                }
                            }
                        }

                        SimilarStrictnessPicker {
                            visible: Captures.similarOnly
                        }
                    }

                    Column {
                        objectName: "browseGroupRecent"
                        width: parent.width
                        spacing: 6

                        GroupTitle { text: "Recent" }

                        Flow {
                            width: parent.width
                            spacing: 7

                            PillButton { label: "Today"; onClicked: root.showRecent(1, false) }
                            PillButton { label: "This week"; onClicked: root.showRecent(7, false) }
                            PillButton { label: "New since last visit"; onClicked: root.showSinceLastVisit() }
                            PillButton { label: "Recently modified"; onClicked: root.showRecent(7, true) }
                        }
                    }

                    // A minimum rating narrows whatever else is chosen, the way the
                    // kind pills do, so picking one leaves the sheet open. The group
                    // only appears once something has been rated.
                    Column {
                        objectName: "browseGroupRating"
                        width: parent.width
                        spacing: 6
                        visible: Settings.ratedCount > 0 || Captures.minimumRating > 0

                        GroupTitle { text: "Rated at least" }

                        Flow {
                            width: parent.width
                            spacing: 7

                            Repeater {
                                model: 5

                                PillButton {
                                    required property int index
                                    label: "★".repeat(index + 1)
                                    accessibleName: (index + 1) + (index === 0 ? " star" : " stars")
                                    active: Captures.minimumRating === index + 1
                                    onClicked: Captures.minimumRating = active ? 0 : index + 1
                                }
                            }
                        }
                    }

                    Column {
                        objectName: "browseGroupSources"
                        width: parent.width
                        spacing: 6

                        GroupTitle { text: "Sources" }

                        Flow {
                            width: parent.width
                            spacing: 7

                            Repeater {
                                model: Library.automaticFolders

                                PillButton {
                                    required property var modelData
                                    visible: modelData.available
                                    label: modelData.label
                                    active: Captures.folderFilter === modelData.path
                                    onClicked: root.showFolder(modelData.path)
                                }
                            }

                            Repeater {
                                model: Settings.libraryFolders

                                PillButton {
                                    required property string modelData
                                    label: root.nameForPath(modelData)
                                    active: Captures.folderFilter === modelData
                                    onClicked: root.showFolder(modelData)
                                }
                            }

                            PillButton {
                                objectName: "browseAddFolder"
                                label: "+ Add folder"
                                onClicked: root.addFolder()
                            }
                        }

                        Text {
                            width: parent.width
                            visible: root.folderMessage !== ""
                            text: root.folderMessage
                            wrapMode: Text.WordWrap
                            font.family: Theme.fontFamily
                            font.pixelSize: Math.round(11 * Theme.textScale)
                            color: Theme.mutedText
                        }
                    }
                }
            }

            // Outside the scrolling controls so the section tabs stay in view
            // however small the window is.
            Column {
                id: facetGroup
                objectName: "browseGroupFacets"
                y: controlsFlickable.height + (controlsFlickable.height > 0 ? contentArea.spacing : 0)
                width: parent.width
                spacing: 6

                GroupTitle { text: "Browse by" }

                // One segmented control, like the kinds in the library
                // header. The counts go first when the row is short of
                // room, so the names never clip.
                Item {
                    id: facetHolder
                    width: parent.width
                    height: facetFrame.height
                    // A fixed set of segments, so a count that changes
                    // updates one label instead of rebuilding the row
                    // (and taking keyboard focus out of it).
                    readonly property var sections: [0, 1, 2, 3, 5, 4]
                    readonly property var labels: ["Folders", "Albums", "Dates", "Tags", "Cameras", "Smart"]
                    function count(index) {
                        switch (sections[index]) {
                        case 0: return Captures.folders.length
                        case 1: return Settings.albumNames.length
                        case 2: return Captures.dateBuckets.length
                        case 3: return Settings.tagNames.length
                        case 5: return Captures.cameras.length
                        default: return Settings.smartCollectionNames.length
                        }
                    }
                    // Only a library with photos from a real camera earns
                    // Cameras; a screenshot library never sees it.
                    function shown(index) {
                        return sections[index] !== 5 || root.hasCameras || root.section === 5
                    }
                    // Measured with the counts, off screen, so the choice
                    // cannot feed back on itself.
                    readonly property bool countsShown: countedFacets.implicitWidth <= width
                    // Where even the names do not fit, as with large text in
                    // a narrow window, the segments share the row and elide.
                    readonly property bool namesFit: namedFacets.implicitWidth <= width
                    readonly property real segmentLimit: {
                        let shownCount = 0
                        for (let i = 0; i < 6; ++i) if (shown(i)) ++shownCount
                        return namesFit ? Infinity : Math.floor(width / Math.max(1, shownCount))
                    }

                    Row {
                        id: namedFacets
                        visible: false
                        Repeater {
                            model: 6
                            PillButton {
                                required property int index
                                visible: facetHolder.shown(index)
                                segment: true
                                label: facetHolder.labels[index]
                            }
                        }
                    }

                    Row {
                        id: countedFacets
                        visible: false
                        Repeater {
                            model: 6
                            PillButton {
                                required property int index
                                visible: facetHolder.shown(index)
                                segment: true
                                label: facetHolder.labels[index]
                                badge: facetHolder.count(index)
                            }
                        }
                    }

                    Rectangle {
                        id: facetFrame
                        objectName: "browseFacetSegments"
                        width: Math.min(parent.width, facetSegments.implicitWidth)
                        height: Math.round(26 * Theme.controlScale)
                        radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3
                        color: root.shade(Theme.foreground, 0.04)
                        border.width: 1
                        border.color: root.shade(Theme.foreground, 0.12)

                        Row {
                            id: facetSegments
                            anchors.verticalCenter: parent.verticalCenter

                            Repeater {
                                model: 6

                                PillButton {
                                    required property int index
                                    readonly property int section: facetHolder.sections[index]
                                    readonly property int count: facetHolder.count(index)
                                    objectName: "browseFacet-" + section
                                    visible: facetHolder.shown(index)
                                    segment: true
                                    checkable: true
                                    maximumWidth: facetHolder.segmentLimit
                                    label: facetHolder.labels[index]
                                    badge: facetHolder.countsShown ? count : -1
                                    accessibleName: label + ", " + root.formatCount(count)
                                    active: root.section === section
                                    onClicked: {
                                        root.section = section
                                        folderSearch.forceActiveFocus()
                                    }
                                }
                            }
                        }
                    }
                }

                Flow {
                    width: parent.width
                    spacing: 7
                    objectName: "browseCollectionActions"
                    // From the section itself: the buttons inside are
                    // hidden while this row is, so their visibility
                    // cannot decide it.
                    visible: root.section === 1 || root.section === 3 || root.section === 4

                    PillButton {
                        id: newAlbum
                        objectName: "browseNewAlbum"
                        visible: root.section === 1
                        label: "+ New album"
                        onClicked: {
                            root.close()
                            root.createAlbumRequested()
                        }
                    }
                    PillButton {
                        id: newTag
                        objectName: "browseNewTag"
                        visible: root.section === 3
                        label: "+ New tag"
                        onClicked: { root.close(); root.createTagRequested() }
                    }
                    PillButton {
                        id: saveView
                        objectName: "browseSaveView"
                        visible: root.section === 4
                        label: "+ Save view"
                        onClicked: { root.close(); root.saveSmartCollectionRequested() }
                    }
                    PillButton {
                        id: renameChoice
                        objectName: "browseRenameChoice"
                        visible: (root.section === 1 || root.section === 3) && choices.currentIndex >= 0
                        label: "Rename selected"
                        toolTip: root.section === 3
                                 ? "Rename this tag and any tags nested under it."
                                 : "Rename this album. Its membership is kept."
                        onClicked: root.renameCurrentChoice()
                    }
                    PillButton {
                        id: deleteChoice
                        objectName: "browseDeleteChoice"
                        visible: (root.section === 1 || root.section === 3 || root.section === 4)
                                 && choices.currentIndex >= 0
                        label: "Delete selected"
                        toolTip: root.section === 3
                                 ? "Remove this tag and any tags nested under it. Keywords files carry "
                                   + "are hidden here; files are not changed. Ctrl+Z in the library puts it back."
                                 : "Remove this collection. Files are not deleted."
                        onClicked: root.deleteCurrentChoice()
                    }
                }
            }

            Rectangle {
                id: searchBox
                y: facetGroup.y + facetGroup.height + contentArea.spacing
                width: parent.width
                height: Math.round(34 * Theme.controlScale)
                radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3
                color: root.shade(Theme.foreground, 0.06)
                border.width: 1
                border.color: folderSearch.activeFocus
                              ? root.shade(Theme.accent, 0.65)
                              : root.shade(Theme.foreground, 0.16)

                TextInput {
                    id: folderSearch
                    objectName: "librarySearch"
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    verticalAlignment: TextInput.AlignVCenter
                    clip: true
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(12 * Theme.textScale)
                    color: Theme.foreground
                    selectionColor: root.shade(Theme.accent, 0.5)
                    selectedTextColor: Theme.brightForeground
                    onTextChanged: root.query = text.trim()
                    Keys.onEscapePressed: root.close()
                    Keys.onDownPressed: {
                        choices.currentIndex = root.firstMatchIndex()
                        choices.forceActiveFocus()
                    }
                    Keys.onReturnPressed: root.openChoice(root.firstMatchIndex())
                    Keys.onEnterPressed: root.openChoice(root.firstMatchIndex())
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    elide: Text.ElideRight
                    visible: folderSearch.text === ""
                    text: root.section === 0 ? "Find a folder"
                          : root.section === 1 ? "Find an album"
                          : root.section === 2 ? "Find a date"
                          : root.section === 3 ? "Find a tag"
                          : root.section === 5 ? "Find a camera or lens"
                                               : "Find a smart collection"
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(12 * Theme.textScale)
                    color: Theme.mutedText
                }
            }

            ListView {
                id: choices
                objectName: "libraryChoices"
                Accessible.role: Accessible.List
                Accessible.name: "Library choices"
                width: parent.width
                y: searchBox.y + searchBox.height + contentArea.spacing
                height: Math.max(0, parent.height - y)
                clip: true
                reuseItems: true
                boundsBehavior: Flickable.StopAtBounds
                model: root.filteredChoices
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                // A search that finds nothing, or a section with nothing in
                // it yet, says so rather than leaving a blank list.
                header: Text {
                    objectName: "libraryChoicesEmpty"
                    width: choices.width
                    height: visible ? Math.round(48 * Theme.controlScale) : 0
                    visible: choices.count === 0
                    text: root.query !== ""
                          ? (root.section === 0 ? "No matching folders"
                             : root.section === 1 ? "No matching albums"
                             : root.section === 2 ? "No matching dates"
                             : root.section === 3 ? "No matching tags"
                             : root.section === 5 ? "No matching cameras or lenses"
                                                  : "No matching smart collections")
                          : (root.section === 0 ? "No folders yet"
                             : root.section === 1 ? "No albums yet"
                             : root.section === 2 ? "No dates yet"
                             : root.section === 3 ? "No tags yet"
                             : root.section === 5 ? "No cameras yet"
                                                  : "No smart collections yet")
                    wrapMode: Text.WordWrap
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.family: Theme.fontFamily
                    font.pixelSize: Math.round(11 * Theme.textScale)
                    color: Theme.mutedText
                }

                delegate: Rectangle {
                    id: choiceRow
                    required property var modelData
                    required property int index
                    readonly property bool dateChoice: root.section === 2
                    readonly property bool cameraChoice: root.section === 5
                    readonly property bool objectChoice: dateChoice || cameraChoice
                    readonly property string value: objectChoice ? String(modelData.value)
                                                                      : String(modelData)
                    // Tags draw as a tree while the whole list shows; a search
                    // can hide a parent, so matches show their full path.
                    readonly property int tagDepth: root.section === 3 && root.query === ""
                                                    ? value.split("/").length - 1 : 0
                    readonly property string choiceLabel: objectChoice ? String(modelData.label)
                                                          : tagDepth > 0
                                                            ? value.split("/").pop() : value
                    readonly property bool selectedChoice:
                        root.section === 0 ? Captures.folderFilter === value
                        : root.section === 1 ? Captures.albumFilter === value
                        : root.section === 2 ? Captures.dateFrom === String(modelData.from)
                                             && Captures.dateTo === String(modelData.to)
                        : root.section === 3 ? Captures.tagFilter === value
                        : root.section === 5 ? (modelData.type === "lens"
                                                ? Captures.lensFilter === value
                                                : Captures.cameraFilter === value)
                                             : Captures.smartCollectionFilter === value
                    // Only keywords read from files name this tag, as the
                    // sidebar's file icon shows.
                    readonly property bool fromFile: root.section === 3 && Settings.tagFromFile(value)
                    readonly property int itemCount: root.section === 0
                                                     ? Captures.folderItemCount(value)
                                                     : root.section === 1
                                                     ? Settings.albumPaths(value).length
                                                     : objectChoice ? Number(modelData.count)
                                                     : root.section === 3
                                                     ? Settings.tagItemCount(value) : 0
                    Accessible.role: Accessible.ListItem
                    Accessible.name: objectChoice ? choiceLabel : value
                    Accessible.description: fromFile ? "From the files' keywords" : ""
                    Accessible.selectable: true
                    Accessible.selected: selectedChoice
                    Accessible.focused: ListView.isCurrentItem && choices.activeFocus
                    Accessible.onPressAction: root.openChoice(choiceRow.index)
                    // A day under its month, or a tag under its parent, with
                    // both lines indented together.
                    readonly property real indent: dateChoice && modelData.type === "day"
                                                   ? 18 : 18 * tagDepth
                    width: choices.width - 10
                    height: Math.round(48 * Theme.controlScale)
                    radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3
                    color: rowHover.hovered || ListView.isCurrentItem
                           ? root.shade(Theme.foreground, 0.08) : "transparent"

                    Column {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 2

                        Text {
                            objectName: "browseChoiceTitle"
                            width: parent.width
                            text: root.section === 0 ? root.nameForPath(choiceRow.value)
                                                     : choiceRow.choiceLabel
                            leftPadding: choiceRow.indent + (choiceRow.fromFile ? 16 : 0)

                            Icon {
                                objectName: "browseChoiceFileIcon"
                                visible: choiceRow.fromFile
                                x: choiceRow.indent
                                anchors.verticalCenter: parent.verticalCenter
                                name: "file"
                                size: 12
                                color: Theme.mutedText
                            }
                            elide: Text.ElideRight
                            font.family: Theme.fontFamily
                            font.pixelSize: Math.round(11 * Theme.textScale)
                            font.weight: choiceRow.selectedChoice ? Font.DemiBold : Font.Normal
                            color: choiceRow.selectedChoice ? Theme.accent : Theme.foreground
                        }

                        Text {
                            objectName: "browseChoiceDetail"
                            width: parent.width
                            leftPadding: choiceRow.indent
                            text: root.section === 0
                                  ? root.contextForPath(choiceRow.value) + "  ·  "
                                    + root.formatCount(choiceRow.itemCount)
                                    + (choiceRow.itemCount === 1 ? " item" : " items")
                                  : root.section === 4 ? "Dynamic saved view"
                                  : (choiceRow.cameraChoice
                                     ? (choiceRow.modelData.type === "lens" ? "Lens  ·  "
                                                                            : "Camera  ·  ")
                                     : "")
                                    + root.formatCount(choiceRow.itemCount)
                                    + (choiceRow.itemCount === 1 ? " item" : " items")
                            elide: Text.ElideMiddle
                            font.family: Theme.fontFamily
                            font.pixelSize: Math.round(11 * Theme.textScale)
                            color: Theme.mutedText
                        }
                    }

                    HoverHandler { id: rowHover }
                    ThemedToolTip {
                        requested: root.section === 0 && rowHover.hovered
                        text: choiceRow.value
                        delay: 500
                    }
                    TapHandler {
                        onTapped: root.openChoice(choiceRow.index)
                    }
                }

                Keys.onReturnPressed: root.openCurrentChoice()
                Keys.onEnterPressed: root.openCurrentChoice()
                Keys.onDownPressed: root.moveChoice(1)
                Keys.onUpPressed: root.moveChoice(-1)
                Keys.onEscapePressed: root.close()
            }
        }
    }

    FolderDialog {
        id: folderDialog
        title: "Add a folder to Omaroll"
        onAccepted: {
            root.folderMessage = Settings.addLibraryFolder(selectedFolder)
                                 ? "Folder added. Omaroll is scanning it now."
                                 : "That folder is already added, unavailable, or is your home folder."
        }
    }

    ConfirmSheet {
        id: deleteConfirm
        objectName: "browseDeleteConfirm"
        property string name: ""
        detail: "No file is changed; keywords read from files are hidden here. Ctrl+Z puts it all back."
        confirmLabel: "Delete"
        onAccepted: root.deleteCurrentChoice(deleteConfirm.name)
        onVisibleChanged: if (!visible && root.visible) choices.forceActiveFocus()
    }
}
