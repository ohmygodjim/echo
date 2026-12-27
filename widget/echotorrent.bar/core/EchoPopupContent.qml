pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

Item {
    id: root

    required property var core
    property var themeTokens: ({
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

    signal closeRequested()

    implicitWidth: 340
    implicitHeight: contentCol.implicitHeight
    focus: true

    readonly property color bgColor: themeTokens.bg || "#16161a"
    readonly property color textColor: themeTokens.text || "#e6e6eb"
    readonly property color mutedColor: themeTokens.muted || "#9a9aa6"
    readonly property color borderColor: themeTokens.border || "#2a2a33"
    readonly property color surfaceFaintColor: themeTokens.surfaceFaint || Qt.alpha(textColor, 0.06)
    readonly property color hoverBgColor: themeTokens.hoverBg || Qt.alpha(textColor, 0.09)
    readonly property color accentColor: themeTokens.accent || "#6c9eff"
    readonly property color errorColor: core ? core.readable(themeTokens.error || "#f87171", bgColor, 4.6) : "#f87171"
    readonly property color warningColor: themeTokens.warning || "#fbbf24"
    readonly property color successColor: core ? core.readable(themeTokens.success || "#4ade80", bgColor, 4.6) : "#4ade80"
    readonly property color trackColor: Qt.alpha(textColor, 0.12)
    readonly property string fontFamily: themeTokens.fontFamily || "sans-serif"
    readonly property real titleSize: themeTokens.titleSize || 16
    readonly property real bodySize: themeTokens.bodySize || 13
    readonly property real captionSize: themeTokens.captionSize || 11
    readonly property real chipRadius: themeTokens.radius !== undefined ? themeTokens.radius : 8
    readonly property real barRadius: Math.min(2, chipRadius)
    readonly property int motionMs: themeTokens.motionMs !== undefined ? themeTokens.motionMs : 120

    Keys.onPressed: function(event) {
        if (!root.core) return
        const k = event.key
        if (k === Qt.Key_Escape) {
            root.closeRequested()
            event.accepted = true
        } else if (k === Qt.Key_Down) {
            if (root.core.hasTorrents) {
                root.core.cursorIndex = Math.min(root.core.torrents.length - 1, root.core.cursorIndex + 1)
                torrentList.positionViewAtIndex(root.core.cursorIndex, ListView.Contain)
            }
            event.accepted = true
        } else if (k === Qt.Key_Up) {
            if (root.core.hasTorrents) {
                root.core.cursorIndex = Math.max(0, root.core.cursorIndex <= 0 ? 0 : root.core.cursorIndex - 1)
                torrentList.positionViewAtIndex(root.core.cursorIndex, ListView.Contain)
            }
            event.accepted = true
        } else if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Space) {
            if (root.core.cursorIndex >= 0) {
                root.core.toggleRowAt(root.core.cursorIndex)
                event.accepted = true
            }
        }
    }

    Column {
        id: contentCol
        width: parent.width
        spacing: 12

        // Hero: monochrome Dish Return glyph · Echo + uppercase status
        RowLayout {
            width: parent.width
            spacing: 10

            EchoGlyph {
                size: 26
                color: root.textColor
                opacity: root.core ? root.core.glyphOpacity : 1.0
                crossed: root.core ? root.core.glyphCrossed : false
            }

            Column {
                Layout.fillWidth: true
                spacing: 1

                Text {
                    textFormat: Text.PlainText
                    text: root.core ? root.core.tr("title") : "Echo"
                    color: root.textColor
                    font.family: root.fontFamily
                    font.pixelSize: root.titleSize
                    font.bold: true
                }

                Text {
                    width: parent.width
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    text: root.core ? root.core.heroMeta : ""
                    color: root.mutedColor
                    font.family: root.fontFamily
                    font.pixelSize: root.captionSize
                }
            }
        }

        // Contextual VPN / drive banner
        Rectangle {
            id: banner
            width: parent.width
            visible: root.core && root.core.bannerVisible
            implicitHeight: bannerText.implicitHeight + 12
            radius: root.chipRadius
            readonly property bool alarming: root.core ? root.core.bannerAlarming : false
            readonly property bool warning: root.core ? root.core.bannerWarning : false
            color: alarming
                ? Qt.alpha(root.errorColor, 0.14)
                : (warning ? Qt.alpha(root.warningColor, 0.14) : root.surfaceFaintColor)
            border.width: 1
            border.color: alarming
                ? Qt.alpha(root.errorColor, 0.35)
                : (warning ? Qt.alpha(root.warningColor, 0.35) : root.borderColor)

            Text {
                id: bannerText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.margins: 8
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                text: root.core ? root.core.bannerText : ""
                color: banner.alarming
                    ? root.core.readable(root.errorColor, root.core.mix(root.bgColor, root.errorColor, 0.14), 4.6)
                    : (banner.warning
                        ? root.core.readable(root.warningColor, root.core.mix(root.bgColor, root.warningColor, 0.14), 4.6)
                        : root.textColor)
                font.family: root.fontFamily
                font.pixelSize: root.captionSize
            }
        }

        Text {
            width: parent.width
            visible: root.core && root.core.actionError !== ""
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: root.core ? root.core.actionError : ""
            color: root.errorColor
            font.family: root.fontFamily
            font.pixelSize: root.captionSize
        }

        Text {
            width: parent.width
            visible: root.core && root.core.showDriveUi && root.core.actionNotice !== "" && !root.core.driveMounted
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: root.core ? root.core.actionNotice : ""
            color: root.textColor
            font.family: root.fontFamily
            font.pixelSize: root.captionSize
        }

        // Torrent list or empty state
        Item {
            width: parent.width
            readonly property real pitch: torrentList.count > 0
                ? (torrentList.contentHeight + torrentList.spacing) / torrentList.count : 0
            readonly property int rows: pitch > 0
                ? Math.min(torrentList.count, Math.max(1, Math.floor((260 + torrentList.spacing) / pitch))) : 0
            implicitHeight: root.core && root.core.hasTorrents
                ? Math.round(rows * pitch - torrentList.spacing)
                : emptyCol.implicitHeight + 24

            Column {
                id: emptyCol
                anchors.centerIn: parent
                spacing: 6
                visible: !root.core || !root.core.hasTorrents

                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    textFormat: Text.PlainText
                    text: root.core ? root.core.tr("empty.title") : "No active transfers"
                    color: root.textColor
                    font.family: root.fontFamily
                    font.pixelSize: root.bodySize
                    font.bold: true
                }

                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    textFormat: Text.PlainText
                    text: root.core ? root.core.tr("empty.subtitle") : ""
                    color: root.mutedColor
                    font.family: root.fontFamily
                    font.pixelSize: root.captionSize
                }
            }

            ListView {
                id: torrentList
                anchors.fill: parent
                visible: root.core && root.core.hasTorrents
                clip: true
                spacing: 6
                model: root.core ? root.core.torrents : []

                delegate: Rectangle {
                    id: rowDelegate
                    required property var modelData
                    required property int index
                    width: torrentList.width
                    implicitHeight: rowCol.implicitHeight + 12
                    radius: root.chipRadius

                    readonly property bool hot: rowHover.containsMouse || (root.core && root.core.cursorIndex === index)
                    color: hot ? root.hoverBgColor : "transparent"
                    Behavior on color { ColorAnimation { duration: root.motionMs } }

                    readonly property string rowState: modelData.state || ""
                    readonly property bool isPaused: rowState === "paused"
                    readonly property bool isPending: modelData.pending === true
                    readonly property bool isPreparing: rowState === "preparing"
                    readonly property bool isError: rowState === "error"
                    readonly property bool resumable: isPaused || isError || rowState === "queued"
                    readonly property real rowProgress: isPreparing
                        ? root.core.prepareProgress(modelData)
                        : Math.max(0, Math.min(1, Number(modelData.progress) || 0))
                    readonly property bool determinatePrepare: isPreparing && rowProgress > 0
                    readonly property bool canToggle: root.core
                        && !isPending
                        && root.core.engineThere
                        && root.core.vpnConfigured
                        && !root.core.vpnPendingApply
                        && !root.core.vpnDown
                        && !(resumable && (root.core.vpnExposed || root.core.driveMissing))

                    MouseArea {
                        id: rowHover
                        Accessible.role: Accessible.ListItem
                        Accessible.name: String(rowDelegate.modelData.name || "")
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.NoButton
                        onEntered: if (root.core) root.core.cursorIndex = rowDelegate.index
                    }

                    Column {
                        id: rowCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        spacing: 4

                        RowLayout {
                            width: parent.width
                            spacing: 6

                            Text {
                                Layout.fillWidth: true
                                textFormat: Text.PlainText
                                text: String(rowDelegate.modelData.name || "")
                                elide: Text.ElideRight
                                color: root.textColor
                                font.family: root.fontFamily
                                font.pixelSize: root.bodySize
                            }

                            Rectangle {
                                visible: rowDelegate.canToggle
                                implicitWidth: rowBtnLabel.implicitWidth + 12
                                implicitHeight: rowBtnLabel.implicitHeight + 6
                                radius: Math.max(4, root.chipRadius - 2)
                                color: rowBtnMouse.containsMouse ? root.surfaceFaintColor : "transparent"
                                border.width: 1
                                border.color: rowBtnMouse.containsMouse ? root.borderColor : "transparent"

                                Text {
                                    id: rowBtnLabel
                                    anchors.centerIn: parent
                                    textFormat: Text.PlainText
                                    text: root.core ? root.core.tr(rowDelegate.resumable ? "action.resume" : "action.pause") : ""
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: root.captionSize
                                }

                                MouseArea {
                                    id: rowBtnMouse
                                    Accessible.role: Accessible.Button
                                    Accessible.name: rowDelegate.modelData.state === "paused" ? "Resume transfer" : "Pause transfer"
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        const h = String(rowDelegate.modelData.hash || "")
                                        if (!root.core || !root.core.validHash(h)) return
                                        if (rowDelegate.resumable) root.core.resume(h)
                                        else root.core.pause(h)
                                    }
                                }
                            }
                        }

                        // 3px progress bar (green when seeding, dimmed at 0.45 when vpnDown)
                        Rectangle {
                            id: progressTrack
                            width: parent.width
                            height: 3
                            radius: root.barRadius
                            clip: true
                            color: root.trackColor

                            Rectangle {
                                height: parent.height
                                radius: root.barRadius
                                visible: !rowDelegate.isPreparing || rowDelegate.determinatePrepare
                                width: parent.width * rowDelegate.rowProgress
                                color: rowDelegate.isError
                                    ? root.errorColor
                                    : (rowDelegate.isPreparing
                                        ? root.warningColor
                                        : (rowDelegate.rowState === "downloading" && !root.core.vpnDown
                                            ? root.accentColor
                                            : (rowDelegate.rowState === "seeding" && !root.core.vpnDown ? root.successColor : root.textColor)))
                                opacity: (rowDelegate.isPaused || (root.core.vpnDown && (rowDelegate.rowState === "downloading" || rowDelegate.rowState === "seeding"))) ? 0.45 : 1.0
                                Behavior on width {
                                    NumberAnimation {
                                        duration: root.motionMs
                                        easing.type: Easing.OutCubic
                                    }
                                }
                            }

                            Rectangle {
                                id: shimmerBar
                                readonly property bool animateShimmer: rowDelegate.isPreparing && !rowDelegate.determinatePrepare && root.core && root.core.popupOpen && root.motionMs > 0
                                visible: rowDelegate.isPreparing && !rowDelegate.determinatePrepare
                                height: parent.height
                                width: parent.width * 0.35
                                radius: root.barRadius
                                color: root.accentColor
                                x: (progressTrack.width - width) / 2
                                onAnimateShimmerChanged: if (!animateShimmer) x = (progressTrack.width - width) / 2
                                SequentialAnimation on x {
                                    running: shimmerBar.animateShimmer
                                    loops: Animation.Infinite
                                    NumberAnimation {
                                        from: -shimmerBar.width
                                        to: progressTrack.width
                                        duration: 900
                                        easing.type: Easing.InOutSine
                                    }
                                }
                            }
                        }

                        Text {
                            width: parent.width
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            text: root.core ? root.core.torrentMeta(rowDelegate.modelData) : ""
                            color: rowDelegate.isError ? root.errorColor : root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: root.captionSize
                        }
                    }
                }
            }
        }

        // Footer actions
        RowLayout {
            width: parent.width
            spacing: 6

            Rectangle {
                id: bulkBtn
                Layout.fillWidth: true
                visible: root.core && root.core.canShowBulkAction
                implicitHeight: bulkLabel.implicitHeight + 16
                radius: root.chipRadius
                color: bulkMouse.containsMouse ? root.hoverBgColor : root.surfaceFaintColor
                border.width: 1
                border.color: root.borderColor

                Text {
                    id: bulkLabel
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    text: root.core ? root.core.tr(root.core.anyActiveTransfer ? "action.pauseAll" : "action.resumeAll") : ""
                    color: root.textColor
                    font.family: root.fontFamily
                    font.pixelSize: root.captionSize
                    font.bold: true
                }

                MouseArea {
                    id: bulkMouse
                    Accessible.role: Accessible.Button
                    Accessible.name: "Pause or resume all transfers"
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (!root.core) return
                        if (root.core.anyActiveTransfer) root.core.pauseAll()
                        else root.core.resumeAll()
                    }
                }
            }

            Rectangle {
                id: ejectBtn
                Layout.fillWidth: true
                visible: root.core && root.core.showEject
                enabled: root.core && !root.core.ejecting && !root.core.actionBusy
                opacity: enabled ? 1.0 : 0.5
                implicitHeight: ejectLabel.implicitHeight + 16
                radius: root.chipRadius
                color: ejectMouse.containsMouse && enabled ? root.hoverBgColor : root.surfaceFaintColor
                border.width: 1
                border.color: root.borderColor

                Text {
                    id: ejectLabel
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    text: root.core
                        ? (root.core.ejecting ? root.core.tr("action.ejecting") : root.core.fmt("action.eject", root.core.driveLabel))
                        : ""
                    color: root.textColor
                    font.family: root.fontFamily
                    font.pixelSize: root.captionSize
                    font.bold: true
                }

                MouseArea {
                    id: ejectMouse
                    Accessible.role: Accessible.Button
                    Accessible.name: "Eject drive"
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: ejectBtn.enabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: if (root.core) root.core.eject()
                }
            }

            Rectangle {
                id: openBtn
                Layout.fillWidth: true
                implicitHeight: openLabel.implicitHeight + 16
                radius: root.chipRadius
                color: openMouse.containsMouse ? root.hoverBgColor : root.surfaceFaintColor
                border.width: 1
                border.color: root.borderColor

                Text {
                    id: openLabel
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    text: root.core ? root.core.tr("action.openEcho") : "Open Echo"
                    color: root.textColor
                    font.family: root.fontFamily
                    font.pixelSize: root.captionSize
                    font.bold: true
                }

                MouseArea {
                    id: openMouse
                    Accessible.role: Accessible.Button
                    Accessible.name: "Open Echo"
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: if (root.core) root.core.open()
                }
            }
        }
    }
}
