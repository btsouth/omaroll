import QtQuick

Item {
    id: root

    property string path: ""
    property var capturedTarget: ({})
    property string renamedMediaPath: ""
    property string suffix: ""
    property string errorMessage: ""
    // An .xmp sidecar beside the file takes the new name with it.
    property bool hasSidecar: false
    signal renamed(string oldPath, string newPath, string fileName)

    function open(filePath, fileName, mediaPath) {
        capturedTarget = Actions.captureFileAction(filePath, mediaPath === undefined ? "" : mediaPath)
        if (capturedTarget.path === undefined) return
        path = filePath
        hasSidecar = Actions.sidecarCount(filePath) > 0
        const dot = fileName.lastIndexOf(".")
        suffix = dot >= 0 ? fileName.substring(dot) : ""
        nameInput.text = dot >= 0 ? fileName.substring(0, dot) : fileName
        errorMessage = ""
        visible = true
        nameInput.forceActiveFocus()
        nameInput.selectAll()
    }

    function close() { visible = false }

    function save() {
        const oldPath = path
        const result = Actions.renameCapturedFile(capturedTarget, nameInput.text)
        if (!result.ok) {
            errorMessage = result.error
            return
        }
        renamedMediaPath = result.mediaPath
        root.close()
        root.renamed(oldPath, result.path, result.fileName)
    }

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    visible: false
    anchors.fill: parent
    focus: visible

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
        width: Math.min(440 * Theme.controlScale, root.width - 60)
        objectName: "renamePanel"
        // Sized to what it holds, so the space under the buttons matches
        // the space over the title, with or without a message.
        height: form.implicitHeight + 2 * form.anchors.margins
        radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 4
        color: root.shade(Theme.background, 0.98)
        border.width: 1
        border.color: root.shade(Theme.foreground, 0.20)

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
        }

        Column {
            id: form
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 22
            spacing: 12

            Text {
                text: root.hasSidecar ? "Rename file and its sidecar" : "Rename file"
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(15 * Theme.textScale)
                font.weight: Font.DemiBold
                color: Theme.brightForeground
            }

            Rectangle {
                width: parent.width
                height: Math.round(34 * Theme.controlScale)
                radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3
                color: root.shade(Theme.foreground, 0.06)
                border.width: 1
                border.color: nameInput.activeFocus
                              ? root.shade(Theme.accent, 0.65)
                              : root.shade(Theme.foreground, 0.16)

                Row {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10

                    TextInput {
                        id: nameInput
                        objectName: "renameInput"
                        width: parent.width - extension.width
                        height: parent.height
                        verticalAlignment: TextInput.AlignVCenter
                        clip: true
                        maximumLength: 220
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(12 * Theme.textScale)
                        color: Theme.foreground
                        selectionColor: root.shade(Theme.accent, 0.5)
                        selectedTextColor: Theme.brightForeground
                        onTextChanged: root.errorMessage = ""
                        Keys.onReturnPressed: root.save()
                        Keys.onEnterPressed: root.save()
                    }

                    Text {
                        id: extension
                        anchors.verticalCenter: parent.verticalCenter
                        // A long suffix at large text leaves the name half the field.
                        width: Math.min(implicitWidth, parent.width / 2)
                        elide: Text.ElideLeft
                        text: root.suffix
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.round(12 * Theme.textScale)
                        color: Theme.mutedText
                    }
                }
            }

            Text {
                objectName: "renamePanelMessage"
                width: parent.width
                visible: text !== ""
                text: root.errorMessage
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                color: Theme.red
            }

            Row {
                anchors.right: parent.right
                spacing: 8

                PillButton {
                    id: cancelButton
                    label: "Cancel"
                    onClicked: root.close()
                }
                PillButton {
                    id: renameButton
                    label: "Rename"
                    active: true
                    onClicked: root.save()
                }
            }
        }
    }

    Keys.onPressed: function (event) {
        if (event.key === Qt.Key_Escape) {
            root.close()
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            root.save()
            event.accepted = true
        }
    }
}
