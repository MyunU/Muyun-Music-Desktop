import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 图标按钮（悬停圆角高亮 + 提示）
Item {
    id: btn
    property string name: ""
    property color iconColor: theme.subTextColor
    property color hoverColor: theme.textColor
    property color hoverBg: theme.hoverColor
    property int hoverRadius: 16
    property int iconSize: 19
    property string tip: ""
    signal clicked()

    // 非 Layout 容器（如 Row）里也要有尺寸：width/height 默认取 implicit*
    implicitWidth: 32
    implicitHeight: 32
    Layout.preferredWidth: 32
    Layout.preferredHeight: 32

    Rectangle {
        anchors.fill: parent
        radius: btn.hoverRadius
        color: mouse.containsMouse ? btn.hoverBg : "transparent"
        Behavior on color { ColorAnimation { duration: 110 } }
    }

    Icon {
        anchors.centerIn: parent
        name: btn.name
        iconSize: btn.iconSize
        iconColor: mouse.containsMouse ? btn.hoverColor : btn.iconColor
        Behavior on iconColor { ColorAnimation { duration: 110 } }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: btn.clicked()
    }

    ToolTip.visible: mouse.containsMouse && btn.tip.length > 0
    ToolTip.text: btn.tip
    ToolTip.delay: 600
}
