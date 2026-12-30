pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Shapes

Item {
    id: root

    property color strokeColor: "#ffffff"
    property real iconSize: 14
    property bool showAlertSlash: false

    implicitWidth: iconSize
    implicitHeight: iconSize
    width: iconSize
    height: iconSize

    Shape {
        id: echoShape
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        opacity: root.showAlertSlash ? 0.48 : 1.0

        transform: Scale {
            xScale: root.width / 24.0
            yScale: root.height / 24.0
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.strokeColor
            strokeWidth: 2.6
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            PathMove { x: 12; y: 2.5 }
            PathLine { x: 12; y: 12.2 }
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.strokeColor
            strokeWidth: 2.6
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            PathMove { x: 8.2; y: 8.7 }
            PathLine { x: 12; y: 12.5 }
            PathLine { x: 15.8; y: 8.7 }
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.strokeColor
            strokeWidth: 2.6
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            PathMove { x: 3.5; y: 13.8 }
            PathArc {
                x: 20.5
                y: 13.8
                radiusX: 11.5
                radiusY: 11.5
                useLargeArc: false
                direction: PathArc.Counterclockwise
            }
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.strokeColor
            strokeWidth: 2.6
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            PathMove { x: 7.5; y: 19.6 }
            PathArc {
                x: 16.5
                y: 19.6
                radiusX: 7.5
                radiusY: 7.5
                useLargeArc: false
                direction: PathArc.Counterclockwise
            }
        }
    }

    Shape {
        id: slashShape
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        visible: root.showAlertSlash

        transform: Scale {
            xScale: root.width / 24.0
            yScale: root.height / 24.0
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.strokeColor
            strokeWidth: 2.4
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            PathMove { x: 4; y: 20 }
            PathLine { x: 20; y: 4 }
        }
    }
}
