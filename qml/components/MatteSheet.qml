import QtQuick

// The matte picker: six finished backgrounds and the raw capture, composed from
// the image's own dominant hue.
//
// No editor in the flow. Choosing between finished results replaces tweaking
// one, which is the whole idea and the reason this is the only feature omaroll
// builds rather than delegates.
Item {
    id: root

    property string path: ""
    property string fileName: ""
    property bool retryCopy: false
    property string saveMessage: ""
    property int selected: 0
    property int aspect: 0
    property int paddingPercent: 7

    signal saved(string outputPath)

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    property bool animated: false
    // Set when the picture is too large for the previews to decode.
    property string previewProblem: ""

    function open() {
        if (Matte.busy) return
        animated = ImageEdit.isAnimated(root.path)
        previewProblem = ImageEdit.previewProblem(root.path)
        selected = 0
        retryCopy = false
        saveMessage = ""
        visible = true
        forceActiveFocus()
    }

    function close() { visible = false }
    function compositionChanged() {
        root.retryCopy = false
        root.saveMessage = ""
    }
    onSelectedChanged: root.compositionChanged()
    onAspectChanged: root.compositionChanged()
    onPaddingPercentChanged: root.compositionChanged()

    function save() {
        if (Matte.busy || preview.status !== Image.Ready) {
            return
        }
        if (root.retryCopy) Matte.retryCopy()
        else Matte.composeAndSave(root.path, root.selected, root.aspect, root.paddingPercent / 100.0)
    }

    Connections {
        target: Matte
        function onFinished(outputPath, saved, copied) {
            if (!root.visible) return
            if (copied) { root.close(); return }
            root.retryCopy = saved
            root.saveMessage = saved ? "Saved a copy. Clipboard failed; retry copying." : "Could not save. Try again."
        }
    }

    visible: false
    anchors.fill: parent
    focus: visible

    // Own wheel input for the whole modal so it cannot scroll the library
    // underneath, as Settings does.
    WheelHandler {
        target: null
        enabled: root.visible
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: function (event) { event.accepted = true }
    }

    readonly property var matteNames: Matte.matteNames()
    readonly property var aspectNames: Matte.aspectNames()

    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.68)
        // A MouseArea rather than a TapHandler: a TapHandler only takes a
        // passive grab, so a tap on a control inside the card also arrived
        // here and closed the sheet. Every button is accepted so a right
        // click cannot fall through to a tile behind the scrim.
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
        width: Math.min(1040, root.width - 60)
        height: Math.min(760, root.height - 60)
        radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 4
        color: root.shade(Theme.background, 0.97)
        border.width: 1
        border.color: root.shade(Theme.foreground, 0.20)

        // Clicks inside the card must not reach the scrim behind it.
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
        }

        // Header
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
                text: "Add background"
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
                text: Matte.busy ? "Saving…" : root.saveMessage !== "" ? root.saveMessage : root.animated ? "Animation: saves a still first frame" : root.fileName
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Theme.mutedText
            }
        }

        // Large preview of the current choice
        Rectangle {
            id: stage
            anchors.top: head.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: strip.top
            anchors.margins: 16
            color: root.shade(Theme.darkerBackground, 0.6)
            radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3

            Image {
                id: preview
                objectName: "mattePreview"
                anchors.fill: parent
                anchors.margins: 10
                fillMode: Image.PreserveAspectFit
                asynchronous: true
                smooth: true
                mipmap: true
                sourceSize: Qt.size(Math.round(stage.width * Screen.devicePixelRatio),
                                    Math.round(stage.height * Screen.devicePixelRatio))
                source: !root.visible || root.path === "" ? "" :
                        "image://matte/" + root.selected + "." + root.aspect + "."
                        + root.paddingPercent + encodeURIComponent(root.path)
                opacity: status === Image.Ready ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 160 } }
            }

            Text {
                anchors.centerIn: parent
                visible: preview.status !== Image.Ready
                text: preview.status === Image.Error
                      ? (root.previewProblem !== "" ? root.previewProblem : "Could not read this file")
                      : "Composing…"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(12 * Theme.textScale)
                color: preview.status === Image.Error ? Theme.red : Theme.mutedText
            }
        }

        // Contact strip of every matte
        ListView {
            id: strip
            enabled: !Matte.busy
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: controls.top
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            anchors.bottomMargin: 12
            // Room for the preview and, under it, a label that grows with text.
            readonly property int labelRoom: Math.round(18 * Theme.controlScale)
            height: 78 + labelRoom
            orientation: ListView.Horizontal
            spacing: 8
            clip: true

            model: root.matteNames

            delegate: Item {
                id: chip
                required property int index
                required property string modelData
                width: 128
                height: strip.height

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3
                    color: root.shade(Theme.darkerBackground, 0.5)
                    border.width: root.selected === chip.index ? 2 : 1
                    border.color: root.selected === chip.index
                                  ? Theme.accent
                                  : root.shade(Theme.foreground, chipHover.hovered ? 0.24 : 0.12)
                    clip: true

                    Behavior on border.color { ColorAnimation { duration: 130 } }

                    Image {
                        anchors.fill: parent
                        anchors.margins: 2
                        anchors.bottomMargin: strip.labelRoom
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        smooth: true
                        sourceSize: Qt.size(248, 150)
                        source: !root.visible || root.path === "" ? "" :
                                "image://matte/" + chip.index + "." + root.aspect + "."
                                + root.paddingPercent + encodeURIComponent(root.path)
                    }

                    Text {
                        anchors.bottom: parent.bottom
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottomMargin: 4
                        width: Math.min(implicitWidth, parent.width - 8)
                        elide: Text.ElideRight
                        text: chip.modelData
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(11 * Theme.textScale)
                        color: root.selected === chip.index ? Theme.accent : Theme.mutedText
                    }

                    HoverHandler { id: chipHover; cursorShape: Qt.PointingHandCursor }
                    TapHandler { onSingleTapped: root.selected = chip.index }
                }
            }
        }

        // Controls
        Item {
            id: controls
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            // On a narrow window the aspect and padding pills would run into
            // Cancel and Copy and save; drop them onto their own line instead.
            // Measured from the pills' own widths, so the wrapping below
            // cannot feed back into it.
            readonly property real shapeWidth: {
                let total = 0
                let shown = 0
                for (const child of shapeControls.children) {
                    const width = child.naturalWidth !== undefined ? child.naturalWidth : child.width
                    if (!child.visible || width <= 0) continue
                    total += width
                    ++shown
                }
                return total + shapeControls.spacing * Math.max(0, shown - 1)
            }
            readonly property bool stacked: width < shapeWidth + saveControls.implicitWidth + 64
            // Stacked, the pills can take more than a line with large text.
            height: stacked ? Math.max(Math.round(92 * Theme.controlScale),
                                       8 + shapeControls.height + 17 + saveControls.height + 15)
                            : Math.round(56 * Theme.controlScale)

            Flow {
                id: shapeControls
                enabled: !Matte.busy
                anchors.left: parent.left
                anchors.leftMargin: 20
                width: parent.width - 40
                anchors.top: parent.top
                anchors.topMargin: controls.stacked ? 8 : 15
                spacing: 6

                Repeater {
                    model: root.aspectNames

                    PillButton {
                        required property int index
                        required property string modelData
                        label: modelData
                        active: root.aspect === index
                        onClicked: root.aspect = index
                    }
                }

                Item { width: 10; height: 1 }

                PillButton {
                    label: "Padding " + root.paddingPercent + "%"
                    onClicked: {
                        // Cycles the three that matter rather than exposing a
                        // slider for a value nobody tunes precisely.
                        const stops = [0, 4, 7, 12, 18]
                        const next = stops.indexOf(root.paddingPercent) + 1
                        root.paddingPercent = stops[next % stops.length]
                    }
                }
            }

            Row {
                id: saveControls
                anchors.right: parent.right
                anchors.rightMargin: 20
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 15
                spacing: 8

                PillButton {
                    label: Matte.busy ? "Close" : "Cancel"
                    onClicked: root.close()
                }

                PillButton {
                    label: Matte.busy ? "Saving…" : root.retryCopy ? "Retry copy" : root.animated ? "Save first frame" : "Copy and save"
                    enabled: !Matte.busy && preview.status === Image.Ready
                    active: enabled
                    onClicked: root.save()
                }
            }
        }
    }

    Keys.onPressed: function (event) {
        if (event.key === Qt.Key_Escape) {
            root.close()
            event.accepted = true
        } else if (Matte.busy) {
            event.accepted = true
        } else if (event.key === Qt.Key_Left) {
            root.selected = (root.selected + root.matteNames.length - 1) % root.matteNames.length
            event.accepted = true
        } else if (event.key === Qt.Key_Right) {
            root.selected = (root.selected + 1) % root.matteNames.length
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            root.save()
            event.accepted = true
        } else if (event.key >= Qt.Key_1 && event.key <= Qt.Key_7) {
            root.selected = event.key - Qt.Key_1
            event.accepted = true
        }
    }
}
