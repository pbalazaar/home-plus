import QtQuick 2.4

// Leave a dark band between the white button and its white outline, including over bright video.
Rectangle {
    property real corner: 28
    property int spread: 10
    anchors.fill: parent
    anchors.margins: -spread
    radius: corner + spread
    color: "transparent"
    border.width: Math.ceil(spread / 2)
    border.color: "white"
    Rectangle {
        anchors.fill: parent
        anchors.margins: parent.border.width
        radius: parent.radius - parent.border.width
        color: "transparent"
        border.width: parent.spread - parent.border.width
        border.color: "#07090e"
    }
}
