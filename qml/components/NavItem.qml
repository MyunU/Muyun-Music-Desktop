import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 侧边栏导航项
Rectangle {
    id: item
    property string icon: ""
    property string label: ""
    property bool active: false
    property int count: -1
    property bool deletable: false   // 显示 hover 删除按钮（歌单用）
    property bool hovered: false     // 整项 hover 状态（独立维护，避免按钮出现即消失的闪烁）
    property bool collapsed: false   // #31-② 折叠模式：只显示图标，label 变 tooltip
    signal clicked()
    signal deleteRequested()

    Layout.fillWidth: true
    Layout.preferredHeight: 40
    radius: 10
    color: (!item.active && item.hovered) ? theme.hoverColor : "transparent"
    Behavior on color { ColorAnimation { duration: 120 } }

    // 选中态：暖色渐变底 + 细描边，比纯色块更有层次
    Rectangle {
        anchors.fill: parent
        radius: parent.radius
        visible: item.active
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop {
                position: 0.0
                color: Qt.rgba(theme.accentColor.r, theme.accentColor.g, theme.accentColor.b, 0.22)
            }
            GradientStop {
                position: 1.0
                color: Qt.rgba(theme.accentColor.r, theme.accentColor.g, theme.accentColor.b, 0.04)
            }
        }
        border.width: 1
        border.color: Qt.rgba(theme.accentColor.r, theme.accentColor.g, theme.accentColor.b, 0.30)
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: item.collapsed ? (parent.width - 17) / 2 : 12
        anchors.rightMargin: 10
        spacing: 10

        Icon {
            name: item.icon
            iconSize: 17
            iconColor: item.active ? theme.accentColor
                     : (item.hovered ? theme.textColor : theme.subTextColor)
            Behavior on iconColor { ColorAnimation { duration: 120 } }
        }
        Text {
            Layout.fillWidth: true
            visible: !item.collapsed
            text: item.label
            color: item.active ? theme.accentColor : theme.textColor
            font.pixelSize: 13
            font.weight: item.active ? Font.DemiBold : Font.Normal
            elide: Text.ElideRight
        }
        // 数量徽章：小胶囊底，比裸数字更精致
        Rectangle {
            visible: !item.collapsed && item.count > 0
            Layout.preferredWidth: Math.max(20, countText.implicitWidth + 12)
            Layout.preferredHeight: 18
            radius: 9
            color: item.active
                   ? Qt.rgba(theme.accentColor.r, theme.accentColor.g, theme.accentColor.b, 0.18)
                   : Qt.rgba(theme.textColor.r, theme.textColor.g, theme.textColor.b, 0.07)
            Text {
                id: countText
                anchors.centerIn: parent
                text: item.count
                color: item.active ? theme.accentColor : theme.subTextColor
                font.pixelSize: 10
            }
        }
    }

    // 折叠时 hover 显示完整名称
    ToolTip.visible: item.collapsed && item.hovered
    ToolTip.delay: 400
    ToolTip.text: item.label

    Rectangle {
        visible: item.active
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        width: 3
        height: 20
        radius: 2
        color: theme.accentColor
    }

    // hover 删除按钮（歌单）
    Rectangle {
        id: delBtn
        visible: item.deletable && item.hovered && !item.collapsed
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        width: 22
        height: 22
        radius: 11
        z: 2
        color: delHover.containsMouse ? theme.accentColor : theme.hoverColor
        Behavior on color { ColorAnimation { duration: 100 } }
        Icon {
            anchors.centerIn: parent
            name: "window-close"
            iconSize: 11
            iconColor: delHover.containsMouse ? "white" : theme.subTextColor
        }
        MouseArea {
            id: delHover
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onEntered: item.hovered = true
            onClicked: item.deleteRequested()
        }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onEntered: item.hovered = true
        onExited: {
            // 鼠标彻底移出整项才隐藏（移入删除按钮时 delHover.onEntered 会保持 true）
            if (!delHover.containsMouse) item.hovered = false
        }
        onClicked: item.clicked()
    }
}
