pragma ComponentBehavior: Bound

import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "core"

BarWidget {
  id: root
  moduleName: "echotorrent.bar"
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight
  readonly property real openPanelIndicatorWidth: !button.vertical && button.labelText !== "" ? button.paintedContentWidth : 0

  property bool popupOpen: false
  property color themeGreen: "#4ade80"

  function greenOf(colors) {
    for (const key of ["green", "color2"]) {
      const found = String(colors || "").match(new RegExp("^\\s*" + key + "\\s*=\\s*([\"']?)(#[0-9a-fA-F]{6})\\1\\s*(#.*)?$", "m"))
      if (found) return found[2]
    }
    return "#4ade80"
  }

  FileView {
    id: themeColors
    path: Quickshell.env("HOME") + "/.local/state/omarchy/current/theme/colors.toml"
    watchChanges: true
    printErrors: false
    onFileChanged: reload()
    onLoaded: root.themeGreen = root.greenOf(text())
    onLoadFailed: root.themeGreen = "#4ade80"
  }

  Connections {
    target: Commons.Color
    function onForegroundChanged() { themeColors.reload() }
    function onBackgroundChanged() { themeColors.reload() }
    function onAccentChanged() { themeColors.reload() }
  }

  EchoCore {
    id: echoCore
    cliCommand: Quickshell.env("ECHO_APP_BIN") || "echo-torrent"
    popupOpen: root.popupOpen
  }

  readonly property color popupText: Commons.Color.popups.text
  readonly property color popupBg: Commons.Color.popups.background
  readonly property color mutedText: echoCore.readable(echoCore.mix(popupBg, popupText, 0.68), popupBg, 4.8)

  readonly property var themePalette: ({
    bg: popupBg,
    text: popupText,
    muted: mutedText,
    border: Qt.alpha(popupText, 0.10),
    surfaceFaint: Qt.alpha(popupText, 0.06),
    hoverBg: Style.hoverFillFor(popupText, Commons.Color.accent),
    accent: Commons.Color.accent,
    error: Commons.Color.urgent,
    warning: Commons.Color.warning,
    success: themeGreen,
    fontFamily: Style.font.family,
    titleSize: Style.font.display,
    bodySize: Style.font.body,
    captionSize: Style.font.caption,
    radius: Math.min(Style.space(4), Style.cornerRadius),
    motionMs: Style.duration(120)
  })

  function close() {
    popupOpen = false
  }

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: ""
    labelText: root.vertical ? "" : echoCore.barLabel
    tooltipText: echoCore.computedTooltip
    active: false
    useActiveColor: false
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.RightButton) {
        echoCore.open()
      } else {
        root.popupOpen = !root.popupOpen
      }
    }

    iconComponent: Component {
      EchoGlyph {
        size: Style.bar.iconSize
        color: button.foreground
        opacity: echoCore.glyphOpacity
        crossed: echoCore.glyphCrossed
        Behavior on opacity {
          NumberAnimation { duration: Style.duration(120); easing.type: Easing.OutCubic }
        }
      }
    }
  }

  PopupCard {
    id: popup
    anchorItem: root
    bar: root.bar
    owner: root
    open: root.popupOpen
    contentWidth: popup.fittedContentWidth(Style.space(340))
    contentHeight: popup.fittedContentHeight(popupContent.implicitHeight)

    EchoPopupContent {
      id: popupContent
      width: parent.width
      core: echoCore
      themeTokens: root.themePalette
      onCloseRequested: root.close()
    }
  }
}
