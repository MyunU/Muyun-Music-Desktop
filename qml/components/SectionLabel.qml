import QtQuick
import QtQuick.Layouts

// 侧边栏分组标题（可带新增按钮）
Item {
    id: sec
    property string text: ""
    signal addClicked()

    Layout.fillWidth: true
    Layout.preferredHeight: 30
    Layout.topMargin: 10

    Text {
        anchors.left: parent.left
        anchors.leftMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        text: sec.text
        color: theme.subTextColor
        font.pixelSize: 11
        font.bold: true
        font.letterSpacing: 1
        opacity: 0.85
    }

    Rectangle {
        id: plusBg
        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        width: 22
        height: 22
        radius: 11
        color: plusHover.containsMouse ? theme.hoverColor : "transparent"
        Behavior on color { ColorAnimation { duration: 110 } }

        Icon {
            anchors.centerIn: parent
            name: "plus"
            iconSize: 13
            iconColor: plusHover.containsMouse ? theme.accentColor : theme.subTextColor
            Behavior on iconColor { ColorAnimation { duration: 110 } }
        }

        MouseArea {
            id: plusHover
            anchors.fill: parent
            anchors.margins: -4
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: sec.addClicked()
        }
    }
}
