pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent

// EchoTextField for a name too long for one line: it wraps and grows so that
// all of it shows. It still holds one line of text: Enter accepts, and line
// breaks, pasted ones too, are taken out.
TextArea {
    id: control

    signal accepted()

    readonly property int lineHeight: Math.ceil(metrics.height)

    implicitHeight: Math.max(2 * control.lineHeight, control.contentHeight) + topPadding + bottomPadding
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    leftPadding: 10
    rightPadding: 10
    topPadding: 6
    bottomPadding: 6
    wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
    textFormat: TextEdit.PlainText
    selectByMouse: true

    FontMetrics {
        id: metrics
        font: control.font
    }

    onTextChanged: {
        const one = control.text.replace(/^[\r\n\u2028\u2029]+|[\r\n\u2028\u2029]+$/g, "")
                                .replace(/[\r\n\u2028\u2029]+/g, " ")
        if (one !== control.text) {
            control.text = one
            control.cursorPosition = one.length
        }
    }
    Keys.onReturnPressed: control.accepted()
    Keys.onEnterPressed: control.accepted()
    // A TextArea would type the tab; here it moves on, as in a field.
    Keys.onTabPressed: control.nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason)
    Keys.onBacktabPressed: control.nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason)

    background: Rectangle {
        color: Qt.alpha(Theme.foreground, Theme.light ? 0.04 : 0.06)
        border.color: control.activeFocus ? Theme.accent : Qt.alpha(Theme.foreground, 0.16)
        border.width: control.activeFocus ? 2 : 1
        radius: Math.min(4, Theme.radius)
    }
}
