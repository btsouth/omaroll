import QtQuick
import QtQuick.Controls.Basic

// Quick corrections: crop, rotate, flip and resize, saved as a copy.
//
// The preview comes from the edit image provider, so what is on screen is the
// exact frame the writer will produce, minus the crop. The crop is an overlay:
// dragging it never re-composes the picture, it only moves a rectangle whose
// fractions are handed to the writer. The original is never touched.
Item {
    id: root

    property string path: ""
    property string fileName: ""

    property int quarterTurns: 0
    property bool flipHorizontal: false
    property bool flipVertical: false
    // A fine straighten angle in degrees, applied before the crop.
    property real straighten: 0

    // Fractions of the rotated-and-flipped frame, so the crop means the same
    // thing at preview resolution and at full resolution.
    property real cropX: 0
    property real cropY: 0
    property real cropW: 1
    property real cropH: 1
    // Zero means a free crop; otherwise the width/height ratio the crop is
    // held to while it is dragged.
    property real cropAspect: 0
    property string cropAspectLabel: "Free"

    // Zero means "keep the corrected size".
    property int targetWidth: 0
    property int targetHeight: 0

    property size sourceSize: Qt.size(0, 0)
    property bool saving: false
    property int jobGeneration: -1
    property bool animated: false
    property string errorText: ""
    // Set when the picture is too large for the preview to decode.
    property string previewProblem: ""

    readonly property int workingWidth: quarterTurns % 2 === 0 ? sourceSize.width : sourceSize.height
    readonly property int workingHeight: quarterTurns % 2 === 0 ? sourceSize.height : sourceSize.width
    readonly property int croppedWidth: Math.max(1, Math.round(workingWidth * cropW))
    readonly property int croppedHeight: Math.max(1, Math.round(workingHeight * cropH))
    readonly property var previewSource: root.visible && root.path !== "" && !root.saving
        ? "image://edit/" + root.quarterTurns + "." + (root.flipHorizontal ? 1 : 0)
          + "." + (root.flipVertical ? 1 : 0) + "." + Math.round(root.straighten * 10)
          + encodeURIComponent(root.path)
        : ""

    signal saved(string outputPath)
    signal copied()

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    function open(filePath, name) {
        jobGeneration = ImageEdit.nextJobId()
        animated = ImageEdit.isAnimated(filePath)
        previewProblem = ImageEdit.previewProblem(filePath)
        path = filePath
        fileName = name
        quarterTurns = 0
        flipHorizontal = false
        flipVertical = false
        straighten = 0
        cropX = 0
        cropY = 0
        cropW = 1
        cropH = 1
        cropAspect = 0
        cropAspectLabel = "Free"
        targetWidth = 0
        targetHeight = 0
        errorText = ""
        saving = false
        sourceSize = ImageEdit.orientedSize(filePath)
        visible = true
        forceActiveFocus()
        Qt.callLater(function () {
            if (sourceSize.width <= 0 && preview.status === Image.Ready) {
                sourceSize = Qt.size(preview.implicitWidth, preview.implicitHeight)
            }
        })
    }

    function close() {
        jobGeneration = -1
        visible = false
    }

    function reset() {
        quarterTurns = 0
        flipHorizontal = false
        flipVertical = false
        straighten = 0
        cropX = 0
        cropY = 0
        cropW = 1
        cropH = 1
        cropAspect = 0
        cropAspectLabel = "Free"
        targetWidth = 0
        targetHeight = 0
        errorText = ""
    }

    // Sets the crop to the largest centred rectangle of a ratio. Zero is a
    // free crop, which snaps back to the whole frame.
    function resetCropToAspect(ratio, label) {
        cropAspect = ratio
        cropAspectLabel = label === undefined ? (ratio <= 0 ? "Free" : "") : label
        const pw = workingWidth
        const ph = workingHeight
        if (ratio <= 0) {
            cropX = 0
            cropY = 0
            cropW = 1
            cropH = 1
            return
        }
        if (pw <= 0 || ph <= 0) {
            return
        }
        let w = 1
        let h = w * pw / (ratio * ph)
        if (h > 1) {
            h = 1
            w = h * ratio * ph / pw
        }
        cropX = (1 - w) / 2
        cropY = (1 - h) / 2
        cropW = w
        cropH = h
    }

    function rotate(delta) {
        quarterTurns = ((quarterTurns + delta) % 4 + 4) % 4
        if (cropAspectLabel === "Original") {
            resetCropToAspect(workingWidth / workingHeight, "Original")
        } else if (cropAspect > 0) {
            resetCropToAspect(cropAspect, cropAspectLabel)
        }
        errorText = ""
    }

    function setScale(percent) {
        if (percent <= 0) {
            targetWidth = 0
            targetHeight = 0
            return
        }
        targetWidth = Math.max(1, Math.round(croppedWidth * percent / 100))
        targetHeight = Math.max(1, Math.round(croppedHeight * percent / 100))
    }

    function save() {
        if (preview.status !== Image.Ready || saving || ImageEdit.busy) {
            return
        }
        saving = true
        errorText = ""
        ImageEdit.saveCopy(root.path, root.quarterTurns, root.flipHorizontal, root.flipVertical,
                           root.straighten, root.cropX, root.cropY, root.cropW, root.cropH,
                           root.targetWidth, root.targetHeight, root.jobGeneration)
    }

    function copyRegion() {
        if (preview.status !== Image.Ready || saving || ImageEdit.busy) {
            return
        }
        saving = true
        errorText = ""
        ImageEdit.copyRegion(root.path, root.quarterTurns, root.flipHorizontal,
                             root.flipVertical, root.straighten, root.cropX, root.cropY,
                             root.cropW, root.cropH, root.jobGeneration)
    }

    visible: false
    anchors.fill: parent
    focus: visible

    Connections {
        target: ImageEdit
        function onSaved(outputPath, jobId) {
            if (jobId !== root.jobGeneration || !root.visible) return
            root.saving = false
            root.saved(outputPath)
            root.close()
        }
        function onCopied(jobId) {
            if (jobId !== root.jobGeneration || !root.visible) return
            root.saving = false
            root.copied()
        }
        function onFailed(message, jobId) {
            if (jobId !== root.jobGeneration || !root.visible) return
            root.saving = false
            root.errorText = message
        }
    }

    // Moving the slider breaks its own value binding, so keep it in step when
    // the angle changes another way, such as Reset.
    Connections {
        target: root
        function onStraightenChanged() { straightenSlider.value = root.straighten }
    }

    WheelHandler {
        target: null
        enabled: root.visible
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: function (event) { event.accepted = true }
    }

    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.68)
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
            onClicked: function (mouse) {
                if (mouse.button === Qt.LeftButton && !root.saving) {
                    root.close()
                }
            }
        }
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(1080, root.width - 40)
        height: Math.min(820, root.height - 40)
        radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 4
        color: root.shade(Theme.background, 0.97)
        border.width: 1
        border.color: root.shade(Theme.foreground, 0.20)

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
        }

        Item {
            id: head
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: Math.round(54 * Theme.controlScale)

            Text {
                id: title
                anchors.left: parent.left
                anchors.leftMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width - 40)
                elide: Text.ElideRight
                text: "Crop, rotate, resize"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(15 * Theme.textScale)
                font.weight: Font.DemiBold
                color: Theme.brightForeground
            }

            Text {
                anchors.left: title.right
                anchors.leftMargin: 16
                anchors.right: parent.right
                anchors.rightMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideMiddle
                text: root.fileName
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Theme.mutedText
            }
        }

        Rectangle {
            id: stage
            anchors.top: head.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: controls.top
            anchors.margins: 16
            color: root.shade(Theme.darkerBackground, 0.6)
            radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3
            clip: true

            Image {
                id: preview
                objectName: "correctionPreview"
                anchors.fill: parent
                anchors.margins: 12
                fillMode: Image.PreserveAspectFit
                asynchronous: true
                smooth: true
                mipmap: true
                cache: false
                sourceSize: Qt.size(Math.max(320, Math.round(width * Screen.devicePixelRatio)),
                                    Math.max(320, Math.round(height * Screen.devicePixelRatio)))
                source: root.previewSource
                opacity: status === Image.Ready ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 140 } }
                onStatusChanged: {
                    if (status === Image.Ready && root.sourceSize.width <= 0) {
                        root.sourceSize = Qt.size(implicitWidth, implicitHeight)
                    }
                }
            }

            Text {
                anchors.centerIn: parent
                visible: preview.status !== Image.Ready && !root.saving
                text: preview.status === Image.Error
                      ? (root.previewProblem !== "" ? root.previewProblem : "Could not read this file")
                      : (root.saving ? "Saving…" : "Loading…")
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(12 * Theme.textScale)
                color: preview.status === Image.Error ? Theme.red : Theme.mutedText
            }

            // The crop overlay. Its coordinates are in the preview's content
            // rectangle; the fractions are what the writer receives.
            Item {
                id: cropLayer
                anchors.fill: preview
                visible: preview.status === Image.Ready && !root.saving

                readonly property real contentX: (width - preview.paintedWidth) / 2
                readonly property real contentY: (height - preview.paintedHeight) / 2
                readonly property real cropLeft: contentX + root.cropX * preview.paintedWidth
                readonly property real cropTop: contentY + root.cropY * preview.paintedHeight
                readonly property real cropRight: cropLeft + root.cropW * preview.paintedWidth
                readonly property real cropBottom: cropTop + root.cropH * preview.paintedHeight

                function setCropPixels(left, top, right, bottom) {
                    const px = preview.paintedWidth
                    const py = preview.paintedHeight
                    if (px <= 0 || py <= 0) {
                        return
                    }
                    const cx = contentX
                    const cy = contentY
                    const minSize = Math.max(16, Math.min(px, py) * 0.05)
                    left = Math.max(cx, Math.min(left, right - minSize))
                    top = Math.max(cy, Math.min(top, bottom - minSize))
                    right = Math.min(cx + px, Math.max(right, left + minSize))
                    bottom = Math.min(cy + py, Math.max(bottom, top + minSize))
                    root.cropX = (left - cx) / px
                    root.cropY = (top - cy) / py
                    root.cropW = (right - left) / px
                    root.cropH = (bottom - top) / py
                    // Hold a chosen aspect: derive the height from the width,
                    // then shrink to stay inside the frame.
                    if (root.cropAspect > 0) {
                        let w = root.cropW
                        let h = w * px / (root.cropAspect * py)
                        if (root.cropY + h > 1) {
                            h = 1 - root.cropY
                            w = h * root.cropAspect * py / px
                        }
                        if (root.cropX + w > 1) {
                            w = 1 - root.cropX
                            h = w * px / (root.cropAspect * py)
                        }
                        root.cropW = w
                        root.cropH = h
                    }
                }

                // Dim everything outside the crop.
                Rectangle {
                    x: cropLayer.contentX
                    y: cropLayer.contentY
                    width: preview.paintedWidth
                    height: Math.max(0, cropLayer.cropTop - cropLayer.contentY)
                    color: Qt.rgba(0, 0, 0, 0.5)
                }
                Rectangle {
                    x: cropLayer.contentX
                    y: cropLayer.cropBottom
                    width: preview.paintedWidth
                    height: Math.max(0, cropLayer.contentY + preview.paintedHeight - cropLayer.cropBottom)
                    color: Qt.rgba(0, 0, 0, 0.5)
                }
                Rectangle {
                    x: cropLayer.contentX
                    y: cropLayer.cropTop
                    width: Math.max(0, cropLayer.cropLeft - cropLayer.contentX)
                    height: Math.max(0, cropLayer.cropBottom - cropLayer.cropTop)
                    color: Qt.rgba(0, 0, 0, 0.5)
                }
                Rectangle {
                    x: cropLayer.cropRight
                    y: cropLayer.cropTop
                    width: Math.max(0, cropLayer.contentX + preview.paintedWidth - cropLayer.cropRight)
                    height: Math.max(0, cropLayer.cropBottom - cropLayer.cropTop)
                    color: Qt.rgba(0, 0, 0, 0.5)
                }

                // The crop frame, draggable as a whole.
                Rectangle {
                    id: cropFrame
                    objectName: "cropFrame"
                    x: cropLayer.cropLeft
                    y: cropLayer.cropTop
                    width: Math.max(1, cropLayer.cropRight - cropLayer.cropLeft)
                    height: Math.max(1, cropLayer.cropBottom - cropLayer.cropTop)
                    color: "transparent"
                    border.width: 1
                    border.color: Theme.accent

                    HoverHandler { cursorShape: Qt.SizeAllCursor }
                    DragHandler {
                        target: null
                        property real startLeft: 0
                        property real startTop: 0
                        property real startW: 1
                        property real startH: 1
                        onActiveChanged: {
                            if (active) {
                                startLeft = cropLayer.cropLeft
                                startTop = cropLayer.cropTop
                                startW = cropLayer.cropRight - cropLayer.cropLeft
                                startH = cropLayer.cropBottom - cropLayer.cropTop
                            }
                        }
                        onTranslationChanged: cropLayer.setCropPixels(
                            startLeft + translation.x, startTop + translation.y,
                            startLeft + startW + translation.x, startTop + startH + translation.y)
                    }
                }

                // Corner handles. Each remembers the edges when the drag began
                // and applies the whole translation to those, so the frame does
                // not accumulate movement as it follows the pointer.
                Rectangle {
                    x: cropLayer.cropLeft - width / 2
                    y: cropLayer.cropTop - height / 2
                    width: 18
                    height: 18
                    radius: 3
                    color: Theme.accent
                    DragHandler {
                        target: null
                        property real sl: 0
                        property real st: 0
                        onActiveChanged: if (active) { sl = cropLayer.cropLeft; st = cropLayer.cropTop }
                        onTranslationChanged: cropLayer.setCropPixels(
                            sl + translation.x, st + translation.y,
                            cropLayer.cropRight, cropLayer.cropBottom)
                    }
                }
                Rectangle {
                    x: cropLayer.cropRight - width / 2
                    y: cropLayer.cropTop - height / 2
                    width: 18
                    height: 18
                    radius: 3
                    color: Theme.accent
                    DragHandler {
                        target: null
                        property real st: 0
                        property real sr: 0
                        onActiveChanged: if (active) { sr = cropLayer.cropRight; st = cropLayer.cropTop }
                        onTranslationChanged: cropLayer.setCropPixels(
                            cropLayer.cropLeft, st + translation.y,
                            sr + translation.x, cropLayer.cropBottom)
                    }
                }
                Rectangle {
                    x: cropLayer.cropLeft - width / 2
                    y: cropLayer.cropBottom - height / 2
                    width: 18
                    height: 18
                    radius: 3
                    color: Theme.accent
                    DragHandler {
                        target: null
                        property real sl: 0
                        property real sb: 0
                        onActiveChanged: if (active) { sl = cropLayer.cropLeft; sb = cropLayer.cropBottom }
                        onTranslationChanged: cropLayer.setCropPixels(
                            sl + translation.x, cropLayer.cropTop,
                            cropLayer.cropRight, sb + translation.y)
                    }
                }
                Rectangle {
                    x: cropLayer.cropRight - width / 2
                    y: cropLayer.cropBottom - height / 2
                    width: 18
                    height: 18
                    radius: 3
                    color: Theme.accent
                    DragHandler {
                        target: null
                        property real sr: 0
                        property real sb: 0
                        onActiveChanged: if (active) { sr = cropLayer.cropRight; sb = cropLayer.cropBottom }
                        onTranslationChanged: cropLayer.setCropPixels(
                            cropLayer.cropLeft, cropLayer.cropTop,
                            sr + translation.x, sb + translation.y)
                    }
                }
            }
        }

        // One flow for every control. With room, a zero-height break starts
        // each job on its own labelled line, the result ends the Crop line and
        // the actions end the Resize line. The smallest windows drop the
        // labels and breaks, so the groups pack onto shared lines with a rule
        // between them and the preview keeps its height; the result and the
        // actions then take a line of their own.
        Item {
            id: controls
            objectName: "correctionControls"
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            anchors.bottomMargin: 12
            height: flow.height + (wide ? 0 : footerGap + Math.round(26 * Theme.controlScale))

            // Room for the result beside the ratios and the actions beside
            // the resize controls, measured in the theme's font: a wider
            // face needs more room than any fixed width would allow.
            readonly property bool wide: width >= Math.max(cropLineWidth, resizeLineWidth)
            readonly property real ratiosWidth: {
                let total = 0
                for (let i = 0; i < ratioPresets.count; ++i) {
                    const preset = ratioPresets.itemAt(i)
                    if (preset) {
                        total += preset.implicitWidth + flow.spacing
                    }
                }
                return total
            }
            readonly property real cropLineWidth: labelWidth + flow.spacing + ratiosWidth
                                                  + Math.min(Math.ceil(resultMetrics.advanceWidth),
                                                             width * 0.4) + 10
            readonly property real resizeLineWidth: labelWidth + flow.spacing
                                                    + originalSize.implicitWidth + flow.spacing
                                                    + scale75.implicitWidth + flow.spacing
                                                    + scale50.implicitWidth + flow.spacing
                                                    + scale25.implicitWidth + flow.spacing
                                                    + sizeFields.implicitWidth + flow.spacing
                                                    + actions.implicitWidth + 10
            readonly property bool compact: width < 720
            readonly property int labelWidth: Math.round(64 * Theme.controlScale)
            // The same gap a break leaves between two groups.
            readonly property int footerGap: 2 * flow.spacing + 1

            component GroupLabel: Text {
                visible: !controls.compact
                width: controls.labelWidth
                height: Math.round(26 * Theme.controlScale)
                verticalAlignment: Text.AlignVCenter
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Theme.mutedText
            }
            // A positioner skips an item with no height, so a break is 1 px.
            component LineBreak: Item {
                visible: !controls.compact
                width: flow.width
                height: 1
            }
            // Drawn only between groups on one line: a rule the next group
            // wrapped away from, or one that opens a line, stays blank.
            component GroupRule: Item {
                property Item next
                visible: controls.compact
                width: 9
                height: Math.round(26 * Theme.controlScale)
                opacity: x > 0 && next && x + width + flow.spacing + next.width <= flow.width
                         ? 1 : 0
                Rectangle {
                    anchors.centerIn: parent
                    width: 1
                    height: 18
                    color: root.shade(Theme.foreground, 0.2)
                }
            }

            Flow {
                id: flow
                width: parent.width
                spacing: 6

                GroupLabel {
                    id: cropLabel
                    text: "Crop"
                }

                // Ratio zero is a free crop. Original is worked out when
                // clicked, because a quarter turn swaps the frame's sides.
                Repeater {
                    id: ratioPresets
                    model: [
                        { label: "Free", ratio: 0 },
                        { label: "Original", ratio: -1 },
                        { label: "1:1", ratio: 1 },
                        { label: "4:3", ratio: 4 / 3 },
                        { label: "3:4", ratio: 3 / 4 },
                        { label: "3:2", ratio: 3 / 2 },
                        { label: "2:3", ratio: 2 / 3 },
                        { label: "16:9", ratio: 16 / 9 },
                        { label: "9:16", ratio: 9 / 16 }
                    ]

                    PillButton {
                        required property var modelData
                        label: modelData.label
                        active: root.cropAspectLabel === modelData.label
                        onClicked: root.resetCropToAspect(
                                       modelData.ratio >= 0
                                       ? modelData.ratio
                                       : (root.workingHeight > 0
                                          ? root.workingWidth / root.workingHeight : 0),
                                       modelData.label)
                    }
                }

                // Keeps the end of the Crop line clear for the result.
                Item {
                    visible: controls.wide
                    width: result.width + 10
                    height: Math.round(26 * Theme.controlScale)
                }

                LineBreak {}
                GroupRule { next: rotateLeft }

                GroupLabel {
                    text: "Rotate"
                }
                // Narrow: the toolbars' rotate icons, which read at this size
                // where the arrow characters did not.
                PillButton {
                    id: rotateLeft
                    objectName: "correctionRotateLeft"
                    label: "Rotate left"
                    icon: controls.compact ? "rotate-left" : ""
                    toolTip: "Rotate left"
                    onClicked: root.rotate(-1)
                }
                PillButton {
                    objectName: "correctionRotateRight"
                    label: "Rotate right"
                    icon: controls.compact ? "rotate-right" : ""
                    toolTip: "Rotate right"
                    onClicked: root.rotate(1)
                }
                PillButton {
                    label: "Flip H"
                    active: root.flipHorizontal
                    onClicked: root.flipHorizontal = !root.flipHorizontal
                }
                PillButton {
                    label: "Flip V"
                    active: root.flipVertical
                    onClicked: root.flipVertical = !root.flipVertical
                }

                Row {
                    height: Math.round(26 * Theme.controlScale)
                    spacing: 6
                    leftPadding: controls.compact ? 0 : 12
                    Text {
                        visible: !controls.compact
                        anchors.verticalCenter: parent.verticalCenter
                        text: "Straighten"
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(11 * Theme.textScale)
                        color: Theme.mutedText
                    }
                    Slider {
                        id: straightenSlider
                        objectName: "straightenSlider"
                        width: controls.compact ? 100 : 130
                        // The row's height, not the style's taller default,
                        // so a wrapped line cannot reach the buttons above it.
                        height: Math.round(26 * Theme.controlScale)
                        anchors.verticalCenter: parent.verticalCenter
                        from: -15
                        to: 15
                        stepSize: 0.5
                        value: root.straighten
                        onMoved: root.straighten = value
                        // Themed like the viewer's seek bar; the fill runs
                        // from level to the angle.
                        background: Rectangle {
                            objectName: "straightenTrack"
                            x: straightenSlider.leftPadding
                            y: straightenSlider.topPadding + straightenSlider.availableHeight / 2 - height / 2
                            width: straightenSlider.availableWidth
                            height: straightenSlider.hovered || straightenSlider.pressed ? 5 : 3
                            radius: height / 2
                            color: root.shade(Theme.foreground, 0.16)

                            Rectangle {
                                objectName: "straightenFill"
                                readonly property real centre: parent.width / 2
                                readonly property real at: straightenSlider.visualPosition * parent.width
                                x: Math.min(centre, at)
                                width: Math.abs(at - centre)
                                height: parent.height
                                radius: parent.radius
                                color: Theme.accent
                            }
                        }
                        handle: Rectangle {
                            x: straightenSlider.leftPadding + straightenSlider.visualPosition
                               * (straightenSlider.availableWidth - width)
                            y: straightenSlider.topPadding + straightenSlider.availableHeight / 2 - height / 2
                            width: 12
                            height: 12
                            radius: 6
                            color: Theme.background
                            border.width: 2
                            border.color: Theme.accent
                            Rectangle {
                                visible: straightenSlider.visualFocus
                                anchors.centerIn: parent
                                width: parent.width + 6
                                height: width
                                radius: width / 2
                                color: "transparent"
                                border.width: 2
                                border.color: Theme.accent
                            }
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.round(36 * Theme.controlScale)
                        text: root.straighten.toFixed(1) + "°"
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(11 * Theme.textScale)
                        color: Theme.foreground
                    }
                }

                LineBreak {}
                GroupRule { next: originalSize }

                GroupLabel {
                    id: resizeLabel
                    text: "Resize"
                }
                PillButton {
                    id: originalSize
                    label: controls.compact ? "100%" : "Original size"
                    toolTip: "Original size"
                    active: root.targetWidth === 0 && root.targetHeight === 0
                    onClicked: root.setScale(0)
                }
                PillButton {
                    id: scale75
                    label: "75%"
                    onClicked: root.setScale(75)
                }
                PillButton {
                    id: scale50
                    label: "50%"
                    onClicked: root.setScale(50)
                }
                PillButton {
                    id: scale25
                    label: "25%"
                    onClicked: root.setScale(25)
                }

                Row {
                    id: sizeFields
                    spacing: 6
                    leftPadding: controls.compact ? 0 : 12
                    TextField {
                        id: widthField
                        objectName: "correctionWidth"
                        width: Math.round((controls.compact ? 64 : 92) * Theme.controlScale)
                        height: Math.round(26 * Theme.controlScale)
                        topPadding: 0
                        bottomPadding: 0
                        verticalAlignment: TextInput.AlignVCenter
                        placeholderText: "W"
                        text: root.targetWidth > 0 ? String(root.targetWidth) : ""
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(12 * Theme.textScale)
                        color: Theme.brightForeground
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; top: 40000 }
                        background: Rectangle {
                            color: root.shade(Theme.darkerBackground, 0.6)
                            radius: Theme.cornerRadius > 0 ? Math.min(4, Theme.cornerRadius) : 3
                            border.width: 1
                            border.color: root.shade(Theme.foreground, 0.2)
                        }
                        onEditingFinished: root.targetWidth = text === "" ? 0 : parseInt(text)
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "×"
                        color: Theme.mutedText
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(12 * Theme.textScale)
                    }
                    TextField {
                        id: heightField
                        objectName: "correctionHeight"
                        width: Math.round((controls.compact ? 64 : 92) * Theme.controlScale)
                        height: Math.round(26 * Theme.controlScale)
                        topPadding: 0
                        bottomPadding: 0
                        verticalAlignment: TextInput.AlignVCenter
                        placeholderText: "H"
                        text: root.targetHeight > 0 ? String(root.targetHeight) : ""
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(12 * Theme.textScale)
                        color: Theme.brightForeground
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; top: 40000 }
                        background: Rectangle {
                            color: root.shade(Theme.darkerBackground, 0.6)
                            radius: Theme.cornerRadius > 0 ? Math.min(4, Theme.cornerRadius) : 3
                            border.width: 1
                            border.color: root.shade(Theme.foreground, 0.2)
                        }
                        onEditingFinished: root.targetHeight = text === "" ? 0 : parseInt(text)
                    }
                }

                // Keeps the end of the Resize line clear for the actions.
                Item {
                    visible: controls.wide
                    width: actions.width + 10
                    height: Math.round(26 * Theme.controlScale)
                }
            }

            Text {
                id: result
                objectName: "correctionResult"
                x: controls.wide ? controls.width - width : 0
                y: (controls.wide ? cropLabel.y : actions.y) + (Math.round(26 * Theme.controlScale) - height) / 2
                // Capped when wide, so a long error elides rather than
                // squeezing the ratios off their line.
                width: controls.wide ? Math.min(Math.ceil(resultMetrics.advanceWidth),
                                                controls.width * 0.4)
                                     : controls.width - actions.width - 12
                elide: Text.ElideRight
                text: {
                    if (root.errorText !== "") {
                        return root.errorText
                    }
                    const base = root.croppedWidth + " × " + root.croppedHeight
                    if (root.targetWidth > 0 && root.targetHeight > 0) {
                        // The writer keeps the aspect ratio, so this is a
                        // bounding box, not the saved size.
                        return "Fit within " + root.targetWidth + " × " + root.targetHeight
                               + "  ·  source " + base
                    }
                    if (root.targetWidth > 0 || root.targetHeight > 0) {
                        return "Output " + (root.targetWidth > 0 ? root.targetWidth : "auto")
                               + " × " + (root.targetHeight > 0 ? root.targetHeight : "auto")
                               + "  ·  source " + base
                    }
                    return "Output " + base
                }
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: root.errorText !== "" ? Theme.red : Theme.mutedText

                // Measured apart from the Text, whose own implicit width
                // follows its width once it elides.
                TextMetrics {
                    id: resultMetrics
                    font: result.font
                    text: result.text
                }
            }

            Row {
                id: actions
                objectName: "correctionActions"
                x: controls.width - width
                y: controls.wide ? resizeLabel.y : flow.height + controls.footerGap
                spacing: 8
                // Where the words do not fit across the sheet, as with large
                // text in a narrow window, the buttons share it and elide.
                readonly property var pills: [resetButton, cancelButton, copyRegionButton, saveButton]
                readonly property real limit: {
                    let natural = 4 + spacing * 4
                    for (const pill of pills) natural += pill.naturalWidth
                    return natural <= controls.width ? Infinity
                           : Math.floor((controls.width - 4 - spacing * 4) / pills.length)
                }

                PillButton {
                    id: resetButton
                    maximumWidth: actions.limit
                    label: "Reset"
                    onClicked: root.reset()
                }

                Item { width: 4; height: 1 }

                PillButton {
                    id: cancelButton
                    maximumWidth: actions.limit
                    label: root.saving ? "Close" : "Cancel"
                    toolTip: root.saving ? "Saving continues after closing" : ""
                    onClicked: root.close()
                }
                PillButton {
                    id: copyRegionButton
                    maximumWidth: actions.limit
                    objectName: "correctionCopyRegion"
                    label: controls.compact ? "Copy" : "Copy region"
                    toolTip: "Copy the cropped region to the clipboard"
                    active: !root.saving && !ImageEdit.busy && preview.status === Image.Ready
                    onClicked: root.copyRegion()
                }
                PillButton {
                    id: saveButton
                    maximumWidth: actions.limit
                    objectName: "correctionSave"
                    label: root.saving ? "Saving…" : root.animated ? "Save first frame" : controls.compact ? "Save" : "Save a copy"
                    toolTip: root.animated ? "Animation is saved as a still first frame" : "Save a corrected copy beside the original"
                    active: !root.saving && !ImageEdit.busy && preview.status === Image.Ready
                    onClicked: root.save()
                }
            }
        }
    }

    Keys.onPressed: function (event) {
        if (event.key === Qt.Key_Escape) {
            if (!root.saving) {
                root.close()
            }
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            root.save()
            event.accepted = true
        } else if (event.key === Qt.Key_R) {
            root.rotate(event.modifiers & Qt.ShiftModifier ? -1 : 1)
            event.accepted = true
        } else if (event.key === Qt.Key_H) {
            root.flipHorizontal = !root.flipHorizontal
            event.accepted = true
        } else if (event.key === Qt.Key_V) {
            root.flipVertical = !root.flipVertical
            event.accepted = true
        }
    }
}
