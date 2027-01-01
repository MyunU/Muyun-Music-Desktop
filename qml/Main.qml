import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQuick.Window
import "components"

Window {
    id: root
    // 默认尺寸 = 屏幕 84%×87%（对齐用户红框比例），启动时屏幕居中
    //
    // ⚠ x/y **绝对不能**写成 `(Screen.width - width) / 2` 这种带 width 的绑定：
    //   v1.4.0 起窗口可以用鼠标拉边框缩放，而 width 一变 qml 就会把 x 按"居中"重算一遍
    //   → 每拉一像素窗口就往中间弹一下，表现就是"拖左边框时窗口抖得厉害"（用户报的症状）。
    //   v1.3.x 没有边框缩放，这个绑定一直没暴露而已。
    //   这里把默认尺寸提成常量属性，x/y 只依赖常量和屏幕尺寸，跟窗口 resize 彻底脱钩。
    readonly property int defaultW: Math.round(Screen.width * 0.84)
    readonly property int defaultH: Math.round(Screen.height * 0.87)
    width: defaultW
    height: defaultH
    minimumWidth: 820
    minimumHeight: 560
    x: Math.round((Screen.width - defaultW) / 2)
    y: Math.round((Screen.height - defaultH) / 2)
    visible: true
    title: "暮云音乐"
    // 毛玻璃模式：窗口底色全透明，DWM 在窗口背后做模糊（Backdrop），这里只叠一层渐变
    color: theme.windowColor

    // 无边框：只保留自绘标题栏，避免出现「系统窗口套一层 UI」的双重壳
    flags: Qt.Window | Qt.FramelessWindowHint

    // ==================================================================
    // 窗口底：玻璃模式下一层"有光"的渐变（顶部提亮、底部压暗），
    // 让模糊背景不是均匀一片；纯色模式则直接铺 bgColor。
    // ==================================================================
    Rectangle {
        id: windowUnderlay
        anchors.fill: parent
        // 多铺 2px：125% DPI 下窗口的"逻辑高度"常带小数（如 881.6），内容层按整像素取整后
        // 底部/右侧会漏出 1px。那 1px 露的是 DWM 的模糊底（浅色壁纸下就是一条白线），
        // 所以宁可多铺出去被窗口裁掉，也不能少。负 margins = 向外扩。
        anchors.margins: -2
        z: -1
        gradient: Gradient {
            orientation: Gradient.Vertical
            GradientStop { position: 0.0; color: theme.glassSheen }
            GradientStop { position: 0.42; color: theme.glassBaseColor }
            GradientStop { position: 1.0; color: theme.bgDeepColor }
        }
    }

    // ==================================================================
    // 浮岛外侧那 8px 缝隙**什么都不画**：它就是窗口底那层玻璃（和标题栏背后的渐变同色）。
    // 亚克力现在走旧式 SetWindowCompositionAttribute(ACRYLICBLURBEHIND) + 纯 WS_POPUP，
    // 不再补 WS_THICKFRAME → DWM 不再画 1px 描边，也不再需要常驻环带去盖缝隙（旧
    // glassRimBand 环带已删：它在深色模式下是一条 (36,40,48) 的灰黑边）。
    // ==================================================================

    property string currentPage: "home"
    property var songList: []
    property string listTitle: ""
    property string playContextId: ""   // 当前播放上下文（歌单 id / favorites / local / recent）
    property string listBackTarget: "home"   // 点"返回"时回到哪一页（首页 / 歌单广场）
    // #31-②：侧栏折叠（200px ↔ 64px 图标模式）
    property bool sidebarCollapsed: false

    // ==================================================================
    // 全屏 / 最大化：贴边模式。
    // 浮岛布局那 8px 缝隙只在**窗口态**有意义（让玻璃透出壁纸、做圆角）；
    // 一旦铺满屏幕，缝隙和圆角都没有意义（四角会露出壁纸）。所以贴边模式：
    // 缝隙 0、间距 0、圆角 0，卡片描边也关掉（压在屏幕最外沿的 1px 白描边 = 一圈白框）。
    // ==================================================================
    readonly property bool edgeFlush: root.visibility === Window.FullScreen
                                      || root.visibility === Window.Maximized

    // ==================================================================
    // 圆角：窗口外形由系统（DWM）按 8 物理像素裁圆，QML 管不着；
    // 卡片自己画 12（卡片内缩了 8px 缝隙，系统只裁窗口外形，碰不到它）。
    // 外层不再有"染色圈"——实色圈会被看作黑边框，缝隙直接透玻璃。
    // ==================================================================
    readonly property int islandRadius: edgeFlush ? 0 : 12
    readonly property int islandMargin: edgeFlush ? 0 : 8
    readonly property int islandSpacing: edgeFlush ? 0 : 8

    // 当前打开的「在线歌单」（广场/推荐点进来的那张），收藏歌单按钮要用它做键；
    // 切到别的页面/自建歌单时必须清空，否则收藏按钮会挂到不相干的列表上。
    property var onlinePl: null
    // 是否已收藏：绑定里必须掺进 library.playlists，Q_INVOKABLE 方法自己不会重算（QML 老坑）
    readonly property bool onlinePlCollected: {
        var _n = library.playlists.length
        return root.onlinePl !== null
               && library.isPlaylistCollected(String(root.onlinePl.platform || home.platform),
                                              String(root.onlinePl.id))
    }

    // 全屏意图位：被别的窗（舞台窗、桌面歌词置顶窗）压住时 visibility 会失真成 Covered，
    // 只认 root.visibility === Window.FullScreen 就会判错 → 表现为"全屏里 F11/ESC 只进不出"。
    // 与 C++ HotkeyManager::m_wantFull 同一套路（都跟着 visibilityChanged 走）。
    property bool fullScreenOn: false
    property bool _wasMinimized: false   // 刚从任务栏恢复（用于补手动最大化的放置信息）
    onVisibilityChanged: {
        if (root.visibility === Window.FullScreen) root.fullScreenOn = true
        else if (root.visibility === Window.Windowed || root.visibility === Window.Maximized
                 || root.visibility === Window.Minimized) root.fullScreenOn = false
        // 方案②：原生最大化态跟着系统可见性镜像。最小化→从任务栏恢复由 Windows 自己
        // 还原成最大化，不再需要下面那段"补几何"。
        if (root._nativeMax) {
            if (root.visibility === Window.Maximized) root.maximized = true
            else if (root.visibility === Window.Windowed) root.maximized = false
        }
        if (root.visibility === Window.Minimized) {
            root._wasMinimized = true
        } else if (root._wasMinimized) {
            root._wasMinimized = false
            // 仅回退方案①（手动几何最大化）需要补：手动最大化不带 WS_MAXIMIZE 位，
            // 从任务栏恢复时 Windows 按普通尺寸放置 → 补回工作区几何。
            if (root.maximized && !root._nativeMax) {
                root.x = 0; root.y = 0
                root.width = Screen.desktopAvailableWidth
                root.height = Screen.desktopAvailableHeight
                if (typeof frameless !== "undefined") frameless.setMaximizedStyle(true)
            }
        }
        // 最小化/隐藏到托盘时关掉全屏播放页：恢复主窗口时不应自动打开（用户报「恢复后自动打开播放界面」）。
        // 播放页的 visible 不随窗口隐藏而重置，不关掉的话从任务栏/托盘恢复后它还在。
        if (root.visibility === Window.Minimized || root.visibility === Window.Hidden) {
            if (typeof lyricsPage !== "undefined" && lyricsPage.visible)
                lyricsPage.visible = false
        }
    }

    // 最大化：v1.4.0 起改走 Windows 原生机制（FramelessWindow::setNativeMaximized）——
    // IsZoomed() 为真、贴边/任务栏工具/最小化恢复全是系统行为，还原目标也由系统记。
    // 之前的手动赋几何方案①保留为回退（拿不到 HWND 时用）。
    property bool maximized: false
    property bool _nativeMax: false     // 当前是否由原生机制驱动最大化
    onMaximizedChanged: {
        // 原生最大化时 WS_MAXIMIZE 位由系统自己加/摘，再手动动它会互相打架
        if (root._nativeMax) return
        if (typeof frameless !== "undefined")
            frameless.setMaximizedStyle(root.maximized)
    }
    property real _rx: 0
    property real _ry: 0
    property real _rw: 0
    property real _rh: 0
    property bool _saved: false

    /// 回退方案①：手动把窗口铺到工作区并补 WS_MAXIMIZE 位
    function _manualMaximize() {
        if (typeof frameless !== "undefined") frameless.setMaximizedStyle(true)
        if (root.width < Screen.desktopAvailableWidth - 8 || root.height < Screen.desktopAvailableHeight - 8) {
            _rx = root.x; _ry = root.y; _rw = root.width; _rh = root.height; _saved = true
        }
        root.x = 0
        root.y = 0
        root.width = Screen.desktopAvailableWidth
        root.height = Screen.desktopAvailableHeight
        maximized = true
    }
    function _manualRestore() {
        if (_saved) { root.x = _rx; root.y = _ry; root.width = _rw; root.height = _rh }
        else {      // 没存到还原目标（启动即最大化等）→ 回默认尺寸，别让按钮空转
            root.width = Math.round(Screen.width * 0.84)
            root.height = Math.round(Screen.height * 0.87)
            root.x = Math.round((Screen.width - root.width) / 2)
            root.y = Math.round((Screen.height - root.height) / 2)
        }
        if (typeof frameless !== "undefined") frameless.setMaximizedStyle(false)
    }

    function toggleMaximize() {
        // 全屏（F11）里点最大化：先退全屏。绝不能把全屏几何当"还原目标"记下来——
        // 那样下一次"还原"还原到的还是这么大，按钮看着就是"按了没反应"（用户实测）。
        if (root.fullScreenOn) {
            root.toggleFullScreen()
            root.maximized = false
            // ⚠ 退全屏后必须立即恢复几何：showNormal() 只会退回"上次可见状态"
            // （可能仍是最大化尺寸）。不清标志、只赋几何也不行——下次点最大化
            // 走 else 分支再赋工作区几何，窗口本来就那么大 → "按了没反应"。
            if (_saved) { root.x = _rx; root.y = _ry; root.width = _rw; root.height = _rh }
            else {
                root.width = Math.round(Screen.width * 0.84)
                root.height = Math.round(Screen.height * 0.87)
                root.x = Math.round((Screen.width - root.width) / 2)
                root.y = Math.round((Screen.height - root.height) / 2)
            }
            return
        }
        if (maximized) {
            // ⚠ 必须先清标志、再改窗口（方案①下位还在时 Windows 会拒绝改大小，
            // 几何赋值被吞掉 → 点「还原」没反应。v1.1.0 出厂顺序反了，2026-10-04 修）。
            maximized = false
            if (root._nativeMax && typeof frameless !== "undefined"
                    && frameless.setNativeMaximized(false))
                return                       // 原生：系统自己退回最大化前的几何
            root._nativeMax = false
            root._manualRestore()
        } else {
            if (typeof frameless !== "undefined" && frameless.setNativeMaximized(true)) {
                root._nativeMax = true
                maximized = true
                return
            }
            root._manualMaximize()
        }
    }

    // ==================================================================
    // 顶部标题栏（自绘，含窗口控制）
    // ==================================================================
    Rectangle {
        id: titleBar
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 44
        // 玻璃模式下标题栏不再铺一块实色，直接露出窗口渐变（浮岛式布局的一部分）
        color: theme.glass ? "transparent" : theme.panelColor
        z: 10

        // 拖标题栏空白处移动窗口：交给系统级移动，平滑无抖动
        // （手动 root.x += 方式存在事件反馈环路，拖动会抖动/撕裂）
        // 注意：不能"一按下就 startSystemMove"——系统移动是模态循环，会把双击的第二下
        // 吞掉，双击标题栏就没反应了。改成拖动超过 4px 才进系统移动，双击照常命中。
        MouseArea {
            id: titleDrag
            anchors.fill: parent
            property real pressX: 0
            property real pressY: 0
            property bool moving: false
            onPressed: function (mouse) {
                titleDrag.pressX = mouse.x
                titleDrag.pressY = mouse.y
                titleDrag.moving = false
            }
            onPositionChanged: function (mouse) {
                if (!pressed || titleDrag.moving) return
                if (Math.abs(mouse.x - titleDrag.pressX) <= 4 && Math.abs(mouse.y - titleDrag.pressY) <= 4)
                    return
                titleDrag.moving = true
                root.startSystemMove()
            }
            onDoubleClicked: root.toggleMaximize()
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 16
            anchors.rightMargin: 8
            spacing: 10

            Image {
                source: "qrc:/resources/app.svg"
                sourceSize.width: 22
                sourceSize.height: 22
                width: 22
                height: 22
                fillMode: Image.PreserveAspectFit
                smooth: true
            }
            Text {
                text: "暮云音乐"
                color: theme.textColor
                font.pixelSize: 13
                font.bold: true
            }
            Item { Layout.fillWidth: true }

            // 窗口控制（全屏按钮已移除——F11 是音乐软件惯例，且热键已走系统级注册）
            IconButton {
                name: "window-min"
                iconSize: 15
                hoverRadius: 8
                Layout.preferredWidth: 36
                Layout.preferredHeight: 28
                // 根因修复（2026-11-01）：showMinimized() 走 SW_MINIMIZE（不激活），任务栏
                // 恢复时"先激活仍在图标位置的窗口再还原"，DWM 把系统标题栏烤进表面，左上角
                // 留"暮云音乐"白框。改走 FramelessWindow::minimizeWindow（SW_SHOWMINIMIZED，
                // 最小化并激活），恢复按正常顺序，白框不再产生。
                onClicked: frameless.minimizeWindow()
            }
            IconButton {
                name: root.maximized ? "window-restore" : "window-max"   // 已最大化时给"还原"图标，别让人以为按错了
                iconSize: 13
                hoverRadius: 8
                Layout.preferredWidth: 36
                Layout.preferredHeight: 28
                onClicked: root.toggleMaximize()
            }
            IconButton {
                name: "window-close"
                iconSize: 14
                hoverColor: "white"
                hoverBg: "#e81123"
                hoverRadius: 8
                Layout.preferredWidth: 36
                Layout.preferredHeight: 28
                // 走 onClosing：按用户设置分流（询问/最小化到托盘/直接退出）
                onClicked: root.close()
            }
        }

        // 标题栏底部分隔线（玻璃模式下只留一道极淡的细白线）
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: theme.borderColor
            opacity: theme.glass ? 0.35 : 0.6
        }
    }

    // ==================================================================
    // 主体：侧边栏 + 右侧
    // ==================================================================
    RowLayout {
        anchors.top: titleBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        // 浮岛布局：左右下各留 8px，露出窗口底渐变，面板之间靠间距分隔（不再靠分隔线）
        // 全屏/最大化时贴边（见 root.edgeFlush）
        anchors.margins: root.islandMargin
        anchors.topMargin: 0
        spacing: root.islandSpacing

        // ------------------ 侧边栏 ------------------
        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: root.sidebarCollapsed ? 64 : 200
            // #31-②：折叠/展开平滑过渡
            Behavior on Layout.preferredWidth { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            radius: root.islandRadius
            color: theme.glass ? theme.cardColor : theme.panelColor
            // 贴边态卡片是压在屏幕最外沿上的，这时 1px 描边就是屏幕边上一圈"白框"
            border.width: (theme.glass && !root.edgeFlush) ? 1 : 0
            border.color: theme.borderColor

            // 极淡的竖向光泽：顶部提亮、底部压暗，让侧栏看起来像一块有厚度的玻璃
            Rectangle {
                anchors.fill: parent
                radius: parent.radius
                gradient: Gradient {
                    orientation: Gradient.Vertical
                    GradientStop { position: 0.0; color: Qt.rgba(1, 1, 1, 0.045) }
                    GradientStop { position: 0.4; color: "transparent" }
                    GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.05) }
                }
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: root.sidebarCollapsed ? 6 : 12
                spacing: 2

                NavItem { icon: "home"; label: "主页";     active: root.currentPage === "home";           onClicked: goPage("home"); collapsed: root.sidebarCollapsed }
                NavItem { icon: "music"; label: "本地音乐"; active: root.currentPage === "local";          onClicked: goPage("local"); collapsed: root.sidebarCollapsed }

                SectionLabel { text: "收藏"; visible: !root.sidebarCollapsed }
                NavItem { icon: "heart"; label: "收藏"; count: library.favorites.length; active: root.currentPage === "favorites"; onClicked: goPage("favorites"); collapsed: root.sidebarCollapsed }
                NavItem { icon: "clock"; label: "最近播放"; active: root.currentPage === "recent";         onClicked: goPage("recent"); collapsed: root.sidebarCollapsed }

                SectionLabel {
                    text: "歌单"
                    visible: !root.sidebarCollapsed
                    onAddClicked: newPlaylistDialog.open()
                }
                Repeater {
                    model: library.playlists
                    delegate: NavItem {
                        required property var modelData
                        icon: "play-list"
                        label: modelData.name
                        active: root.currentPage === "playlistDetail" && root.playContextId === modelData.id
                        deletable: true
                        collapsed: root.sidebarCollapsed
                        onClicked: goPlaylist(modelData.id, modelData.name)
                        onDeleteRequested: {
                            deletePlaylistDialog.pendingId = modelData.id
                            deletePlaylistDialog.pendingName = modelData.name
                            deletePlaylistDialog.open()
                        }
                    }
                }

                Item { Layout.fillHeight: true }

                // #31-②：折叠/展开按钮（固定底部）
                NavItem {
                    icon: root.sidebarCollapsed ? "chevron-right" : "chevron-left"
                    label: root.sidebarCollapsed ? "展开侧栏" : "收起侧栏"
                    collapsed: root.sidebarCollapsed
                    onClicked: root.sidebarCollapsed = !root.sidebarCollapsed
                }
            }

            // 玻璃模式下侧栏是"浮岛"，靠间距分区；纯色模式才补一道竖线
            Rectangle {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1
                color: theme.borderColor
                opacity: 0.6
                visible: !theme.glass
            }
        }

        // ------------------ 右侧 ------------------
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: root.islandSpacing

            // ========== 顶栏 ==========
            // z:10 让搜索联想/热搜下拉（顶栏子元素、悬浮超出顶栏高度）
            // 绘制在下方内容区之上，否则会被后声明的 StackLayout 内容盖住
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 56
                radius: root.islandRadius
                color: theme.glass ? theme.cardColor : theme.panelColor
                border.width: (theme.glass && !root.edgeFlush) ? 1 : 0
                border.color: theme.borderColor
                z: 10

                // 顶部微光，与侧栏/播放条保持同一材质语言
                Rectangle {
                    anchors.fill: parent
                    radius: parent.radius
                    gradient: Gradient {
                        orientation: Gradient.Vertical
                        GradientStop { position: 0.0; color: Qt.rgba(1, 1, 1, 0.045) }
                        GradientStop { position: 0.55; color: "transparent" }
                    }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    spacing: 10

                    // 平台选择
                    ComboBox {
                        id: platformBox
                        Layout.preferredWidth: 100
                        Layout.preferredHeight: 34
                        model: ["全部平台"]
                        HoverHandler { id: platformHover }
                        function syncFromPlatform() {
                            var opts = searcher.platformOptions()
                            var want = searcher.platform.length === 0 ? "all" : searcher.platform
                            for (var j = 0; j < opts.length; j++)
                                if (opts[j].id === want) { platformBox.currentIndex = j; break }
                        }
                        Component.onCompleted: {
                            var names = ["全部平台"]
                            var opts = searcher.platformOptions()
                            for (var i = 1; i < opts.length; i++) names.push(opts[i].name)
                            platformBox.model = names
                            syncFromPlatform()   // 恢复上次记录的平台
                        }
                        onCurrentTextChanged: {
                            var opts = searcher.platformOptions()
                            for (var i = 0; i < opts.length; i++) {
                                if (opts[i].name === currentText) {
                                    searcher.platform = (opts[i].id === "all") ? "" : opts[i].id
                                    return
                                }
                            }
                        }
                        contentItem: Text {
                            text: platformBox.currentText
                            color: platformHover.hovered || platformBox.popup.visible
                                   ? theme.textColor : theme.subTextColor
                            font.pixelSize: 12
                            leftPadding: 12
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                            Behavior on color { ColorAnimation { duration: 120 } }
                        }
                        background: Rectangle {
                            radius: 17
                            color: platformBox.popup.visible ? theme.hoverColor : theme.bgColor
                            border.color: platformBox.popup.visible ? theme.accentColor
                                        : (platformHover.hovered ? theme.subTextColor : theme.borderColor)
                            border.width: 1
                            Behavior on border.color { ColorAnimation { duration: 120 } }
                        }
                        indicator: Icon {
                            x: platformBox.width - 24
                            y: platformBox.height / 2 - height / 2
                            name: "chevron-down"
                            iconSize: 11
                            iconColor: platformHover.hovered ? theme.textColor : theme.subTextColor
                            Behavior on iconColor { ColorAnimation { duration: 120 } }
                        }
                    }

                    // 搜索框
                    Rectangle {
                        id: searchBox
                        Layout.preferredWidth: 320
                        Layout.preferredHeight: 34
                        radius: 17
                        // #31-①：hover 描边提亮、聚焦时浅 accent 底 + accent 描边
                        color: searchInput.activeFocus
                               ? Qt.rgba(theme.accentColor.r, theme.accentColor.g,
                                         theme.accentColor.b, 0.07)
                               : theme.bgColor
                        border.color: searchInput.activeFocus ? theme.accentColor
                                     : (searchHover.containsMouse ? theme.subTextColor : theme.borderColor)
                        border.width: 1
                        Behavior on border.color { ColorAnimation { duration: 120 } }

                        // 聚焦光晕（描边外一圈极淡 accent，提示当前焦点）
                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: -3
                            radius: parent.radius + 3
                            color: "transparent"
                            border.width: 2
                            border.color: Qt.rgba(theme.accentColor.r, theme.accentColor.g,
                                                  theme.accentColor.b, 0.22)
                            visible: searchInput.activeFocus
                            z: -1
                        }

                        // hover 检测（声明在 RowLayout 之前 → 处于下层，不拦截 TextInput 点击）
                        MouseArea {
                            id: searchHover
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.IBeamCursor
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 12
                            spacing: 8
                            Icon {
                                name: "search"
                                iconSize: 15
                                iconColor: (searchInput.activeFocus || searchInput.text.length > 0)
                                           ? theme.accentColor : theme.subTextColor
                            }
                            TextInput {
                                id: searchInput
                                objectName: "searchInputObj"      // 自检用（--test-ime：文本框焦点基线）
                                Layout.fillWidth: true
                                verticalAlignment: Text.AlignVCenter
                                color: theme.textColor
                                font.pixelSize: 12
                                clip: true
                                selectByMouse: true
                                onAccepted: doSearch(text)
                                onTextEdited: {
                                    suggestTimer.restart()
                                    // 清空输入只清联想，**不清搜索结果**（结果属于上一次查询，
                                    // 一键删除输入词不应让整页结果消失）
                                    if (text.length === 0) searcher.suggest("")
                                }
                                Text {
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: "搜索歌曲、歌手、专辑..."
                                    color: theme.subTextColor
                                    font.pixelSize: 12
                                    // 输入法预编辑期间（拼音未上屏）也要隐藏，避免与预编辑字母重叠
                                    visible: searchInput.text.length === 0
                                             && searchInput.preeditText.length === 0
                                }
                            }
                            // #31-①：清除按钮（有输入时显示，只清输入与联想，不清搜索结果）
                            Rectangle {
                                id: searchClear
                                visible: searchInput.text.length > 0
                                width: 16
                                height: 16
                                radius: 8
                                color: searchClearMa.containsMouse ? theme.hoverColor : "transparent"
                                Icon {
                                    anchors.centerIn: parent
                                    name: "window-close"
                                    iconSize: 9
                                    iconColor: theme.subTextColor
                                }
                                MouseArea {
                                    id: searchClearMa
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        searchInput.text = ""
                                        searchInput.focus = true
                                        searcher.suggest("")
                                    }
                                }
                            }
                            // 防抖：停止输入 300ms 后请求联想
                            Timer {
                                id: suggestTimer
                                interval: 300
                                onTriggered: {
                                    if (searchInput.text.length > 0)
                                        searcher.suggest(searchInput.text)
                                }
                            }
                        }

                        // 联想 / 热搜下拉（搜索框子元素，天然贴其正下方；父项不裁剪可悬浮）
                        // 热搜模式左右分栏：热搜歌曲 | 热搜歌手；联想模式单栏
                        // v1.3.0 UI 改良：圆角 14 + 顶部高亮线 + 间距优化 + 序号徽章 + hover 柔和
                        Rectangle {
                            id: searchDrop
                            visible: searchInput.activeFocus
                            width: searchInput.text.length > 0 ? 320 : 540
                            height: dropContent.height + 16
                            anchors.top: parent.bottom
                            anchors.topMargin: 8
                            anchors.left: parent.left
                            radius: 14
                            color: theme.cardColor
                            border.color: theme.borderColor
                            border.width: 1
                            z: 999
                            // 顶部高亮线（accent 色，2px，给下拉"轻盈感"）
                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.leftMargin: 14
                                anchors.rightMargin: 14
                                anchors.top: parent.top
                                height: 2
                                radius: 1
                                color: theme.accentColor
                                opacity: 0.6
                            }

                            ColumnLayout {
                                id: dropContent
                                width: parent.width - 12
                                x: 6
                                y: 6
                                spacing: 0

                                // ---------- 联想模式（单栏） ----------
                                Text {
                                    visible: searchInput.text.length > 0
                                    text: "搜索联想"
                                    color: theme.subTextColor
                                    font.pixelSize: 11
                                    font.letterSpacing: 1.5
                                    Layout.leftMargin: 12
                                    Layout.topMargin: 8
                                    Layout.bottomMargin: 6
                                }
                                Repeater {
                                    model: searchInput.text.length > 0 ? searcher.suggestions : []
                                    delegate: Item {
                                        id: sugItem
                                        required property var modelData
                                        Layout.fillWidth: true
                                        height: 38
                                        Rectangle {
                                            anchors.fill: parent
                                            anchors.leftMargin: 4
                                            anchors.rightMargin: 4
                                            anchors.topMargin: 3
                                            anchors.bottomMargin: 3
                                            radius: 8
                                            color: sugHover.containsMouse ? "#14ffffff" : "transparent"
                                            Behavior on color { ColorAnimation { duration: 120 } }
                                        }
                                        RowLayout {
                                            anchors.fill: parent
                                            anchors.leftMargin: 14
                                            anchors.rightMargin: 14
                                            spacing: 10
                                            Icon {
                                                name: "search"
                                                iconSize: 14
                                                iconColor: sugHover.containsMouse ? theme.accentColor : theme.subTextColor
                                                Behavior on iconColor { ColorAnimation { duration: 120 } }
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                text: modelData
                                                color: sugHover.containsMouse ? theme.textColor : "#e0e4eb"
                                                font.pixelSize: 13
                                                font.weight: sugHover.containsMouse ? Font.Medium : Font.Normal
                                                elide: Text.ElideRight
                                                Behavior on color { ColorAnimation { duration: 120 } }
                                            }
                                        }
                                        MouseArea {
                                            id: sugHover
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                searchInput.focus = false
                                                doSearch(modelData)
                                            }
                                        }
                                    }
                                }
                                Text {
                                    visible: searchInput.text.length > 0 && searcher.suggestions.length === 0
                                    text: "无匹配联想"
                                    color: theme.subTextColor
                                    font.pixelSize: 12
                                    Layout.leftMargin: 14
                                    Layout.topMargin: 10
                                    Layout.bottomMargin: 10
                                    font.italic: true
                                }

                                // ---------- 历史搜索（下拉框内，热搜上方，自动换行） ----------
                                RowLayout {
                                    visible: searchInput.text.length === 0 && searcher.searchHistory.length > 0
                                    Layout.preferredWidth: 496
                                    Layout.topMargin: 6
                                    Layout.leftMargin: 8
                                    spacing: 6

                                    Text {
                                        text: "历史搜索"
                                        color: theme.subTextColor
                                        font.pixelSize: 11
                                    }
                                    Item { Layout.fillWidth: true }
                                    Text {
                                        text: "清空"
                                        color: theme.subTextColor
                                        font.pixelSize: 11
                                        MouseArea {
                                            hoverEnabled: true
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: searcher.clearHistory()
                                        }
                                    }
                                }
                                Flow {
                                    visible: searchInput.text.length === 0 && searcher.searchHistory.length > 0
                                    Layout.preferredWidth: 496
                                    Layout.leftMargin: 8
                                    Layout.bottomMargin: 6
                                    spacing: 6
                                    Repeater {
                                        model: searcher.searchHistory
                                        delegate: Rectangle {
                                            required property var modelData
                                            height: 22
                                            // 宽度按文字自然宽度，最长 200（implicitWidth 才是未省略的自然宽度）
                                            width: Math.min(historyTagText.implicitWidth + 16, 200)
                                            radius: 11
                                            color: theme.bgColor
                                            border.color: theme.borderColor
                                            border.width: 1
                                            clip: true      // 兜底：万一仍溢出也不串到相邻标签
                                            Text {
                                                id: historyTagText
                                                anchors.centerIn: parent
                                                // ⚠ 必须给 Text 限宽，否则 elide 不生效：
                                                //   长歌名会按全宽渲染，溢出标签背景并压到相邻标签上
                                                width: Math.min(implicitWidth, 184)
                                                text: modelData
                                                color: theme.textColor
                                                font.pixelSize: 11
                                                elide: Text.ElideRight
                                                maximumLineCount: 1
                                            }
                                            MouseArea {
                                                hoverEnabled: true
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: {
                                                    searchInput.focus = false
                                                    doSearch(modelData)
                                                }
                                            }
                                        }
                                    }
                                }

                                // ---------- 热搜模式（左右分栏） ----------
                                RowLayout {
                                    visible: searchInput.text.length === 0
                                    Layout.fillWidth: true
                                    Layout.topMargin: 8
                                    Layout.bottomMargin: 6
                                    Layout.leftMargin: 12
                                    Layout.rightMargin: 12
                                    spacing: 0

                                    RowLayout {
                                        spacing: 6
                                        Icon { name: "search"; iconSize: 12; iconColor: theme.accentColor }
                                        Text {
                                            text: "热搜歌曲"
                                            color: theme.accentColor
                                            font.pixelSize: 12
                                            font.bold: true
                                            font.letterSpacing: 1
                                        }
                                        Rectangle { Layout.fillWidth: true; height: 1; color: theme.borderColor; opacity: 0.4 }
                                    }
                                    Item { Layout.fillWidth: true }
                                    RowLayout {
                                        spacing: 6
                                        Icon { name: "mic"; iconSize: 12; iconColor: theme.accentColor }
                                        Text {
                                            text: "热搜歌手"
                                            color: theme.accentColor
                                            font.pixelSize: 12
                                            font.bold: true
                                            font.letterSpacing: 1
                                        }
                                        Rectangle { Layout.fillWidth: true; height: 1; color: theme.borderColor; opacity: 0.4 }
                                    }
                                }
                                RowLayout {
                                    visible: searchInput.text.length === 0
                                    Layout.fillWidth: true
                                    spacing: 8

                                    // 左：热搜歌曲（词 + 歌名·歌手）
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        Layout.minimumWidth: 200
                                        spacing: 0
                                        Repeater {
                                            model: searcher.hotSongs.slice(0, 10)
                                            delegate: Item {
                                                id: hotSongItem
                                                required property var modelData
                                                required property int index
                                                Layout.fillWidth: true
                                                height: 40
                                                Rectangle {
                                                    anchors.fill: parent
                                                    anchors.leftMargin: 4
                                                    anchors.rightMargin: 4
                                                    anchors.topMargin: 3
                                                    anchors.bottomMargin: 3
                                                    radius: 8
                                                    color: hotSongHover.containsMouse ? "#14ffffff" : "transparent"
                                                    Behavior on color { ColorAnimation { duration: 120 } }
                                                }
                                                RowLayout {
                                                    anchors.fill: parent
                                                    anchors.leftMargin: 12
                                                    anchors.rightMargin: 10
                                                    spacing: 10
                                                    // 序号徽章（前3名高亮）
                                                    Rectangle {
                                                        width: 22
                                                        height: 22
                                                        radius: 11
                                                        color: hotSongItem.index < 3 ? theme.accentColor : "#1a2230"
                                                        opacity: hotSongItem.index >= 3 ? 0.55 : 1
                                                        Text {
                                                            anchors.centerIn: parent
                                                            text: String(hotSongItem.index + 1)
                                                            color: hotSongItem.index < 3 ? "#ffffff" : theme.subTextColor
                                                            font.pixelSize: 10
                                                            font.bold: true
                                                        }
                                                    }
                                                    ColumnLayout {
                                                        Layout.fillWidth: true
                                                        spacing: 1
                                                        Text {
                                                            Layout.fillWidth: true
                                                            text: hotSongItem.modelData.name
                                                                  || hotSongItem.modelData.word || ""
                                                            color: hotSongHover.containsMouse ? theme.textColor : "#e0e4eb"
                                                            font.pixelSize: 12
                                                            font.weight: hotSongHover.containsMouse ? Font.Medium : Font.Normal
                                                            elide: Text.ElideRight
                                                            Behavior on color { ColorAnimation { duration: 120 } }
                                                        }
                                                        Text {
                                                            Layout.fillWidth: true
                                                            visible: (hotSongItem.modelData.artist || "") !== ""
                                                            text: hotSongItem.modelData.artist
                                                            color: theme.subTextColor
                                                            font.pixelSize: 10
                                                            elide: Text.ElideRight
                                                        }
                                                    }
                                                }
                                                MouseArea {
                                                    id: hotSongHover
                                                    anchors.fill: parent
                                                    hoverEnabled: true
                                                    cursorShape: Qt.PointingHandCursor
                                                    onClicked: {
                                                        searchInput.focus = false
                                                        doSearch(hotSongItem.modelData.word
                                                                 || hotSongItem.modelData.name)
                                                    }
                                                }
                                            }
                                        }
                                        Text {
                                            visible: searcher.hotSongs.length === 0
                                            text: "加载热搜中..."
                                            color: theme.subTextColor
                                            font.pixelSize: 12
                                            Layout.margins: 10
                                        }
                                    }

                                    // 分隔线
                                    Rectangle {
                                        visible: searchInput.text.length === 0
                                        Layout.preferredWidth: 1
                                        Layout.fillHeight: true
                                        Layout.topMargin: 4
                                        Layout.bottomMargin: 4
                                        color: theme.borderColor
                                    }

                                    // 右：热搜歌手（头像 + 名字）
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        Layout.minimumWidth: 140
                                        spacing: 0
                                        Repeater {
                                            model: searcher.topArtists.slice(0, 10)
                                            delegate: Item {
                                                id: hotArtistItem
                                                required property var modelData
                                                required property int index
                                                Layout.fillWidth: true
                                                height: 40
                                                Rectangle {
                                                    anchors.fill: parent
                                                    anchors.leftMargin: 4
                                                    anchors.rightMargin: 4
                                                    anchors.topMargin: 3
                                                    anchors.bottomMargin: 3
                                                    radius: 8
                                                    color: hotArtistHover.containsMouse ? "#14ffffff" : "transparent"
                                                    Behavior on color { ColorAnimation { duration: 120 } }
                                                }
                                                RowLayout {
                                                    anchors.fill: parent
                                                    anchors.leftMargin: 12
                                                    anchors.rightMargin: 10
                                                    spacing: 10
                                                    // 头像（圆形，前3名高亮边框）
                                                    Rectangle {
                                                        Layout.preferredWidth: 28
                                                        Layout.preferredHeight: 28
                                                        radius: 14
                                                        clip: true
                                                        color: theme.cardColor
                                                        border.width: hotArtistItem.index < 3 ? 1 : 0
                                                        border.color: hotArtistItem.index < 3 ? theme.accentColor : "transparent"
                                                        Image {
                                                            anchors.fill: parent
                                                            anchors.margins: 1
                                                            source: hotArtistItem.modelData.avatar || ""
                                                            sourceSize: Qt.size(80, 80)
                                                            fillMode: Image.PreserveAspectCrop
                                                            asynchronous: true
                                                            visible: status === Image.Ready
                                                        }
                                                        Icon {
                                                            anchors.centerIn: parent
                                                            name: "mic"
                                                            iconSize: 12
                                                            iconColor: theme.subTextColor
                                                            visible: !(hotArtistItem.modelData.avatar || "")
                                                        }
                                                    }
                                                    Text {
                                                        Layout.fillWidth: true
                                                        text: hotArtistItem.modelData.name || ""
                                                        color: hotArtistHover.containsMouse ? theme.textColor : "#e0e4eb"
                                                        font.pixelSize: 12
                                                        font.weight: hotArtistHover.containsMouse ? Font.Medium : Font.Normal
                                                        elide: Text.ElideRight
                                                        Behavior on color { ColorAnimation { duration: 120 } }
                                                    }
                                                }
                                                MouseArea {
                                                    id: hotArtistHover
                                                    anchors.fill: parent
                                                    hoverEnabled: true
                                                    cursorShape: Qt.PointingHandCursor
                                                    onClicked: {
                                                        searchInput.focus = false
                                                        doSearch(hotArtistItem.modelData.name)
                                                    }
                                                }
                                            }
                                        }
                                        Text {
                                            visible: searcher.topArtists.length === 0
                                            text: "加载歌手中..."
                                            color: theme.subTextColor
                                            font.pixelSize: 12
                                            Layout.margins: 10
                                        }
                                    }
                                }
                            }
                            // 统一拦截滚轮，防止穿透到下层歌单界面
                            // 写法同 CommentsPanel：吃 wheel、放行点击（含下层内容）
                            MouseArea {
                                anchors.fill: parent
                                propagateComposedEvents: true
                                onWheel: wheel.accepted = true
                                onPressed: mouse.accepted = false
                                onReleased: mouse.accepted = false
                            }
                        }
                    }

                    // 顶栏歌词显示（#13：从播放条搬到搜索框右侧）
                    // ⚠ 只要有歌就常驻可点（用户反馈：没歌词时这块是空的、点不动没法重载歌词）；
                    //   有歌词显当前行，没歌词显「点击加载歌词」占位引导。点击 = 重新获取歌词（音乐不停）。
                    Item {
                        id: topLyricBox
                        Layout.preferredWidth: 360
                        Layout.maximumWidth: 360
                        Layout.preferredHeight: 40
                        visible: player.currentSong.name.length > 0
                        clip: true
                        Rectangle {
                            anchors.fill: parent
                            radius: 10
                            color: lyricHover.containsMouse ? theme.hoverColor : "transparent"
                            Behavior on color { ColorAnimation { duration: 120 } }
                        }
                        MouseArea {
                            id: lyricHover
                            hoverEnabled: true
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: player.reloadLyric()
                        }
                        ColumnLayout {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            spacing: 1
                            Text {
                                Layout.fillWidth: true
                                text: player.currentLyricText.length > 0
                                      ? player.currentLyricText
                                      : (player.lyricLoading ? "歌词加载中…" : "点击加载歌词")
                                color: player.currentLyricText.length > 0
                                       ? theme.textColor : theme.subTextColor
                                font.pixelSize: 15
                                font.bold: player.currentLyricText.length > 0
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                text: player.currentLyricTranslation
                                color: theme.subTextColor
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                visible: settings.lyricTranslation && player.currentLyricTranslation.length > 0
                            }
                        }
                    }

                    Item { Layout.fillWidth: true }

                    // 右侧功能图标
                    ToolbarIcon { glyph: "clock"; tip: "最近播放"; onClicked: goPage("recent") }
                    ToolbarIcon { glyph: "download"; tip: "下载管理"; onClicked: downloadDrawer.open() }
                    ToolbarIcon { glyph: "cast"; tip: "音源切换"; onClicked: sourceDrawer.open() }
                    Rectangle {
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 18
                        Layout.leftMargin: 2
                        Layout.rightMargin: 2
                        color: theme.borderColor
                    }
                    ToolbarIcon {
                        glyph: theme.dark ? "moon" : "sun"
                        tip: "切换主题"
                        onClicked: theme.dark = !theme.dark
                    }
                    ToolbarIcon { glyph: "gear"; tip: "设置"; onClicked: openSettings() }
                }

                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width; height: 1
                    color: theme.borderColor
                }
            }

            // ========== 内容区 ==========
            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: root.currentPage === "home" ? 0
                            : root.currentPage === "explore" ? 2 : 1

                // ---------- 首页 ----------
                HomePage {
                    id: homePage
                    onPlaylistClicked: function(pl) { openOnlinePlaylist(pl, "home") }
                    onToplistClicked: function(pl) {
                        notify("榜单加载中…")
                        home.loadToplistSongs(home.platform, pl.id, pl.name, false)
                    }
                    onPlayToplist: function(pl) {
                        notify("榜单加载中…")
                        home.loadToplistSongs(home.platform, pl.id, pl.name, true)
                    }
                    onMorePlaylistsClicked: goPage("explore")
                }

                // ---------- 列表页 ----------
                ListPage {
                    id: listPage
                    objectName: "listPageObj"     // 自检用（--test-collect-ui 找它断言）
                    title: root.listTitle
                    songs: root.songList
                    contextId: root.playContextId
                    removable: root.currentPage === "playlistDetail"
                    showFilter: root.currentPage !== "search"   // 搜索页已有顶栏搜索框，不再放页内过滤
                    // 只有"从首页/歌单广场点进来的"榜单和在线歌单详情需要返回按钮；
                    // 侧边栏的歌单、收藏、最近播放、本地音乐、搜索结果都能从侧边栏直接切回。
                    showBack: root.currentPage === "toplist"
                             || (root.currentPage === "playlistDetail"
                                 && root.playContextId.startsWith("online-"))
                    showScan: root.currentPage === "local"
                    // 批量操作只对"收藏"和"自建歌单"开放（在线歌单详情/榜单/搜索/本地不参与）
                    showBatch: root.currentPage === "favorites"
                               || (root.currentPage === "playlistDetail"
                                   && root.playContextId.length > 0
                                   && !root.playContextId.startsWith("online-"))
                    removeLabel: root.currentPage === "favorites" ? "取消收藏" : "移出歌单"
                    // 收藏整单：只对"从广场/推荐点进来的在线歌单"开放（自建歌单本来就在列表里）
                    showCollect: root.onlinePl !== null
                                 && root.currentPage === "playlistDetail"
                                 && root.playContextId === "online-" + String(root.onlinePl.id)
                    collected: root.onlinePlCollected
                    onPlayAll: playAllSongs()
                    onBatchDownloadRequested: function (songs, qid) { root.batchDownload(songs, qid) }
                    onBatchRemoveRequested: function (songs) { root.batchRemove(songs) }
                    onCollectRequested: {
                        var pl = root.onlinePl
                        if (!pl) return
                        // 取消收藏不需要歌曲在手；只有"首次收藏"才要求列表已经加载出来
                        if (!root.onlinePlCollected && root.songList.length === 0) {
                            notify("歌曲还没加载完，稍等一下再收藏")
                            return
                        }
                        var got = library.toggleCollectPlaylist(pl, root.songList)
                        notify(got ? ("已收藏歌单「" + (pl.name || "") + "」→ 左侧「歌单」")
                                   : ("已取消收藏「" + (pl.name || "") + "」"))
                    }
                    onBackClicked: goPage(root.listBackTarget)
                    onScanRequested: {
                        library.rescan()
                        settings.toast("正在重新扫描音乐目录…")
                    }
                }

                // ---------- 歌单广场 ----------
                ExplorePage {
                    id: explorePage
                    onPlaylistClicked: function(pl) { openOnlinePlaylist(pl, "explore") }
                    onBackClicked: goPage("home")
                }
            }

            // ========== 底部播放条 ==========
            // 播放条圆角跟浮岛一起走（窗口态 12、贴边态 0），跟侧栏/顶栏保持一致
            PlayBar { id: playBar; radius: root.islandRadius; edgeFlush: root.edgeFlush }
        }
    }

    // ==================================================================
    // 弹窗 / 提示
    // ==================================================================
    // 新建歌单（深色无边框，与整体风格一致）
    Popup {
        id: newPlaylistDialog
        width: 380
        height: 210
        anchors.centerIn: parent
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Rectangle {
            radius: 14
            color: theme.panelColor
            border.color: theme.borderColor
            border.width: 1
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 22
            spacing: 16

            RowLayout {
                spacing: 8
                Rectangle {
                    Layout.preferredWidth: 4
                    Layout.preferredHeight: 16
                    Layout.alignment: Qt.AlignVCenter
                    radius: 2
                    color: theme.accentColor
                }
                Text {
                    text: "新建歌单"
                    color: theme.textColor
                    font.pixelSize: 17
                    font.bold: true
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 38
                radius: 8
                color: theme.bgColor
                border.color: plName.activeFocus ? theme.accentColor : theme.borderColor
                border.width: 1

                TextInput {
                    id: plName
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    verticalAlignment: Text.AlignVCenter
                    color: theme.textColor
                    font.pixelSize: 13
                    selectByMouse: true
                    clip: true
                    onAccepted: confirmBtn.doCreate()
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "歌单名称"
                        color: theme.subTextColor
                        font.pixelSize: 13
                        visible: plName.text.length === 0
                    }
                }
            }

            Item { Layout.fillHeight: true }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 10

                Rectangle {
                    width: 76; height: 34; radius: 17
                    color: cancelHover.containsMouse ? theme.hoverColor : theme.cardColor
                    border.color: theme.borderColor
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        text: "取消"
                        color: theme.textColor
                        font.pixelSize: 13
                    }
                    MouseArea {
                        id: cancelHover
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: { newPlaylistDialog.close(); plName.text = "" }
                    }
                }

                Rectangle {
                    id: confirmBtn
                    width: 76; height: 34; radius: 17
                    color: confirmHover.containsMouse ? Qt.lighter(theme.accentColor, 1.1)
                                                      : theme.accentColor
                    function doCreate() {
                        var name = plName.text.trim()
                        if (name.length === 0) {
                            // 空名自动编号：新建歌单、新建歌单1、新建歌单2...
                            var n = 1, base = "新建歌单"
                            var names = []
                            for (var i = 0; i < library.playlists.length; i++)
                                names.push(library.playlists[i].name)
                            name = base
                            while (names.indexOf(name) >= 0) { name = base + n; n++ }
                        }
                        library.createPlaylist(name, "")
                        root.notify("已创建歌单：" + name)
                        plName.text = ""
                        newPlaylistDialog.close()
                    }
                    Text {
                        anchors.centerIn: parent
                        text: "创建"
                        color: "white"
                        font.pixelSize: 13
                    }
                    MouseArea {
                        id: confirmHover
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: confirmBtn.doCreate()
                    }
                }
            }
        }
    }

    // 音效调节面板
    EffectsPanel { id: effectsPanel; objectName: "effectsPanelObj" }

    // 删除歌单确认弹窗
    Popup {
        id: deletePlaylistDialog
        property string pendingId: ""
        property string pendingName: ""
        anchors.centerIn: parent
        modal: true
        dim: true
        width: 360
        padding: 20
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: theme.panelColor
            radius: 14
            border.color: theme.borderColor
        }
        contentItem: ColumnLayout {
            spacing: 14
            RowLayout {
                spacing: 8
                Rectangle {
                    Layout.preferredWidth: 4
                    Layout.preferredHeight: 16
                    Layout.alignment: Qt.AlignVCenter
                    radius: 2
                    color: theme.accentColor
                }
                Text {
                    text: "删除歌单"
                    color: theme.textColor
                    font.pixelSize: 16
                    font.bold: true
                }
            }
            Text {
                text: "确定删除歌单「" + deletePlaylistDialog.pendingName + "」？\n歌单内的歌曲不会被删除，仅移除歌单。"
                color: theme.subTextColor
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Item { Layout.fillWidth: true }
                Rectangle {
                    width: 72; height: 32; radius: 16
                    color: cancelDelHover.containsMouse ? theme.hoverColor : theme.cardColor
                    border.color: theme.borderColor
                    border.width: 1
                    Text { anchors.centerIn: parent; text: "取消"; color: theme.textColor; font.pixelSize: 12 }
                    MouseArea {
                        id: cancelDelHover
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: deletePlaylistDialog.close()
                    }
                }
                Rectangle {
                    width: 72; height: 32; radius: 16
                    color: confirmDelHover.containsMouse ? Qt.lighter(theme.accentColor, 1.15) : theme.accentColor
                    Text { anchors.centerIn: parent; text: "删除"; color: "white"; font.pixelSize: 12 }
                    MouseArea {
                        id: confirmDelHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            library.deletePlaylist(deletePlaylistDialog.pendingId)
                            if (root.playContextId === deletePlaylistDialog.pendingId) {
                                root.currentPage = "home"
                                root.songList = []
                            }
                            deletePlaylistDialog.close()
                            notify("已删除歌单")
                        }
                    }
                }
            }
        }
    }

    // 设置面板（本地音源 / 在线音源 / 关于）
    SettingsPanel { id: settingsPanel; objectName: "settingsPanelObj" }

    Connections {
        target: settings
        function onMessage(text) { toast.show(text) }
        function onImportFailed(reason) { toast.show("导入失败：" + reason) }
        function onLxUpdateAlertChanged() { if (settings.lxUpdateAlert.updateUrl) updateDialog.open() }
    }

    // 应用自身更新提示（开源方案 A：GitHub 清单，见 core/update/UpdateChecker）。
    // 只有后端判定"该提醒"（比本地新、且没被"不再提醒"压住）时才发这个信号 → 弹窗。
    Connections {
        target: updater
        function onUpdateFound(version, notes) { appUpdateDialog.showFor(version, notes) }
    }

    UpdateDialog { id: appUpdateDialog }

    Connections {
        target: downloads
        function onMessage(text) { toast.show(text) }
    }

    Connections {
        target: home
        function onMessage(text) { toast.show(text) }
    }

    // 点击空白处让输入框失焦（同时收起联想/热搜下拉）
    // 注意：root 是 Window（非 Item），forceActiveFocus 对其无效，
    // 必须直接让 searchInput 失焦。
    MouseArea {
        anchors.fill: parent
        z: -100
        onClicked: searchInput.focus = false
    }

    // 关闭窗口：按用户设置（询问 / 最小化到托盘 / 直接退出）
    onClosing: (close) => {
        if (settings.exitAction === "minimize") {
            close.accepted = false
            root.hide()
            tray.minimizeToTray()
        } else if (settings.exitAction === "exit") {
            close.accepted = true
        } else {
            close.accepted = false
            exitDialog.open()
        }
    }

    // 托盘请求恢复主窗口（双击托盘图标 / 菜单）
    Connections {
        target: tray
        function onShowRequested() {
            // 托盘恢复恒为「回到主程序」：关掉全屏播放页，避免恢复后自动停在播放界面
            if (typeof lyricsPage !== "undefined" && lyricsPage.visible)
                lyricsPage.visible = false
            root.show()
            root.raise()
            root.requestActivate()
        }
    }

    // 洛雪同步：设备接入后的「同步模式选择」弹窗（本机=电脑，对端=手机）
    Popup {
        id: lxModeDialog
        modal: true
        dim: true
        width: 420
        padding: 20
        x: (root.width - width) / 2
        y: (root.height - height) / 2
        closePolicy: Popup.NoAutoClose
        background: Rectangle {
            color: theme.cardColor
            radius: 14
            border.color: theme.borderColor
        }
        contentItem: ColumnLayout {
            spacing: 10
            Text {
                text: "「" + lxsync.modeDeviceName + "」请求同步曲库"
                color: theme.textColor; font.pixelSize: 15; font.bold: true
                Layout.fillWidth: true; wrapMode: Text.Wrap
            }
            Text {
                text: "两台设备的收藏/歌单都有数据，请选择合并方式（仅首次连接会询问，之后按快照自动三方收敛）："
                color: theme.subTextColor; font.pixelSize: 11; wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Repeater {
                model: [
                    { id: "merge_local_remote",         name: "合并：本机在前、手机在后（推荐）" },
                    { id: "merge_remote_local",         name: "合并：手机在前、本机在后" },
                    { id: "overwrite_local_remote",     name: "以本机为主合并到手机" },
                    { id: "overwrite_remote_local",     name: "以手机为主合并到本机" },
                    { id: "overwrite_local_remote_full", name: "完全覆盖手机（手机=本机）" },
                    { id: "overwrite_remote_local_full", name: "完全覆盖本机（本机=手机）" }
                ]
                delegate: Rectangle {
                    required property var modelData
                    Layout.fillWidth: true
                    height: 34; radius: 8
                    color: lxModeHover.containsMouse ? theme.hoverColor : theme.cardColor
                    border.color: theme.borderColor; border.width: 1
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left; anchors.leftMargin: 10
                        text: modelData.name
                        color: theme.textColor; font.pixelSize: 12
                    }
                    MouseArea {
                        id: lxModeHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: { lxsync.answerSyncMode(modelData.id); lxModeDialog.close() }
                    }
                }
            }
            Rectangle {
                Layout.fillWidth: true
                height: 34; radius: 8
                color: lxCancelHover.containsMouse ? theme.hoverColor : "transparent"
                border.color: theme.borderColor; border.width: 1
                Text {
                    anchors.centerIn: parent
                    text: "取消（保持两台不动，断开本次同步）"
                    color: theme.subTextColor; font.pixelSize: 12
                }
                MouseArea {
                    id: lxCancelHover
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { lxsync.answerSyncMode("cancel"); lxModeDialog.close() }
                }
            }
        }
        Connections {
            target: lxsync
            function onModeDialogRequested(deviceName) { lxModeDialog.open() }
            // 服务端已解决/取消（超时或设备断开）→ 自动收起
            function onModeDialogVisibleChanged() { if (!lxsync.modeDialogVisible) lxModeDialog.close() }
        }
    }

    // 退出确认弹窗（可记住选择）
    Popup {
        id: exitDialog
        objectName: "exitDialogObj"     // 自检用（--test-esc-ladder：断言关窗意图落到 onClosing 分流）
        property bool rememberChecked: false
        modal: true
        dim: true
        // #19：必须 focus:true——否则弹层不上焦点，CloseOnEscape 永不触发，
        // 用户按 Esc 想关确认框却"没反应"（焦点被别处吞掉的典型症状）
        focus: true
        width: 380
        padding: 20
        x: (root.width - width) / 2
        y: (root.height - height) / 2
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: theme.cardColor
            radius: 14
            border.color: theme.borderColor
        }
        contentItem: ColumnLayout {
            spacing: 12
            RowLayout {
                spacing: 8
                Rectangle {
                    Layout.preferredWidth: 4
                    Layout.preferredHeight: 16
                    Layout.alignment: Qt.AlignVCenter
                    radius: 2
                    color: theme.accentColor
                }
                Text {
                    text: "退出暮云音乐？"
                    color: theme.textColor
                    font.pixelSize: 16
                    font.bold: true
                }
            }
            Text {
                text: "最小化到托盘后播放不会中断，可随时从托盘图标恢复或退出。"
                color: theme.subTextColor
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            // 不再提示勾选
            RowLayout {
                spacing: 8
                Rectangle {
                    width: 16; height: 16; radius: 4
                    color: exitDialog.rememberChecked ? theme.accentColor : "transparent"
                    border.color: exitDialog.rememberChecked ? theme.accentColor : theme.subTextColor
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        text: "✓"
                        color: "white"
                        font.pixelSize: 11
                        visible: exitDialog.rememberChecked
                    }
                    MouseArea {
                        hoverEnabled: true
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: exitDialog.rememberChecked = !exitDialog.rememberChecked
                    }
                }
                Text { text: "不再提示，下次按此执行"; color: theme.textColor; font.pixelSize: 12 }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Item { Layout.fillWidth: true }
                Rectangle {
                    width: 110; height: 34; radius: 17
                    color: minExitHover.containsMouse ? theme.hoverColor : theme.cardColor
                    border.color: theme.borderColor
                    border.width: 1
                    Text { anchors.centerIn: parent; text: "最小化到托盘"; color: theme.textColor; font.pixelSize: 12 }
                    MouseArea {
                        id: minExitHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (exitDialog.rememberChecked) settings.exitAction = "minimize"
                            exitDialog.close()
                            root.hide()
                            tray.minimizeToTray()
                        }
                    }
                }
                Rectangle {
                    width: 96; height: 34; radius: 17
                    color: quitExitHover.containsMouse ? Qt.lighter(theme.accentColor, 1.15) : theme.accentColor
                    Text { anchors.centerIn: parent; text: "退出程序"; color: "white"; font.pixelSize: 12 }
                    MouseArea {
                        id: quitExitHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (exitDialog.rememberChecked) settings.exitAction = "exit"
                            Qt.quit()
                        }
                    }
                }
            }
        }
    }

    // ==================================================================
    // 播放队列抽屉（右侧滑出）
    // ==================================================================
    SideDrawer {
        id: queueDrawer
        anchors.fill: parent
        title: "播放队列"
        drawerWidth: 360

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // 头部：统计 + 清空
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 40
                color: "transparent"
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    Text {
                        text: "共 " + player.playlist.length + " 首"
                        color: theme.subTextColor
                        font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: "清空队列"
                        color: clearQueueHover.containsMouse ? theme.accentColor : theme.subTextColor
                        font.pixelSize: 11
                        visible: player.playlist.length > 0
                        MouseArea {
                            id: clearQueueHover
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: player.clearQueue()
                        }
                    }
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: theme.borderColor }

            // 队列列表
            ListView {
                id: queueList
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: player.playlist
                // 打开抽屉时滚到当前播放项
                Component.onCompleted: positionViewAtIndex(Math.max(0, player.currentIndex), ListView.Center)
                onCountChanged: {
                    if (queueDrawer.opened && player.currentIndex >= 0)
                        positionViewAtIndex(player.currentIndex, ListView.Center)
                }

                Text {
                    anchors.centerIn: parent
                    text: "队列为空\n播放歌曲后会出现在这里"
                    color: theme.subTextColor
                    font.pixelSize: 12
                    horizontalAlignment: Text.AlignHCenter
                    visible: queueList.count === 0
                }

                delegate: Rectangle {
                    id: qItem
                    required property var modelData
                    required property int index
                    property bool isCurrent: index === player.currentIndex
                    property bool hovered: false   // 独立维护，避免删除按钮出现即消失的闪烁
                    width: queueList.width
                    height: 54
                    color: qItem.isCurrent ? Qt.alpha(theme.accentColor, 0.12)
                         : (qItem.hovered ? theme.hoverColor : "transparent")
                    Behavior on color { ColorAnimation { duration: 110 } }

                    // 当前播放项的左侧指示条
                    Rectangle {
                        visible: qItem.isCurrent
                        anchors.left: parent.left
                        anchors.leftMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        width: 3; height: 20; radius: 2
                        color: theme.accentColor
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 18
                        anchors.rightMargin: 10
                        spacing: 10

                        // 封面
                        Rectangle {
                            Layout.preferredWidth: 36
                            Layout.preferredHeight: 36
                            radius: 8
                            color: theme.cardColor
                            clip: true
                            Image {
                                anchors.fill: parent
                                source: qItem.modelData.cover || ""
                                sourceSize: Qt.size(80, 80)
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                visible: status === Image.Ready
                            }
                            Icon {
                                anchors.centerIn: parent
                                name: "music"
                                iconSize: 15
                                iconColor: theme.subTextColor
                                visible: !qItem.modelData.cover
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                Layout.fillWidth: true
                                text: qItem.modelData.name || "未知歌曲"
                                color: qItem.isCurrent ? theme.accentColor : theme.textColor
                                font.pixelSize: 12
                                font.bold: qItem.isCurrent
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                text: qItem.modelData.artist || ""
                                color: theme.subTextColor
                                font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }

                        // 从队列移除（hover 显示，参照 NavItem 防闪烁模式）
                        Rectangle {
                            id: qDelBtn
                            visible: qItem.hovered
                            Layout.preferredWidth: 24
                            Layout.preferredHeight: 24
                            radius: 12
                            color: qDelHover.containsMouse ? theme.accentColor : theme.hoverColor
                            Icon {
                                anchors.centerIn: parent
                                name: "window-close"
                                iconSize: 11
                                iconColor: qDelHover.containsMouse ? "white" : theme.subTextColor
                            }
                            MouseArea {
                                id: qDelHover
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onEntered: qItem.hovered = true
                                onClicked: player.removeFromQueue(qItem.index)
                            }
                        }
                    }

                    // 行点击（切歌）：必须 z:-1 放最底层，否则盖住删除按钮
                    MouseArea {
                        id: qItemHover
                        anchors.fill: parent
                        z: -1
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton
                        cursorShape: Qt.PointingHandCursor
                        onEntered: qItem.hovered = true
                        onExited: {
                            // 鼠标彻底移出整行才隐藏（移入删除按钮时 qDelHover.onEntered 会保持 true）
                            if (!qDelHover.containsMouse) qItem.hovered = false
                        }
                        onClicked: player.playIndex(qItem.index)
                    }
                }
            }
        }
    }

    // ==================================================================
    // 音源切换抽屉（右侧滑出，替代顶部下拉）
    // ==================================================================
    SideDrawer {
        id: sourceDrawer
        anchors.fill: parent
        title: "选择音源"
        drawerWidth: 320

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            Text {
                Layout.fillWidth: true
                Layout.margins: 18
                text: "音源脚本决定歌曲播放链接的获取方式"
                color: theme.subTextColor
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }

            ListView {
                id: srcList
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: settings.lxSources

                Text {
                    anchors.centerIn: parent
                    text: "还没有音源脚本\n请到设置-在线音源导入"
                    color: theme.subTextColor
                    font.pixelSize: 12
                    horizontalAlignment: Text.AlignHCenter
                    visible: srcList.count === 0
                }

                delegate: Rectangle {
                    id: srcRow
                    required property var modelData
                    property bool isCurrent: settings.activeLxSourceId === modelData.id
                    width: srcList.width
                    height: 58
                    color: srcRowHover.containsMouse ? theme.hoverColor : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 18
                        anchors.rightMargin: 14
                        spacing: 10

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                Layout.fillWidth: true
                                text: srcRow.modelData.name
                                color: srcRow.isCurrent ? theme.accentColor : theme.textColor
                                font.pixelSize: 13
                                font.bold: srcRow.isCurrent
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "v" + srcRow.modelData.version + (srcRow.modelData.enabled ? "" : "（已停用）")
                                color: theme.subTextColor
                                font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }

                        Text {
                            text: "✓"
                            color: theme.accentColor
                            font.pixelSize: 15
                            visible: srcRow.isCurrent
                        }
                    }

                    MouseArea {
                        id: srcRowHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (settings.lxLoading) { notify("音源加载中，请稍候…"); return }
                            if (!srcRow.isCurrent) {
                                settings.setActiveLxSource(srcRow.modelData.id)
                                // 切换是异步的：这里只提示"加载中"，成功/失败由 C++ 侧
                                // onLxScriptLoadFinished 发 message 反馈（用户：成败无下文）。
                                notify("正在加载音源：" + srcRow.modelData.name)
                            }
                            sourceDrawer.close()
                        }
                    }
                }
            }
        }
    }

    // 下载管理抽屉
    SideDrawer {
        id: downloadDrawer
        anchors.fill: parent
        title: "下载管理"
        drawerWidth: 420

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // 顶部：目标目录 + 音质选择
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: ddInfo.implicitHeight + 20
                color: "transparent"
                ColumnLayout {
                    id: ddInfo
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    anchors.topMargin: 12
                    anchors.bottomMargin: 8
                    spacing: 6

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        Text {
                            text: "保存到："
                            color: theme.subTextColor
                            font.pixelSize: 11
                        }
                        Text {
                            Layout.fillWidth: true
                            text: downloads.downloadPath
                            color: theme.textColor
                            font.pixelSize: 11
                            elide: Text.ElideMiddle
                        }
                        Text {
                            text: "更改"
                            color: ddPathHover.containsMouse ? theme.accentColor : theme.subTextColor
                            font.pixelSize: 11
                            MouseArea {
                                id: ddPathHover
                                anchors.fill: parent
                                anchors.margins: -6
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: ddPathDialog.open()
                            }
                        }
                    }
                    // （音质筛选行已移除：每档音质直接标注在列表歌曲名后面）
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: theme.borderColor }

            // 汇总行
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                color: "transparent"
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    Text {
                        text: "进行 " + downloads.activeCount + " · 已完成 " + downloads.doneCount
                              + " · 共 " + downloads.items.length + " 项"
                        color: theme.subTextColor
                        font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: "清空已完成"
                        color: ddClearHover.containsMouse ? theme.accentColor : theme.subTextColor
                        font.pixelSize: 11
                        visible: downloads.doneCount > 0
                        MouseArea {
                            id: ddClearHover
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: downloads.clearCompleted()
                        }
                    }
                }
            }

            // 列表
            ListView {
                id: ddList
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: downloads.items

                Text {
                    anchors.centerIn: parent
                    text: "还没有下载任务\n右键歌曲可以「下载」"
                    color: theme.subTextColor
                    font.pixelSize: 12
                    horizontalAlignment: Text.AlignHCenter
                    visible: ddList.count === 0
                }

                delegate: Rectangle {
                    id: ddItem
                    required property var modelData
                    required property int index
                    property int st: modelData.status || 0
                    property bool hovered: false
                    property real prog: (modelData.total && modelData.total > 0)
                                        ? (modelData.received / modelData.total) : 0
                    width: ddList.width
                    height: 62
                    color: ddItem.hovered ? theme.hoverColor : "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 18
                        anchors.rightMargin: 10
                        spacing: 10

                        // 封面
                        Rectangle {
                            Layout.preferredWidth: 40
                            Layout.preferredHeight: 40
                            radius: 6
                            color: theme.cardColor
                            clip: true
                            Image {
                                anchors.fill: parent
                                source: (ddItem.modelData.song && ddItem.modelData.song.cover) ? ddItem.modelData.song.cover : ""
                                sourceSize: Qt.size(64, 64)
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                visible: status === Image.Ready
                            }
                            Icon {
                                anchors.centerIn: parent
                                name: "music"
                                iconSize: 16
                                iconColor: theme.subTextColor
                                visible: !(ddItem.modelData.song && ddItem.modelData.song.cover)
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Text {
                                Layout.fillWidth: true
                                text: {
                                    var nm = (ddItem.modelData.song && ddItem.modelData.song.name)
                                             ? ddItem.modelData.song.name : "未知歌曲"
                                    var q = root.qualityLabel(ddItem.modelData.actualQuality)
                                    return q ? (nm + " · " + q) : nm
                                }
                                color: theme.textColor
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Text {
                                    text: {
                                        if (ddItem.st === 0) return "排队中"
                                        if (ddItem.st === 1) return (ddItem.modelData.attemptNote
                                                                      || "解析中…")
                                        if (ddItem.st === 2) return "下载中"
                                        if (ddItem.st === 3) return "已完成"
                                        if (ddItem.st === 4) return "失败：" + (ddItem.modelData.error || "")
                                        return "已取消"
                                    }
                                    color: ddItem.st === 4 ? "#ff6b6b"
                                           : (ddItem.st === 3 ? theme.accentColor : theme.subTextColor)
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: (ddItem.st === 2)
                                          ? (downloads.formatBytes(ddItem.modelData.received || 0) + " / " +
                                             (ddItem.modelData.total > 0 ? downloads.formatBytes(ddItem.modelData.total) : "?"))
                                          : (ddItem.st === 3 ? downloads.formatBytes(ddItem.modelData.received || 0) : "")
                                    color: theme.subTextColor
                                    font.pixelSize: 10
                                    visible: text.length > 0
                                }
                            }
                            // 进度条
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 3
                                radius: 1.5
                                color: theme.borderColor
                                visible: ddItem.st === 2 || ddItem.st === 1
                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    width: parent.width * ddItem.prog
                                    radius: 1.5
                                    color: theme.accentColor
                                    Behavior on width { NumberAnimation { duration: 200 } }
                                }
                            }
                        }

                        // 操作按钮（hover 显示）
                        RowLayout {
                            spacing: 4
                            visible: ddItem.hovered
                            Layout.alignment: Qt.AlignVCenter

                            // 打开所在目录
                            Rectangle {
                                width: 24; height: 24; radius: 12
                                color: ddRevealHover.containsMouse ? theme.accentColor : theme.hoverColor
                                visible: ddItem.st === 3
                                Icon {
                                    anchors.centerIn: parent
                                    name: "folder"
                                    iconSize: 12
                                    iconColor: ddRevealHover.containsMouse ? "white" : theme.subTextColor
                                }
                                MouseArea {
                                    id: ddRevealHover
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onEntered: ddItem.hovered = true
                                    onClicked: downloads.revealInFolder(ddItem.modelData.id)
                                }
                            }
                            // 取消 / 重试
                            Rectangle {
                                width: 24; height: 24; radius: 12
                                color: ddActHover.containsMouse ? theme.accentColor : theme.hoverColor
                                visible: ddItem.st === 0 || ddItem.st === 1 || ddItem.st === 2 || ddItem.st === 4 || ddItem.st === 5
                                Icon {
                                    anchors.centerIn: parent
                                    name: (ddItem.st === 4 || ddItem.st === 5) ? "refresh" : "window-close"
                                    iconSize: 11
                                    iconColor: ddActHover.containsMouse ? "white" : theme.subTextColor
                                }
                                MouseArea {
                                    id: ddActHover
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onEntered: ddItem.hovered = true
                                    onClicked: {
                                        if (ddItem.st === 4 || ddItem.st === 5)
                                            downloads.retryDownload(ddItem.modelData.id)
                                        else
                                            downloads.cancelDownload(ddItem.modelData.id)
                                    }
                                }
                            }
                            // 删除记录（保留文件）
                            Rectangle {
                                width: 24; height: 24; radius: 12
                                color: ddDelHover.containsMouse ? theme.accentColor : theme.hoverColor
                                visible: ddItem.st === 3 || ddItem.st === 4 || ddItem.st === 5
                                Icon {
                                    anchors.centerIn: parent
                                    name: "delete"
                                    iconSize: 12
                                    iconColor: ddDelHover.containsMouse ? "white" : theme.subTextColor
                                }
                                MouseArea {
                                    id: ddDelHover
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onEntered: ddItem.hovered = true
                                    onClicked: downloads.removeItem(ddItem.modelData.id)
                                }
                            }
                        }
                    }

                    // 行 hover（不响应点击）：底层，避免遮挡按钮
                    MouseArea {
                        anchors.fill: parent
                        z: -1
                        hoverEnabled: true
                        acceptedButtons: Qt.NoButton
                        onEntered: ddItem.hovered = true
                        onExited: {
                            if (!ddRevealHover.containsMouse && !ddActHover.containsMouse && !ddDelHover.containsMouse)
                                ddItem.hovered = false
                        }
                    }
                }
            }

            // 底部提示
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 30
                color: "transparent"
                Text {
                    anchors.centerIn: parent
                    text: "下载完成后会自动加入本地音乐库"
                    color: theme.subTextColor
                    font.pixelSize: 10
                    visible: downloads.doneCount > 0
                }
            }
        }

        // 下载目录选择对话框（Qt6 用 FolderDialog 选目录）
        FolderDialog {
            id: ddPathDialog
            title: "选择下载目录"
            onAccepted: {
                var s = selectedFolder.toString()
                if (s.indexOf("file:///") === 0) s = s.substring(8)
                else if (s.indexOf("file://") === 0) s = s.substring(7)
                try { s = decodeURIComponent(s) } catch (e) {}
                if (s.length > 0) downloads.downloadPath = s
            }
        }
    }

    // 音源更新推送弹窗
    Popup {
        id: updateDialog
        modal: true
        dim: true
        x: (root.width - width) / 2
        y: (root.height - height) / 2
        width: 480
        padding: 0
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: theme.cardColor
            radius: 14
            border.color: theme.borderColor
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // ---------------- 头部 ----------------
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 104
                // 底部分隔线
                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width
                    height: 1
                    color: theme.borderColor
                }
                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 20
                    spacing: 14
                    // 图标徽标
                    Rectangle {
                        Layout.preferredWidth: 44
                        Layout.preferredHeight: 44
                        radius: 12
                        gradient: Gradient {
                            GradientStop { position: 0.0; color: theme.accentColor }
                            GradientStop { position: 1.0; color: Qt.darker(theme.accentColor, 1.35) }
                        }
                        Icon {
                            name: "refresh"
                            anchors.centerIn: parent
                            iconSize: 22
                            iconColor: "#ffffff"
                        }
                    }
                    // 标题 + 描述（右侧留白避免被右上角关闭键压住）
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.rightMargin: 24
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 3
                        Text {
                            text: "LX 音源更新提醒"
                            color: theme.accentColor
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        Text {
                            Layout.fillWidth: true
                            text: settings.lxUpdateAlert.name || "LX 音源"
                            color: theme.textColor
                            font.pixelSize: 17
                            font.weight: Font.Bold
                            elide: Text.ElideRight
                        }
                        Text {
                            visible: (settings.lxUpdateAlert.description || "").length > 0
                            Layout.fillWidth: true
                            text: settings.lxUpdateAlert.description || ""
                            color: theme.subTextColor
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                    }
                }
                // 右上角关闭
                Item {
                    id: closeBtn
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.margins: 10
                    width: 30
                    height: 30
                    Rectangle {
                        anchors.fill: parent
                        radius: 15
                        color: closeHover.containsMouse ? theme.hoverColor : "transparent"
                    }
                    Icon {
                        name: "window-close"
                        anchors.centerIn: parent
                        iconSize: 16
                        iconColor: theme.subTextColor
                    }
                    MouseArea {
                        id: closeHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            updateDialog.close()
                            settings.dismissLxUpdateAlert()
                        }
                    }
                }
            }

            // ---------------- 主体 ----------------
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                Layout.topMargin: 18
                Layout.bottomMargin: 16
                spacing: 12

                // 版本 / 脚本 信息卡
                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    columnSpacing: 10
                    rowSpacing: 10

                    // 当前脚本版本
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 62
                        radius: 10
                        color: theme.panelColor
                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 10
                            anchors.topMargin: 12
                            spacing: 3
                            Text {
                                text: "当前脚本版本"
                                color: theme.subTextColor
                                font.pixelSize: 11
                            }
                            Text {
                                Layout.fillWidth: true
                                text: settings.lxUpdateAlert.version || "未标注版本"
                                color: theme.textColor
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                wrapMode: Text.Wrap
                            }
                        }
                    }
                    // 音源作者
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 62
                        radius: 10
                        color: theme.panelColor
                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 10
                            anchors.topMargin: 12
                            spacing: 3
                            Text {
                                text: "作者"
                                color: theme.subTextColor
                                font.pixelSize: 11
                            }
                            Text {
                                Layout.fillWidth: true
                                text: settings.lxUpdateAlert.author || "未知"
                                color: theme.textColor
                                font.pixelSize: 13
                                elide: Text.ElideMiddle
                            }
                        }
                    }
                }

                // 更新内容
                Rectangle {
                    Layout.fillWidth: true
                    radius: 10
                    color: theme.panelColor
                    border.color: theme.borderColor
                    clip: true
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 6
                        Text {
                            text: "更新内容"
                            color: theme.textColor
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        Item {
                            Layout.fillWidth: true
                            // 内容过长时内部滚动，弹窗高度不失控
                            Layout.preferredHeight: Math.min(logText.implicitHeight, 168)
                            Flickable {
                                anchors.fill: parent
                                contentHeight: logText.height
                                boundsBehavior: Flickable.StopAtBounds
                                flickableDirection: Flickable.VerticalFlick
                                Text {
                                    id: logText
                                    width: parent.width
                                    text: settings.lxUpdateAlert.log || ""
                                    color: theme.subTextColor
                                    font.pixelSize: 13
                                    lineHeight: 1.55
                                    wrapMode: Text.Wrap
                                }
                            }
                        }
                    }
                }
            }

            // ---------------- 底部操作栏 ----------------
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 70
                Rectangle {
                    anchors.top: parent.top
                    width: parent.width
                    height: 1
                    color: theme.borderColor
                }
                RowLayout {
                    anchors.centerIn: parent
                    spacing: 10
                    // 关闭（文字按钮）
                    Item {
                        implicitHeight: 34
                        width: alertCloseText.width + 28
                        Text {
                            id: alertCloseText
                            anchors.centerIn: parent
                            text: "关闭"
                            color: alertCloseHover.containsMouse ? theme.textColor : theme.subTextColor
                            font.pixelSize: 13
                        }
                        MouseArea {
                            id: alertCloseHover
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                updateDialog.close()
                                settings.dismissLxUpdateAlert()
                            }
                        }
                    }
                    // 打开更新地址
                    Rectangle {
                        id: goBtn
                        visible: (settings.lxUpdateAlert.updateUrl || "").length > 0
                        radius: 8
                        color: goHover.pressed ? Qt.darker(theme.accentColor, 1.12)
                              : goHover.containsMouse ? Qt.lighter(theme.accentColor, 1.08)
                              : theme.accentColor
                        implicitHeight: 34
                        implicitWidth: goRow.implicitWidth + 28
                        RowLayout {
                            id: goRow
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 14
                            anchors.rightMargin: 14
                            spacing: 6
                            Text {
                                text: "打开更新地址"
                                color: "#ffffff"
                                font.pixelSize: 13
                            }
                            Icon {
                                name: "link"
                                iconSize: 14
                                iconColor: "#ffffff"
                            }
                        }
                        MouseArea {
                            id: goHover
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                settings.openLxUpdateUrl()   // C++ 侧 QDesktopServices，失败会 toast
                                updateDialog.close()
                                settings.dismissLxUpdateAlert()
                            }
                        }
                    }
                }
            }
        }
    }

    FolderDialog {
        id: folderDialog
        title: "选择音乐目录"
        onAccepted: {
            var p = selectedFolder.toString()
            if (p.indexOf("file:///") === 0) p = p.substring(8)
            library.addFolder(decodeURIComponent(p))
        }
    }

    Connections {
        target: library
        function onFoldersChanged() {}
        // 收藏列表实时刷新：toggleFavorite 后 favoritesChanged 发出，
        // 若当前正停留在收藏页则立即重新拉取列表，否则要切页才更新。
        // 重赋数组前显式捕获滚动位置（否则 ListView 模型重置跳顶）。
        function onFavoritesChanged() {
            if (root.currentPage === "favorites") {
                listPage.preserveScroll()
                root.songList = library.favorites
            }
        }
        // 最近播放同理：播放完一首切回最近播放页应立即看到新记录
        function onRecentChanged() {
            if (root.currentPage === "recent") {
                listPage.preserveScroll()
                root.songList = library.recent
            }
        }
    }

    // ==================================================================
    // 逻辑
    // ==================================================================
    // 音质 id → 展示名（下载列表/抽屉共用）
    function qualityLabel(qid) {
        var m = { "master": "Master", "atmos": "Atmos", "hires": "Hi-Res",
                  "flac24bit": "24Bit", "flac": "FLAC", "320k": "320K",
                  "192k": "192K", "128k": "128K", "96k": "96K" }
        return m[qid] || qid || ""
    }

    function goPage(page) {        // 本地音乐：先确保有扫描目录，否则引导到设置里添加
        root.onlinePl = null       // 离开在线歌单，收藏按钮就该消失
        if (page === "local") {
            if (library.folders.length === 0) { openSettings("local"); return }
            root.currentPage = "local"
            root.playContextId = "local"
            root.listTitle = "本地音乐"
            root.songList = library.localSongs
            return
        }
        root.currentPage = page
        var songs = []
        if (page === "favorites") { songs = library.favorites; root.listTitle = "收藏"; root.playContextId = "favorites" }
        else if (page === "recent") { songs = library.recent; root.listTitle = "最近播放"; root.playContextId = "recent" }
        else if (page === "home") { root.listTitle = ""; return }
        root.songList = songs
    }

    // 进入某个歌单（侧边栏直接展开的歌单）
    function goPlaylist(id, name) {
        root.onlinePl = null
        root.currentPage = "playlistDetail"
        root.playContextId = id
        root.listTitle = name
        root.songList = library.playlistSongs(id)
    }

    function doSearch(text) {
        var kw = (text || "").trim()
        if (kw.length === 0) return
        // 收起联想下拉：否则下拉(z:999)悬在结果列表上方吞掉歌曲点击（表现为"点了不切歌"）
        searchInput.focus = false
        root.currentPage = "search"
        root.listTitle = "搜索：" + kw
        searcher.search(kw)
    }

    function playAllSongs() {
        if (root.songList.length > 0)
            player.playAll(root.songList, root.playContextId || root.currentPage, root.listTitle)
    }

    function notify(msg) { toast.show(msg) }

    // 批量下载：qid 空=用下载队列的默认音质（批量工具条那颗小下拉，four-56）；
    // 本地歌、已在队列里的由 C++ 静默跳过（不刷屏弹提示）
    function batchDownload(songs, qid) {
        if (!songs || songs.length === 0) { notify("先勾选要下载的歌曲"); return }
        var n = downloads.addDownloads(songs, qid || "")
        if (n > 0) {
            var qname = ""
            if (qid && qid.length > 0) {
                var opts = downloads.qualityOptions()
                for (var i = 0; i < opts.length; i++)
                    if (opts[i].id === qid) qname = opts[i].name
            }
            notify("已加入下载 " + n + " 首" + (qname ? "（" + qname + "）" : "")
                   + (n < songs.length ? ("（跳过 " + (songs.length - n) + " 首：本地歌或已在下载列表）") : ""))
        }
    }

    // 批量移除：收藏页=取消收藏，歌单详情页=移出歌单。
    // 都走 C++ 批量接口（一次保存一次通知），列表刷新由 favoritesChanged/playlistsChanged 负责（会保滚动）
    function batchRemove(songs) {
        if (!songs || songs.length === 0) { notify("先勾选要移除的歌曲"); return }
        var keys = []
        for (var i = 0; i < songs.length; i++) {
            var k = library.identityOf(songs[i])
            if (k.length > 0) keys.push(k)
        }
        if (keys.length === 0) { notify("所选歌曲无法识别，请重试"); return }
        var n = 0
        if (root.currentPage === "favorites") {
            n = library.removeFavorites(keys)
            notify("已取消收藏 " + n + " 首")
        } else {
            n = library.removeSongsFromPlaylist(root.playContextId, keys)
            notify("已从歌单移除 " + n + " 首")
        }
        listPage.clearSelection()
    }

    function openEffects() { effectsPanel.open() }

    function openQueueDrawer() { queueDrawer.open() }

    function openComments() { commentsPanel.open() }

    function openSettings(section) {
        if (section !== undefined) settingsPanel.section = section
        settingsPanel.open()
    }

    // 打开全屏歌词页前让搜索框失焦：否则搜索框仍持有焦点 → escClaimed=true →
    // ESC 被"让位"给搜索框 → 必须点一下歌词页 ESC 才能退（用户实测）。
    function openLyricsPage() {
        searchInput.focus = false
        lyricsPage.open()
    }
    function closeLyricsPage() { lyricsPage.close() }

    // 榜单歌曲加载完成 -> 切到列表页（autoPlay=true 才自动播放）
    Connections {
        target: home
        function onToplistSongsReady(songs, name, autoPlay) {
            root.onlinePl = null
            root.listTitle = name
            root.songList = songs
            root.playContextId = "toplist-" + name
            root.currentPage = "toplist"
            root.listBackTarget = "home"   // 榜单只能从首页进入
            if (songs.length === 0) { notify("榜单加载失败或为空"); return }
            if (autoPlay) player.playAll(songs, root.playContextId, name)
        }
    }

    // 在线歌单（推荐/广场）歌曲加载完成
    Connections {
        target: home
        function onPlaylistSongsReady(songs, name, id) {
            root.listTitle = name
            root.songList = songs
            root.playContextId = "online-" + id
            root.currentPage = "playlistDetail"
        }
    }

    // 在线歌单打开（推荐歌单/广场歌单共用）
    // from = 来源页，用于"返回"按钮回到哪一页（"home" / "explore"）
    function openOnlinePlaylist(pl, from) {
        if (!pl || !pl.id) { notify("无法打开该歌单"); return }
        // 记住这张在线歌单：广场/推荐给的 map 里 platform 可能缺，补成当前音源，
        // 否则收藏键（平台+源歌单id）会两边对不上，表现为"收藏了却显示未收藏"
        if (!pl.platform) pl.platform = home.platform
        root.onlinePl = pl
        root.listBackTarget = from || "home"
        notify("歌单加载中…")
        home.loadPlaylistSongs(pl.platform || home.platform, String(pl.id), pl.name)
    }

    Connections {
        target: searcher
        function onResultsChanged() {
            if (root.currentPage !== "search") return
            root.songList = searcher.results
        }
        // 行内平台标签点击切换后，顶栏下拉实时跟随更新
        function onPlatformChanged() { platformBox.syncFromPlatform() }
    }

    Connections {
        target: player
        function onPlayFailed(message) { toast.show(message) }
        // 点任何列表行切歌时收起联想/热搜下拉（下拉 z:999 悬在内容区上会吞点击）
        function onCurrentSongChanged() {
            searchInput.focus = false
            // #12：当前曲音质/体积预取（不再等打开弹窗/菜单才拉，播放条与下载弹窗打开即有条目）
            if (typeof downloads !== "undefined" && player.currentSong
                && player.currentSong.platform !== "local" && player.currentSong.name)
                downloads.prefetchSizes([player.currentSong])
        }
    }

    Connections {
        target: library
        function onLocalSongsChanged() { if (root.currentPage === "local") goPage("local") }
    }

    // 歌单变化（移除歌曲/删除歌单）时即时刷新当前列表
    Connections {
        target: library
        function onPlaylistsChanged() {
            if (root.currentPage !== "playlistDetail" || root.playContextId.length === 0) return
            // 在线歌单详情（广场/推荐点进来）的歌曲来自在线，playContextId 是 "online-xxx"，
            // 拿它去查本地歌单必然查空 → 会把正在看的列表清空（收藏这张歌单时就会踩到）。
            if (root.onlinePl && root.playContextId === "online-" + String(root.onlinePl.id)) return
            listPage.preserveScroll()
            root.songList = library.playlistSongs(root.playContextId)
        }
    }

    Item {
        id: toast
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 110
        width: toastBox.width
        height: 38
        opacity: 0
        z: 1000

        property string message: ""

        Rectangle {
            id: toastBox
            width: toastText.width + 36
            height: 38
            radius: 19
            color: "#e6202028"
            border.color: theme.borderColor
            Text {
                id: toastText
                anchors.centerIn: parent
                text: toast.message
                color: "white"
                font.pixelSize: 12
            }
        }

        Timer { id: toastTimer; interval: 2400; onTriggered: toast.opacity = 0 }

        function show(msg) {
            message = msg
            opacity = 1
            toastTimer.restart()
        }

        Behavior on opacity { NumberAnimation { duration: 180 } }
    }

    // 全屏歌词页（覆盖内容，z:500；toast 已提到 z:1000 恒在上）
    LyricsPage {
        id: lyricsPage
        objectName: "lyricsPageObj"
        onRequestComments: root.openComments()
        onClosed: {
            // 全屏歌词页关闭后重建输入法上下文：本页是无输入控件的大 Item，期间
            // Qt 摘掉整窗 IME；仅 reset/commit 不够（焦点项不重发 focusIn，Qt 不重建）。
            // 等价"点窗外再点回"的机制：强制 IME 关联重走 + 焦点往返触发重建。
            if (typeof imeGuard !== "undefined") imeGuard.forceRefresh()
            Qt.inputMethod.reset()
            Qt.inputMethod.commit()
            if (searchInput.activeFocus) {
                searchInput.focus = false
                searchInput.forceActiveFocus()
            }
        }
    }

    // 歌曲评论面板（右侧抽屉，drawerZ:600 盖在全屏歌词页之上）
    CommentsPanel {
        id: commentsPanel
        anchors.fill: parent
    }

    // 桌面歌词：由 C++ DesktopLyricsController 承载的独立置顶窗
    function toggleDesktopLyrics() { deskLyrics.toggle() }

    // 全屏切换：F11 走系统级热键（HotkeyManager 在 C++ 直接切换，绕开输入法吞键），
    // Ctrl+Shift+F / 标题栏按钮作备用。判断依据用意图位 fullScreenOn，不用 visibility（会被遮挡骗）
    function toggleFullScreen() {
        if (root.fullScreenOn) { root.fullScreenOn = false; root.showNormal() }
        else { root.fullScreenOn = true; root.showFullScreen() }
    }
    Shortcut {
        sequence: "Ctrl+Shift+F"
        onActivated: root.toggleFullScreen()
    }

    // 快捷键：Ctrl+L 开关歌词页；歌词页打开时 Esc 关闭、Space 播放/暂停
    Shortcut {
        sequence: "Ctrl+L"
        onActivated: lyricsPage.visible ? lyricsPage.close() : root.openLyricsPage()
    }
    Shortcut {
        sequence: "Ctrl+D"
        onActivated: root.toggleDesktopLyrics()
    }
    // Esc 阶梯（用户 2026-10-02 定前三步、2026-10-04 补齐后两步）：
    // ① 舞台沉浸模式 → 退沉浸；② 全屏播放/歌词页开着 → 关页；③ 窗口全屏(F11) → 退全屏；
    // ④ 窗口最大化 → 退出最大化；⑤ 都没有 → 关闭主窗口（走 root.close()，
    //    由 onClosing 按用户设置分流：询问 / 最小化到托盘 / 直接退出，别绕过它）。
    // 键的来源有两条，都汇到这里/页面：主窗有焦点时走下面的 Shortcut；焦点被舞台（独立进程
    // WebView2）叼走时走 C++ 的 Esc 系统热键（escapeRequested → runEscLadder 或 stage.sendEsc）。
    // 舞台开着时阶梯裁判交给页面（stage.sendEsc）——它才知道自己是否真在沉浸，主程序那份
    // 异步回报的 stage.immersive 会过期，早先"ESC 用一次就失灵"就是拿它猜出来的。
    function runEscLadder() {
        if (lyricsPage.visible && typeof stage !== "undefined" && stage.active) {
            if (stage.sendEsc()) return                      // 交页面走阶梯
            if (stage.immersive) stage.setImmersive(false)   // 送不出去才本地收尾
            else lyricsPage.close()
            return
        }
        if (lyricsPage.visible) lyricsPage.close()             // 播放页开着但舞台没开 → 退播放页
        else if (root.fullScreenOn) root.toggleFullScreen()    // 退窗口全屏
        else if (root.maximized) root.toggleMaximize()         // 退最大化（新增）
        else root.close()                                      // 关主窗口（新增）
    }

    // 焦点是否落在某个弹层（Popup / Menu / Drawer）里。
    // Qt 的 QQuickPopup 只在"自己有 active focus"时才用 Esc 关自己，且**没有** ShortcutOverride
    // 保护——窗口级 Shortcut 一旦常开，就会把"关菜单"这一键吃下去顺手关掉主窗（灾难）。
    // 弹层项都挂在窗口的 Overlay 下面，所以从焦点项往上找父级，撞到 Overlay 就算数。
    // 绑定靠 activeFocusItem 变化驱动（它带 NOTIFY），不会算一次就冻住。
    readonly property bool focusInsidePopup: {
        var ov = Overlay.overlay
        var it = root.activeFocusItem
        if (!ov || !it) return false
        while (it) {
            if (it === ov) return true
            it = it.parent
        }
        return false
    }
    // Esc 的"让路"判据：有弹层/输入框在场时，这一键归它们，阶梯不许动。
    // 已知弹层逐个点名（它们不一定抢焦点）+ 通用焦点兜底（委托里的换源菜单等没法点名）。
    // 注意 searchInput.activeFocus：搜索框聚焦时按 Esc 是"让输入框自己处理"（无动作），
    // 不是关窗——这是设计行为，别把"搜索时 Esc 没反应"当 bug 报。
    readonly property bool escClaimed: settingsPanel.visible || effectsPanel.visible
        || queueDrawer.visible || sourceDrawer.visible || downloadDrawer.visible
        || commentsPanel.visible
        || newPlaylistDialog.visible || deletePlaylistDialog.visible
        || lxModeDialog.visible || exitDialog.visible || appUpdateDialog.visible
        || searchInput.activeFocus || root.focusInsidePopup

    Shortcut {
        sequence: "Escape"
        enabled: !root.escClaimed
        onActivated: root.runEscLadder()
    }
    // Esc 系统热键的接管窗口期（"有时 Esc 关不掉主窗口"的根因）：
    // 旧版只覆盖"播放页/舞台/全屏/最大化"——普通窗口态 + 焦点被自家另一个窗
    // （桌面歌词独立窗、舞台壳等）叼走时，QML Shortcut 收不到键、系统热键又没注册，
    // 两头都断 → Esc 没反应（最符合用户"有时"的观察）。
    // 现在**只要没有弹层/输入框占用就接管**：系统热键与前台归属无关地全局生效，
    // 焦点在自家哪个窗都不影响 Esc 送达 runEscLadder；弹层/输入框在场时让开，
    // 把 Esc 还给它们（点名清单 + Overlay 焦点链兜底）。C++ 侧还会再按
    // "前台是不是我们的窗"复查才真注册（切到别的应用立即让出）。
    readonly property bool escGuardWanted: !root.escClaimed
    onEscGuardWantedChanged: root.syncEscGuard()
    function syncEscGuard() {
        if (typeof hotkey !== "undefined") hotkey.setEscGuard(root.escGuardWanted)
    }
    Shortcut {
        sequence: "Space"
        enabled: lyricsPage.visible
        onActivated: player.togglePlay()
    }

    // ===== 边缘拖拽缩放：纯手动设几何，不走 OS 缩放循环（原生/startSystemResize 都抖）=====
    // 注意：内联组件作用域里 `root` 指组件自身，故用 target 传入窗口（实例处 target: root 才=窗口）
    component ResizeHandle: MouseArea {
        property var target
        property bool le: false
        property bool ri: false
        property bool tp: false
        property bool bt: false
        property real _sx: 0
        property real _sy: 0
        property real _sw: 0
        property real _sh: 0
        property real _gx: 0
        property real _gy: 0
        property bool _applying: false   // 防重入：MoveWindow 同步回调可能再触发 onPositionChanged
        acceptedButtons: Qt.LeftButton
        cursorShape: ((le && tp) || (ri && bt)) ? Qt.SizeFDiagCursor
                     : ((ri && tp) || (le && bt)) ? Qt.SizeBDiagCursor
                     : ((le || ri) && (tp || bt)) ? Qt.SizeFDiagCursor
                     : (le || ri) ? Qt.SizeHorCursor : Qt.SizeVerCursor
        onPressed: (m) => {
            if (target.maximized) target.maximized = false   // 手动缩放即视为还原态
            _sx = target.x; _sy = target.y; _sw = target.width; _sh = target.height
            // ⚠ 不用 mapToGlobal(m.x, m.y)：拖动过程中窗口位置一变，mapToGlobal 会把
            //    「窗口新位置」和「鼠标旧局部坐标」混算，全局点带上一份窗口位移 → 正反馈，
            //    拖左/上边越拖越跳（右/下边位置不动所以不抖）。这里直读系统光标，稳。
            const gp = (typeof frameless !== "undefined" && frameless.globalCursorLogical)
                ? frameless.globalCursorLogical()
                : mapToGlobal(m.x, m.y)
            _gx = gp.x; _gy = gp.y
        }
        onPositionChanged: (m) => {
            if (!pressed || _applying) return
            const gp = (typeof frameless !== "undefined" && frameless.globalCursorLogical)
                ? frameless.globalCursorLogical()
                : mapToGlobal(m.x, m.y)
            const dx = gp.x - _gx
            const dy = gp.y - _gy
            // ⚠ 固定边（拖左/上时右/下边不动）**先取整**，再由它派生被拖那条边。
            // 若分别 Math.round(nx) 与 Math.round(nw)，两者舍入方向不同会让固定边
            // ±1px 漂移，鼠标每动一像素就左右/上下摆一次 → 拖左/上边剧烈抖动；
            // 右/下只改一个维度、位置不动，所以不抖（正好对上现场症状）。
            const fixedR = Math.round(_sx + _sw)   // 右边缘：拖左边时保持不动
            const fixedB = Math.round(_sy + _sh)   // 下边缘：拖上边时保持不动
            var nx, ny, nw, nh
            if (ri)      { nx = _sx; nw = Math.round(_sw + dx) }
            else if (le) { nw = Math.round(_sw - dx); nx = fixedR - nw }
            else         { nx = _sx; nw = _sw }
            if (bt)      { ny = _sy; nh = Math.round(_sh + dy) }
            else if (tp) { nh = Math.round(_sh - dy); ny = fixedB - nh }
            else         { ny = _sy; nh = _sh }
            // 顶到最小尺寸：被拖的那条边停在最小尺寸处，对面边不动
            if (nw < target.minimumWidth) { nw = target.minimumWidth; if (le) nx = fixedR - nw }
            if (nh < target.minimumHeight) { nh = target.minimumHeight; if (tp) ny = fixedB - nh }
            // ⚠ 必须**一次**写全几何：分两次赋 width/x（height/y）是两次独立 SetWindowPos，
            //    拖左/上边框时窗口会"先向右撑开、再向左挪边"，一帧内两次跳变 → 整界面剧烈抖动。
            _applying = true
            frameless.applyWindowGeometry(nx, ny, nw, nh)
            _applying = false
        }
    }
    readonly property int _rz: 6      // 边缘把手厚度
    ResizeHandle {
        z: 1000; target: root; ri: true; width: root._rz
        anchors { right: parent.right; top: parent.top; bottom: parent.bottom }
    }
    ResizeHandle {
        z: 1000; target: root; le: true; width: root._rz
        anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
    }
    ResizeHandle {
        z: 1000; target: root; bt: true; height: root._rz
        anchors { bottom: parent.bottom; left: parent.left; right: parent.right }
    }
    ResizeHandle {
        z: 1000; target: root; tp: true; height: root._rz
        anchors { top: parent.top; left: parent.left; right: parent.right }
    }
    ResizeHandle {
        z: 1001; target: root; le: true; tp: true; width: 12; height: 12
        anchors { left: parent.left; top: parent.top }
    }
    ResizeHandle {
        z: 1001; target: root; ri: true; tp: true; width: 12; height: 12
        anchors { right: parent.right; top: parent.top }
    }
    ResizeHandle {
        z: 1001; target: root; le: true; bt: true; width: 12; height: 12
        anchors { left: parent.left; bottom: parent.bottom }
    }
    ResizeHandle {
        z: 1001; target: root; ri: true; bt: true; width: 12; height: 12
        anchors { right: parent.right; bottom: parent.bottom }
    }

    Component.onCompleted: {
        // 启动时激活到前台，避免被其他软件窗口挡住
        root.raise()
        root.requestActivate()
        root.syncEscGuard()      // Esc 系统热键接管窗口期（播放页/舞台开着时）
        home.loadHome("wy")
        // #12：启动即预取当前曲（重启恢复的歌）的音质/体积
        if (typeof downloads !== "undefined" && player.currentSong
            && player.currentSong.platform !== "local" && player.currentSong.name)
            downloads.prefetchSizes([player.currentSong])
    }
}
