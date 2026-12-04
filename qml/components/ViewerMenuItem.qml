import QtQuick
import QtQuick.Controls.Basic

// One row of the viewer's menu: an action with its key, a missing tool with
// the package it needs, a separator, or the way into a submenu.
MenuItem {
    id: entry

    // {id, label, available, hint, checked} or {separator: true}. A submenu's
    // row has none of it and takes its name from the submenu. A row with
    // |checked| is a choice, ticked when it is the one in use.
    property var row: ({})
    readonly property bool separator: row.separator === true
    readonly property bool needsTool: row.available === false && !!row.hint
    readonly property string shortcutText: separator || !row.id
                                           ? "" : (ShortcutCatalog.quickHints[row.id] || "")

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }
    // The theme's red, lifted until it reads on the dark menu.
    readonly property color danger: Osd.legible(Theme.red, Osd.panelSolid, 4.5)

    objectName: separator ? "" : subMenu ? "viewerMenu_group-" + (subMenu.groupId || "")
                                         : "viewerMenu_" + row.id
    // The label is drawn below; this is what a screen reader says.
    // Separators are not items at all to it.
    text: separator ? "" : subMenu ? subMenu.title : (row.label || "")
    Accessible.name: separator ? "" : text + (needsTool ? ", needs " + row.hint : "")
    Accessible.description: entry.shortcutText !== "" ? "Shortcut " + entry.shortcutText : ""
    // Controls marks every MenuItem accessible again when it sets the role,
    // which undoes ignored; a separator role is what screen readers skip.
    Accessible.role: separator ? Accessible.Separator : Accessible.MenuItem
    Accessible.ignored: separator
    enabled: !separator && row.available !== false
    // Drawn from the row rather than checkable, which would untick a choice
    // picked again.
    readonly property bool choice: row.checked !== undefined
    readonly property bool chosen: row.checked === true
    Accessible.checkable: choice
    Accessible.checked: chosen
    height: separator ? 9 : Math.round((needsTool ? 46 : 30) * Theme.controlScale)
    opacity: enabled || separator ? 1 : 0.55
    arrow: null
    indicator: null

    contentItem: Item {
        Rectangle {
            visible: entry.separator
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            height: 1
            color: Osd.divider
        }
        Icon {
            id: tick
            objectName: entry.objectName + "Tick"
            visible: entry.chosen
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            name: "check"
            size: 14
            color: entry.highlighted ? Osd.brightForeground : Osd.accent
        }
        Text {
            visible: !entry.separator
            anchors.left: parent.left
            anchors.leftMargin: entry.choice ? 28 : 12
            anchors.right: shortcutLabel.visible ? shortcutLabel.left
                           : submenuArrow.visible ? submenuArrow.left : parent.right
            anchors.rightMargin: shortcutLabel.visible || submenuArrow.visible ? 8 : 12
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: entry.needsTool ? -Math.round(7 * Theme.controlScale) : 0
            text: entry.text
            elide: Text.ElideRight
            font.family: Theme.fontFamily
            font.pixelSize: Math.round(12 * Theme.textScale)
            color: entry.row.id === "trash" ? entry.danger
                   : entry.highlighted ? Osd.brightForeground : Osd.foreground
        }
        Text {
            visible: !entry.separator && entry.needsTool
            anchors.left: parent.left
            anchors.leftMargin: 12
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 5
            text: "Needs " + (entry.row.hint || "")
            elide: Text.ElideRight
            font.family: Theme.fontFamily
            font.pixelSize: Math.round(11 * Theme.textScale)
            color: Osd.mutedText
        }
        Text {
            id: shortcutLabel
            visible: !entry.separator && entry.shortcutText !== ""
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            text: entry.shortcutText
            font.family: Theme.fontFamily
            font.pixelSize: Math.round(11 * Theme.textScale)
            color: Osd.mutedText
        }
        Icon {
            id: submenuArrow
            objectName: entry.objectName + "Arrow"
            visible: !!entry.subMenu
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            // Towards the side the submenu opens on: its own side while it
            // is up, and before that the side this menu cascaded to.
            readonly property bool pointsLeft: !!entry.subMenu && !!entry.menu
                                               && entry.menu.submenuOpensLeft !== undefined
                                               && (void entry.subMenu.visible, void entry.menu.visible,
                                                   entry.menu.submenuOpensLeft(entry.subMenu))
            name: pointsLeft ? "chevron-left" : "chevron-right"
            size: 14
            color: entry.highlighted ? Osd.brightForeground : Osd.mutedText
        }
    }
    background: Rectangle {
        color: entry.highlighted && !entry.separator ? Osd.hover : "transparent"
        radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, 3) : 0
    }
}
