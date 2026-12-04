import QtQuick
import QtMultimedia
import Omaroll.Media

// The viewer's compact video controls: play, time, scrub, and sound, with
// captions and speed only when they mean something. Everything else a player
// could offer lives on the keyboard or in the viewer's menu.
Rectangle {
    id: root

    property var player: null
    property bool fullScreen: false
    property bool hasCaptions: false
    property bool captionsOn: false
    property string captionsLabel: ""
    // The file playing, and whether its first frame is on screen: seek
    // previews are decoded only after that, so they never delay playback.
    property string source: ""
    property bool frameShown: false
    // Whether the viewer is showing this video with its controls at hand:
    // not in a slideshow. The controls' own visibility fades with the
    // pointer, and decoding must not stop and start with it.
    property bool previewsWanted: true
    property real devicePixelRatio: 1
    readonly property bool scrubbing: scrubMouse.pressed
    // Any seek, from the bar, the keyboard or elsewhere, holds new preview
    // decodes for a second so they never compete with it.
    function noteSeek() { seekSettle.restart() }
    readonly property alias storyboard: previewFrames
    readonly property bool hovered: hover.hovered

    signal fullScreenToggled()
    signal captionsCycled()
    signal playToggled()
    signal seekRequested(real milliseconds)
    signal rateRequested(real rate)

    readonly property real duration: player ? player.duration : 0
    readonly property real position: player ? player.position : 0
    readonly property bool playing: player && player.playbackState === MediaPlayer.PlayingState
    readonly property real rate: player ? player.playbackRate : 1
    readonly property real minimumSeekWidth: 64
    readonly property bool wide: width >= 560
    readonly property bool speedWanted: Math.abs(rate - 1) > 0.01 || wide
    readonly property real seekBudget: width - 6 - playButton.width - 8 - elapsed.implicitWidth
                                      - 24 - 10 - (stacked ? 0 : extras.implicitWidth + 6)
    readonly property bool stacked: width - 6 - playButton.width - 8 - elapsed.implicitWidth
                                   - 24 - total.implicitWidth - 10 - 6 - extras.implicitWidth
                                   < minimumSeekWidth

    function shade(base, amount) {
        return Qt.rgba(base.r, base.g, base.b, amount)
    }

    function clock(milliseconds) {
        const total = Math.max(0, Math.round(milliseconds / 1000))
        const hours = Math.floor(total / 3600)
        const minutes = Math.floor((total % 3600) / 60)
        const seconds = total % 60
        const padded = String(seconds).padStart(2, "0")
        return hours > 0 ? hours + ":" + String(minutes).padStart(2, "0") + ":" + padded
                         : minutes + ":" + padded
    }

    function cycleRate() {
        if (!root.player) return
        const rates = [1, 1.25, 1.5, 2, 0.5]
        for (let index = 0; index < rates.length; ++index) {
            if (Math.abs(root.player.playbackRate - rates[index]) < 0.01) {
                root.rateRequested(rates[(index + 1) % rates.length])
                return
            }
        }
        root.rateRequested(1)
    }

    implicitHeight: Math.round(46 * Theme.controlScale) + (stacked ? 38 : 0)
    radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, height / 2) : 4
    // Dark over the video in every theme, with only the accent from it.
    color: Osd.panel
    border.width: 1
    border.color: Osd.border

    HoverHandler { id: hover }

    // A press on the bar between its controls stays on the bar rather than
    // reaching the stage, where it would play or pause.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
    }

    IconButton {
        id: playButton
        osd: true
        objectName: "viewerPlayButton"
        anchors.left: parent.left
        anchors.leftMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: root.stacked ? 19 : 0
        icon: root.playing ? "pause" : "play"
        iconSize: 18
        toolTip: root.playing ? "Pause" : "Play"
        shortcut: "Space"
        onClicked: root.playToggled()
    }

    Text {
        id: elapsed
        objectName: "viewerElapsed"
        anchors.left: playButton.right
        anchors.leftMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: root.stacked ? 19 : 0
        text: root.clock(root.position)
        font.family: Theme.fontFamily
        font.pixelSize: Math.round(11 * Theme.textScale)
        color: Osd.foreground
    }

    // A slider to assistive technology and the keyboard: focused with Tab,
    // the arrows seek five seconds and Home and End go to either end.
    Item {
        id: scrub
        objectName: "viewerScrub"
        activeFocusOnTab: root.duration > 0
        // Written by assistive technology as well as read: Qt sets "value"
        // for a slider's setCurrentValue. It follows the player, and a
        // value written from outside seeks there.
        property real value: 0
        readonly property real playerValue: root.position
        property bool following: false
        function follow() {
            following = true
            value = playerValue
            following = false
        }
        onPlayerValueChanged: follow()
        Component.onCompleted: follow()
        onValueChanged: {
            if (following) return
            if (root.player && root.duration > 0 && Math.abs(value - playerValue) >= 1) {
                root.seekRequested(Math.max(0, Math.min(root.duration, value)))
            } else {
                follow()
            }
        }
        readonly property real minimumValue: 0
        readonly property real maximumValue: Math.max(0, root.duration)
        readonly property real stepSize: 5000
        Accessible.role: Accessible.Slider
        Accessible.name: "Seek"
        Accessible.description: root.clock(root.position) + " of " + root.clock(root.duration)
        Accessible.onIncreaseAction: scrub.seekBy(5000)
        Accessible.onDecreaseAction: scrub.seekBy(-5000)
        anchors.left: elapsed.right
        anchors.right: total.left
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: root.stacked ? 19 : 0
        height: 24

        readonly property real fraction: root.duration > 0
                                         ? Math.max(0, Math.min(1, root.position / root.duration)) : 0
        readonly property bool lifted: scrubMouse.containsMouse || scrubMouse.pressed || activeFocus

        function seekBy(milliseconds) {
            if (root.player && root.duration > 0) {
                root.seekRequested(Math.max(0, Math.min(root.duration, root.position + milliseconds)))
            }
        }

        Keys.onPressed: function (event) {
            if (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.ShiftModifier)) return
            if (event.key === Qt.Key_Left || event.key === Qt.Key_Right) {
                scrub.seekBy(event.key === Qt.Key_Left ? -5000 : 5000)
            } else if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                if (root.player && root.duration > 0) {
                    root.seekRequested(event.key === Qt.Key_Home ? 0 : root.duration)
                }
            } else {
                return
            }
            event.accepted = true
        }

        // Clear of the track's ends, with a tint inside, so the keyboard's
        // place reads at a glance over any frame.
        Rectangle {
            objectName: "viewerScrubFocus"
            anchors.fill: parent
            anchors.leftMargin: -8
            anchors.rightMargin: -8
            anchors.topMargin: -3
            anchors.bottomMargin: -3
            visible: scrub.activeFocus
            radius: Math.min(height / 2, Theme.cornerRadius > 0 ? Theme.cornerRadius : 3)
            color: Osd.hover
            border.width: 2
            border.color: Osd.accent
        }

        function seekTo(x) {
            if (root.player && root.duration > 0 && width > 0) {
                root.seekRequested(Math.max(0, Math.min(1, x / width)) * root.duration)
            }
        }

        Rectangle {
            id: track
            objectName: "viewerSeekTrack"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            height: scrub.lifted ? 5 : 3
            radius: height / 2
            color: Osd.track
            Behavior on height { NumberAnimation { duration: 100 } }

            Rectangle {
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                objectName: "viewerSeekFill"
                width: parent.width * scrub.fraction
                radius: parent.radius
                color: Osd.accent
            }
        }

        Rectangle {
            width: 12
            height: 12
            radius: 6
            x: scrub.width * scrub.fraction - width / 2
            anchors.verticalCenter: parent.verticalCenter
            color: Osd.brightForeground
            border.width: 2
            border.color: Osd.accent
            opacity: scrub.lifted ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 100 } }
        }

        // The frame and time under the pointer, so a seek lands where it
        // was aimed. It follows a drag too; the video itself seeks as before.
        SeekPreview {
            id: seekPreview
            osd: true
            objectName: "viewerSeekPreview"
            visible: (scrubMouse.containsMouse || scrubMouse.pressed) && root.duration > 0
            readonly property real at: Math.max(0, Math.min(scrub.width, scrubMouse.mouseX))
            // Centred on the pointer, kept inside the bar's own edges.
            x: Math.max(-scrub.x + 4, Math.min(root.width - scrub.x - width - 4, at - width / 2))
            y: -height - 10
            z: 2
            storyboard: previewFrames
            time: at / Math.max(1, scrub.width) * root.duration
            label: root.clock(time)
            frameLabel: frameTime >= 0 ? root.clock(frameTime) : ""
            maximumFrameWidth: Math.min(192, root.width - 14)
        }

        MouseArea {
            id: scrubMouse
            anchors.fill: parent
            hoverEnabled: true
            preventStealing: true
            cursorShape: Qt.PointingHandCursor
            onPressed: function (mouse) { scrub.seekTo(mouse.x) }
            onPositionChanged: function (mouse) { if (pressed) scrub.seekTo(mouse.x) }
            onReleased: seekSettle.restart()
        }
    }

    // Keyframes for the seek preview, decoded in the background once the
    // video is showing and held while the user seeks. Only the focused
    // window decodes, so a viewer left open behind it never holds the
    // decoder the one in front is waiting for. It carries on while the
    // controls fade, and stops when the window is minimized.
    Storyboard {
        id: previewFrames
        source: root.source
        duration: root.duration
        devicePixelRatio: root.devicePixelRatio
        objectName: "viewerStoryboard"
        active: root.previewsWanted && !!root.Window.window && root.Window.window.visible
                && root.Window.visibility !== Window.Minimized
                && root.Window.visibility !== Window.Hidden
                && root.Window.active && root.frameShown
                && !!root.player && root.player.hasVideo === true
        paused: scrubMouse.pressed || seekSettle.running
    }

    Timer {
        id: seekSettle
        interval: 1000
    }

    Text {
        id: total
        objectName: "viewerDuration"
        visible: root.seekBudget - implicitWidth >= root.minimumSeekWidth
        width: visible ? implicitWidth : 0
        anchors.right: root.stacked ? parent.right : extras.left
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: root.stacked ? 19 : 0
        text: root.clock(root.duration)
        font.family: Theme.fontFamily
        font.pixelSize: Math.round(11 * Theme.textScale)
        color: Osd.mutedText
    }

    Row {
        id: extras
        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: root.stacked ? -19 : 0
        spacing: 2

        IconButton {
            id: captionsButton
            osd: true
            objectName: "viewerCaptionsButton"
            visible: root.hasCaptions
            anchors.verticalCenter: parent.verticalCenter
            icon: "captions"
            active: root.captionsOn
            toolTip: root.captionsOn ? "Subtitles: " + root.captionsLabel : "Subtitles"
            shortcut: "C"
            onClicked: root.captionsCycled()
        }

        // Shown once the speed is not normal, or when there is room to offer it.
        Rectangle {
            id: speedButton
            objectName: "viewerSpeedButton"
            visible: root.speedWanted
            activeFocusOnTab: true
            readonly property string rateLabel: Number(root.rate.toFixed(2)) + "×"
            Accessible.role: Accessible.Button
            Accessible.name: "Playback speed " + rateLabel
            Accessible.description: "Shortcut [ or ]"
            Accessible.onPressAction: if (root.player) root.cycleRate()
            Keys.onPressed: function (event) {
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                        || event.key === Qt.Key_Space) {
                    if (root.player && !event.isAutoRepeat) root.cycleRate()
                    event.accepted = true
                }
            }
            anchors.verticalCenter: parent.verticalCenter
            width: speedLabel.implicitWidth + 16
            height: Math.round(30 * Theme.controlScale)
            radius: Theme.cornerRadius > 0 ? Math.min(Theme.cornerRadius, height / 2) : 3
            color: speedMouse.containsMouse ? Osd.hover : "transparent"
            border.width: activeFocus ? 2 : 0
            border.color: Osd.accent

            Text {
                id: speedLabel
                anchors.centerIn: parent
                text: speedButton.rateLabel
                font.family: Theme.fontFamily
                font.pixelSize: Math.round(11 * Theme.textScale)
                font.weight: Math.abs(root.rate - 1) > 0.01 ? Font.DemiBold : Font.Normal
                color: Math.abs(root.rate - 1) > 0.01 ? Osd.accent : Osd.foreground
            }
            MouseArea {
                id: speedMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: if (root.player) root.cycleRate()
            }
        }

        IconButton {
            id: soundButton
            osd: true
            objectName: "viewerSoundButton"
            anchors.verticalCenter: parent.verticalCenter
            icon: Settings.videoMuted || Settings.videoVolume === 0 ? "volume-muted" : "volume"
            toolTip: Settings.videoMuted ? "Unmute" : "Mute"
            shortcut: "M"
            onClicked: Settings.videoMuted = !Settings.videoMuted
        }

        // Volume, for a window wide enough to give it room. Up and Down and
        // the wheel over the speaker set it everywhere else.
        // Focused with Tab, the arrows change it by 5%.
        Item {
            id: volume
            objectName: "viewerVolume"
            visible: root.wide
            anchors.verticalCenter: parent.verticalCenter
            width: 64
            height: 24
            activeFocusOnTab: true

            readonly property real level: Settings.videoMuted ? 0 : Settings.videoVolume
            // In percent, as heard: 0 while muted. Written by assistive
            // technology too (Qt sets "value"), which sets the volume.
            property real value: 0
            readonly property real heardValue: Math.round(level * 100)
            property bool following: false
            function follow() {
                following = true
                value = heardValue
                following = false
            }
            onHeardValueChanged: follow()
            Component.onCompleted: follow()
            onValueChanged: {
                if (following) return
                if (Math.round(value) !== heardValue) setLevel(Math.round(value) / 100)
                follow()
            }
            readonly property real minimumValue: 0
            readonly property real maximumValue: 100
            readonly property real stepSize: 5
            Accessible.role: Accessible.Slider
            Accessible.name: "Volume"
            Accessible.description: Settings.videoMuted ? "Muted" : Math.round(Settings.videoVolume * 100) + "%"
            Accessible.onIncreaseAction: volume.change(0.05)
            Accessible.onDecreaseAction: volume.change(-0.05)

            function setLevel(level) {
                Settings.videoVolume = Math.max(0, Math.min(1, level))
                if (Settings.videoVolume > 0) {
                    Settings.videoMuted = false
                }
            }
            function setFrom(x) { setLevel((x - inset) / Math.max(1, width - 2 * inset)) }
            // From the level heard: down from muted stays muted at 0, and
            // the volume kept for unmuting is left alone.
            function change(amount) {
                if (amount < 0 && level <= 0) return
                setLevel(Math.round((level + amount) * 100) / 100)
            }

            Keys.onPressed: function (event) {
                if (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.ShiftModifier)) return
                if (event.key === Qt.Key_Left || event.key === Qt.Key_Down) volume.change(-0.05)
                else if (event.key === Qt.Key_Right || event.key === Qt.Key_Up) volume.change(0.05)
                else if (event.key === Qt.Key_Home) volume.setLevel(0)
                else if (event.key === Qt.Key_End) volume.setLevel(1)
                else return
                event.accepted = true
            }

            Rectangle {
                objectName: "viewerVolumeFocus"
                anchors.fill: parent
                visible: volume.activeFocus
                radius: Math.min(height / 2, Theme.cornerRadius > 0 ? Theme.cornerRadius : 3)
                color: Osd.hover
                border.width: 2
                border.color: Osd.accent
            }

            // Inset, so the focus ring clears both ends of the track.
            readonly property real inset: 8
            Rectangle {
                id: volumeTrack
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: volume.inset
                anchors.rightMargin: volume.inset
                anchors.verticalCenter: parent.verticalCenter
                height: 3
                radius: 1.5
                color: Osd.track

                Rectangle {
                    width: parent.width * volume.level
                    height: parent.height
                    radius: parent.radius
                    color: Osd.foreground
                }
            }
            // The level's handle, as the seek bar shows its own when focused.
            Rectangle {
                objectName: "viewerVolumeHandle"
                width: 10
                height: 10
                radius: 5
                x: volumeTrack.x + volumeTrack.width * volume.level - width / 2
                anchors.verticalCenter: parent.verticalCenter
                color: Osd.brightForeground
                border.width: 2
                border.color: Osd.accent
                visible: volume.activeFocus || volumeMouse.containsMouse || volumeMouse.pressed
            }
            MouseArea {
                id: volumeMouse
                anchors.fill: parent
                hoverEnabled: true
                preventStealing: true
                cursorShape: Qt.PointingHandCursor
                onPressed: function (mouse) { parent.setFrom(mouse.x) }
                onPositionChanged: function (mouse) { if (pressed) parent.setFrom(mouse.x) }
            }
        }

        IconButton {
            id: fullScreenButton
            osd: true
            objectName: "viewerTransportFullScreen"
            anchors.verticalCenter: parent.verticalCenter
            icon: root.fullScreen ? "fullscreen-exit" : "fullscreen"
            toolTip: root.fullScreen ? "Exit full screen" : "Full screen"
            shortcut: "F"
            onClicked: root.fullScreenToggled()
        }
    }

    // The wheel over the bar sets the volume, the way it does in most players.
    WheelHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        // In proportion to the scroll: a wheel notch is 5%, and a touchpad
        // swipe's many small events add up to the distance swiped rather than
        // 5% each. An event with no vertical movement changes nothing.
        onWheel: function (event) {
            const delta = event.angleDelta.y !== 0 ? event.angleDelta.y : event.pixelDelta.y
            event.accepted = true
            if (delta === 0) {
                return
            }
            Settings.videoVolume = Math.max(0, Math.min(1, Settings.videoVolume + 0.05 * delta / 120))
            if (Settings.videoVolume > 0) {
                Settings.videoMuted = false
            }
        }
    }
}
