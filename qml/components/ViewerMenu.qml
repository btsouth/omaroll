import QtQuick
import QtQuick.Controls.Basic

// The viewer's menu, and each of its View, Share and Edit submenus. Held
// inside the window with a margin, never taller than it: a list that does
// not fit scrolls with the wheel and the arrow keys, and fades at the edge
// that has more.
Menu {
    id: menu

    // The rows, as the window built them; heights are read from these.
    property var rows: []
    // Which submenu this is: "view", "share" or "edit". Empty at the top.
    property string groupId: ""
    // The window it opens in, whose height it must fit.
    property var hostWindow: null
    // What rebuildMenu() last built, for a menu put together by hand.
    property string builtRows: ""
    // The menu this one opens from, for a submenu.
    property var parentViewerMenu: null
    // Whether it opened on the left of the row that opened it. Its x is
    // relative to that row.
    readonly property bool cascadedLeft: parentViewerMenu !== null && x < 0

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    // A submenu opens to the right of its row and flips left only at the
    // window's edge. A submenu of one that already flipped would then open
    // back over the menu it came from, so while there is room on the left
    // the window's right edge is moved in to where its parent starts, and
    // Qt flips it left as it does at the edge. (Its position cannot be set
    // directly: Qt places a cascading submenu again on every change.)
    function followCascade() {
        let right = 8
        const from = menu.parentViewerMenu
        if (from && from.cascadedLeft && from.background && menu.hostWindow) {
            const start = from.background.mapToItem(null, 0, 0).x
            if (start - menu.width + menu.overlap >= 8)
                right = Math.max(8, menu.hostWindow.width - start - menu.overlap)
        }
        menu.rightMargin = right
    }
    onAboutToShow: followCascade()

    // Which side a submenu of this menu opens on: its own while it is up;
    // before that, the side this one cascaded to when it has room there, as
    // followCascade() decides, or the left when the window has no room for
    // it on the right.
    function submenuOpensLeft(sub) {
        if (!sub) return false
        if (sub.visible) return sub.cascadedLeft === true
        if (!menu.background || !menu.hostWindow) return menu.cascadedLeft === true
        const width = sub.width > 0 ? sub.width : sub.implicitWidth
        if (menu.cascadedLeft) {
            const start = menu.background.mapToItem(null, 0, 0).x
            if (start - width + sub.overlap >= 8) return true
        }
        const right = menu.background.mapToItem(null, menu.background.width, 0).x
        return right - menu.overlap + width > menu.hostWindow.width - 8
    }
    // A margin worked out for another window width or another place of the
    // parent would squeeze the submenu, so it is redone while open and
    // dropped on close.
    onClosed: menu.rightMargin = 8

    // An item, not a separate window: a window menu is placed by the
    // compositor and was left running off the bottom of a short window.
    popupType: Popup.Item
    margins: 8
    overlap: 4
    topPadding: 4
    bottomPadding: 4
    // Sized from the rows themselves. The stock list measures its own
    // contentHeight, which changes with the height a tall menu is held to
    // and loops; the rows' heights are known (see ViewerMenuItem).
    readonly property real rowsHeight: {
        let total = 0
        for (const row of menu.rows) {
            total += row.separator === true ? 9
                     : Math.round((row.available === false && row.hint ? 46 : 30) * Theme.controlScale)
        }
        return total
    }
    readonly property real maximumHeight: menu.hostWindow ? menu.hostWindow.height - 2 * 8 : Infinity
    height: Math.min(implicitHeight, maximumHeight)

    contentItem: ListView {
        id: list
        objectName: menu.objectName + "List"
        implicitHeight: menu.rowsHeight
        model: menu.contentModel
        interactive: implicitHeight + menu.topPadding + menu.bottomPadding > menu.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        currentIndex: menu.currentIndex
        highlightFollowsCurrentItem: false
        // The keyboard's row stays in view.
        onCurrentIndexChanged: if (currentIndex >= 0 && interactive)
            positionViewAtIndex(currentIndex, ListView.Contain)

        ScrollBar.vertical: ScrollBar {
            policy: list.interactive ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            width: 6
            contentItem: Rectangle {
                implicitWidth: 4
                radius: 2
                color: Osd.track
            }
        }

        // Left and Right follow the side a submenu opens on: a submenu that
        // opens on the left opens with Left and closes with Right. The rows
        // pass the arrows they do not use up to here.
        Keys.onPressed: function (event) {
            if (event.key !== Qt.Key_Left && event.key !== Qt.Key_Right) return
            if (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.ShiftModifier)) return
            const towardsLeft = event.key === Qt.Key_Left
            const row = menu.currentIndex >= 0 ? menu.itemAt(menu.currentIndex) : null
            if (row && row.subMenu && row.enabled) {
                if (towardsLeft === menu.submenuOpensLeft(row.subMenu)) {
                    row.triggered()
                    event.accepted = true
                    return
                }
            }
            if (menu.parentViewerMenu && towardsLeft !== menu.cascadedLeft) {
                menu.close()
                event.accepted = true
                return
            }
            // The other arrow does nothing, rather than what Qt would do
            // for a submenu on the right.
            event.accepted = true
        }

        // The wheel and touchpad scroll it whatever the pointer is over, and
        // the event stops here rather than reaching the picture.
        WheelHandler {
            target: null
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: function (event) {
                if (!list.interactive) {
                    event.accepted = true
                    return
                }
                // A wheel notch moves two rows. Only a touchpad's swipe, which
                // comes in phases, follows its pixels; Wayland gives a wheel
                // a pixel delta too, of a few pixels a notch.
                const delta = event.phase !== Qt.NoScrollPhase && event.pixelDelta.y !== 0
                              ? event.pixelDelta.y : event.angleDelta.y / 2
                const maximum = Math.max(0, list.contentHeight - list.height)
                list.contentY = Math.max(list.originY,
                                         Math.min(list.originY + maximum, list.contentY - delta))
                event.accepted = true
            }
        }

        // Fades at the edge that has more rows past it.
        Rectangle {
            objectName: menu.objectName + "TopFade"
            parent: list
            anchors.top: parent.top
            width: parent.width
            height: 18
            z: 2
            visible: list.interactive && !list.atYBeginning
            gradient: Gradient {
                GradientStop { position: 0.0; color: Osd.panelSolid }
                GradientStop { position: 1.0; color: menu.shade(Osd.panelSolid, 0) }
            }
        }
        Rectangle {
            objectName: menu.objectName + "BottomFade"
            parent: list
            anchors.bottom: parent.bottom
            width: parent.width
            height: 22
            z: 2
            visible: list.interactive && !list.atYEnd
            gradient: Gradient {
                GradientStop { position: 0.0; color: menu.shade(Osd.panelSolid, 0) }
                GradientStop { position: 1.0; color: Osd.panelSolid }
            }
        }
    }

    // Dark in every theme, like the rest of the viewer's chrome over the
    // picture (see Osd), so its menus match its toolbar and details.
    background: Rectangle {
        // Wider for larger text, but never wider than the window it opens in.
        implicitWidth: Math.min(Math.round(236 * Theme.controlScale),
                                menu.hostWindow ? menu.hostWindow.width - 2 * 8 : Infinity)
        color: Osd.panelSolid
        border.width: 1
        border.color: Osd.border
        radius: Theme.cornerRadius > 0 ? Theme.cornerRadius : 3

        Connections {
            target: menu.visible && menu.parentViewerMenu ? menu.hostWindow : null
            function onWidthChanged() { menu.followCascade() }
        }
        Connections {
            target: menu.visible ? menu.parentViewerMenu : null
            function onXChanged() { menu.followCascade() }
            function onCascadedLeftChanged() { menu.followCascade() }
        }
    }
}
