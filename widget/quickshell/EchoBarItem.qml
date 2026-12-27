pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import Quickshell
import "../core"

Item {
    id: root

    property string cliCommand: Quickshell.env("ECHO_APP_BIN") || "echo-torrent"
    property bool light: false
    property bool popupOpen: false
    property color iconColor: light ? "#1f2328" : "#e6e6eb"
    property real iconSize: 16
    property var themeTokens: null

    readonly property var darkPalette: ({
        bg: "#16161a",
        text: "#e6e6eb",
        muted: "#9a9aa6",
        border: "#2a2a33",
        surfaceFaint: "#1e1e24",
        hoverBg: "#25252e",
        accent: "#6c9eff",
        error: "#f87171",
        warning: "#fbbf24",
        success: "#4ade80",
        fontFamily: "sans-serif",
        titleSize: 16,
        bodySize: 13,
        captionSize: 11,
        radius: 8,
        motionMs: 120
    })

    readonly property var lightPalette: ({
        bg: "#f7f7f9",
        text: "#1f2328",
        muted: "#57606a",
        border: "#d0d7de",
        surfaceFaint: "#eef1f4",
        hoverBg: "#e3e7ec",
        accent: "#0969da",
        error: "#cf222e",
        warning: "#9a6700",
        success: "#1a7f37",
        fontFamily: "sans-serif",
        titleSize: 16,
        bodySize: 13,
        captionSize: 11,
        radius: 8,
        motionMs: 120
    })

    readonly property var activePalette: root.themeTokens || (root.light ? lightPalette : darkPalette)

    implicitWidth: barRow.implicitWidth + 12
    implicitHeight: Math.max(barRow.implicitHeight + 6, 24)

    EchoCore {
        id: core
        cliCommand: root.cliCommand
        popupOpen: root.popupOpen
    }

    Rectangle {
        anchors.fill: parent
        radius: root.activePalette.radius !== undefined ? Math.min(6, root.activePalette.radius) : 6
        color: (barMouse.containsMouse || root.popupOpen) ? root.activePalette.hoverBg : "transparent"

        Behavior on color {
            ColorAnimation { duration: root.activePalette.motionMs !== undefined ? root.activePalette.motionMs : 120 }
        }
    }

    RowLayout {
        id: barRow
        anchors.centerIn: parent
        spacing: 6

        EchoGlyph {
            size: root.iconSize
            color: root.iconColor
            opacity: core.glyphOpacity
            crossed: core.glyphCrossed
        }

        Text {
            visible: core.barLabel !== ""
            textFormat: Text.PlainText
            text: core.barLabel
            color: root.iconColor
            font.family: root.activePalette.fontFamily || "sans-serif"
            font.pixelSize: root.activePalette.captionSize || 11
        }
    }

    MouseArea {
        id: barMouse
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.PointingHandCursor
        onClicked: function(mouse) {
            if (mouse.button === Qt.RightButton) {
                core.open()
            } else {
                root.popupOpen = !root.popupOpen
                if (root.popupOpen) {
                    Qt.callLater(function() { popupContent.forceActiveFocus() })
                }
            }
        }
    }

    PopupWindow {
        id: popup
        visible: root.popupOpen
        anchor.item: root
        anchor.edges: Edges.Bottom | Edges.Right
        anchor.gravity: Edges.Bottom | Edges.Left
        color: "transparent"
        implicitWidth: popupFrame.implicitWidth
        implicitHeight: popupFrame.implicitHeight

        Rectangle {
            id: popupFrame
            implicitWidth: popupContent.implicitWidth + 24
            implicitHeight: popupContent.implicitHeight + 24
            radius: (root.activePalette.radius !== undefined ? root.activePalette.radius : 8) + 2
            color: root.activePalette.bg
            border.width: 1
            border.color: root.activePalette.border

            EchoPopupContent {
                id: popupContent
                anchors.fill: parent
                anchors.margins: 12
                core: core
                themeTokens: root.activePalette
                onCloseRequested: root.popupOpen = false
            }
        }
    }
}
