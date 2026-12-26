import QtQuick
import QtQuick.Window

// One set of line icons on a 16 x 16 grid, so every button has the same
// weight; text glyphs differ per font and sit off centre.
Item {
    id: root

    property string name: ""
    property color color: "#ffffff"
    property real size: 16

    readonly property var paths: ({
        "pause": "M5.5 3.5 L5.5 12.5 M10.5 3.5 L10.5 12.5",
        "play": "M5 3.5 L12.5 8 L5 12.5 Z",
        "folder": "M2 12.5 L2 3.5 L6 3.5 L7.7 5.5 L14 5.5 L14 12.5 Z",
        "search": "M11 7 A4 4 0 1 1 3 7 A4 4 0 1 1 11 7 M10 10 L13.5 13.5",
        "info": "M14 8 A6 6 0 1 1 2 8 A6 6 0 1 1 14 8 M8 7.5 L8 11 M8 5 L8 5.1",
        "eject": "M3.5 9 L8 3.5 L12.5 9 Z M3.5 12.5 L12.5 12.5",
        "close": "M4 4 L12 12 M12 4 L4 12",
        "plus": "M8 3 L8 13 M3 8 L13 8",
        "minus": "M3 8 L13 8",
        "chevron": "M4 6 L8 10 L12 6",
        "trash": "M3.5 4.5 L12.5 4.5 M6 4.5 L6 2.8 L10 2.8 L10 4.5 M4.8 4.5 L5.3 13 L10.7 13 L11.2 4.5 M6.8 7 L6.8 10.8 M9.2 7 L9.2 10.8",
        "settings": "M10,8A2,2,0,1,0,6,8A2,2,0,1,0,10,8M12.5,8A4.5,4.5,0,1,0,3.5,8A4.5,4.5,0,1,0,12.5,8M8,3.5V1.5M8,12.5V14.5M3.5,8H1.5M12.5,8H14.5M4.8,4.8L3.4,3.4M11.2,4.8L12.6,3.4M4.8,11.2L3.4,12.6M11.2,11.2L12.6,12.6"
    })

    readonly property real dpr: root.Window.window ? Math.max(1, root.Window.window.devicePixelRatio) : 1
    readonly property string rgbVal: "rgb(" + Math.round(root.color.r * 255) + "," + Math.round(root.color.g * 255) + "," + Math.round(root.color.b * 255) + ")"
    readonly property string alphaVal: root.color.a.toFixed(3)
    readonly property string svgPath: root.paths[root.name] !== undefined ? root.paths[root.name] : ""
    readonly property string strokeW: root.name === "pause" ? "2.4" : "1.5"
    readonly property string fillAttrs: root.name === "play" ? ("fill='" + root.rgbVal + "' fill-opacity='" + root.alphaVal + "'") : "fill='none'"

    implicitWidth: size
    implicitHeight: size

    Image {
        anchors.fill: parent
        smooth: true
        mipmap: false
        fillMode: Image.PreserveAspectFit
        sourceSize: Qt.size(Math.ceil(root.size * root.dpr), Math.ceil(root.size * root.dpr))
        source: root.svgPath.length > 0
                ? "data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'>"
                  + "<path d='" + root.svgPath + "' " + root.fillAttrs + " stroke='" + root.rgbVal
                  + "' stroke-opacity='" + root.alphaVal
                  + "' stroke-width='" + root.strokeW + "' stroke-linecap='round' stroke-linejoin='round'/></svg>"
                : ""
    }
}
