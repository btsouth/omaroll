import QtQuick
import QtQuick.Controls.Basic

// One icon on a quiet button. The viewer's controls sit over the picture, so
// they read as glass rather than as a toolbar. Raised buttons carry their own
// backing for the places with no scrim behind them.
//
// A MouseArea rather than a TapHandler: it accepts the press, so a click here
// never also reaches the stage underneath, where a tap plays or pauses.
Item {
    id: root

    property string icon: ""
    // A few controls read better as a word than as a glyph: "1:1", "Fit".
    property string label: ""
    property string toolTip: ""
    property string shortcut: ""
    property bool active: false
    // A toggle, on while |active|, as assistive technology is told.
    property bool checkable: false
    property bool raised: false
    // Over a picture or video: dark in every theme (see Osd).
    property bool osd: false
    readonly property color textColour: root.osd ? Osd.foreground : Theme.foreground
    readonly property color brightColour: root.osd ? Osd.brightForeground : Theme.brightForeground
    readonly property color accentColour: root.osd ? Osd.accent : Theme.accent
    property real iconSize: 18
    readonly property bool hovered: mouse.containsMouse
    // The tip's words; its key is drawn beside them as a key. A worded
    // button with a key and no tip of its own is named by its word, as a
    // PillButton is, so the key still shows.
    readonly property string resolvedToolTip: root.toolTip !== "" ? root.toolTip
                                              : root.shortcut !== "" ? root.label : ""

    signal clicked()

    implicitWidth: root.label !== "" ? Math.max(34, labelMetrics.advanceWidth + 18) : 34
    implicitHeight: 34
    activeFocusOnTab: true
    opacity: root.enabled ? 1 : 0.42
    Accessible.role: Accessible.Button
    Accessible.checkable: root.checkable
    Accessible.checked: root.checkable && root.active
    Accessible.name: root.toolTip
    Accessible.description: root.shortcut !== "" ? "Shortcut " + root.shortcut : ""
    Accessible.onPressAction: if (root.enabled) root.clicked()

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    TextMetrics {
        id: labelMetrics
        text: root.label
        font.family: Theme.fontFamily
        font.pixelSize: Math.round(12 * Theme.textScale)
        font.weight: Font.DemiBold
    }

    Rectangle {
        anchors.fill: parent
        radius: Math.min(height / 2, Theme.cornerRadius > 0 ? Theme.cornerRadius : 3)
        color: root.active ? root.shade(root.accentColour, root.osd ? 0.34 : 0.30)
               : root.raised ? (root.osd ? root.shade(Osd.panel, root.hovered ? 0.96 : 0.84)
                                         : root.shade(Theme.background, root.hovered ? 0.92 : 0.74))
               : root.shade(root.textColour, root.hovered ? (root.osd ? 0.16 : 0.12) : 0.0)
        border.width: root.activeFocus ? 2 : root.raised ? 1 : 0
        border.color: root.activeFocus ? root.accentColour
                      : root.shade(root.textColour, root.hovered ? 0.28 : 0.14)
        Behavior on color { ColorAnimation { duration: 120; easing.type: Easing.OutQuad } }
    }

    Text {
        anchors.centerIn: parent
        visible: root.label !== ""
        text: root.label
        font.family: Theme.fontFamily
        font.pixelSize: Math.round(12 * Theme.textScale)
        font.weight: Font.DemiBold
        color: root.active || root.hovered ? root.brightColour : root.textColour
    }

    Icon {
        anchors.centerIn: parent
        visible: root.label === ""
        name: root.icon
        size: root.iconSize
        color: root.active || root.hovered ? root.brightColour : root.textColour
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        enabled: root.enabled
        acceptedButtons: Qt.LeftButton
        cursorShape: Qt.PointingHandCursor
        onClicked: root.clicked()
    }

    // One press, one click: a held key's repeats are swallowed, so holding
    // Enter cannot press a button again, or confirm the prompt it opened.
    Keys.onPressed: function(event) {
        if (root.enabled && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                             || event.key === Qt.Key_Space)) {
            if (!event.isAutoRepeat) root.clicked()
            event.accepted = true
        }
    }

    ThemedToolTip {
        requested: root.hovered
        keyboardRequested: root.activeFocus && root.Window.window && root.Window.window.keyboardNavigation === true
        text: root.resolvedToolTip
        shortcut: root.resolvedToolTip !== "" ? root.shortcut : ""
        delay: 500
    }
}
