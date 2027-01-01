#pragma once

#include <QObject>
#include <QAbstractNativeEventFilter>
#include <QColor>
#include <QRect>

class QWindow;
class QTimer;

namespace Muyun {

/**
 * @brief Windows 11 亚克力（Acrylic）窗口背景
 *
 * 让主窗变成真正的"毛玻璃"：内容画在半透明表面上，窗口背后由 DWM 做高斯模糊，
 * 桌面/其它窗口的颜色透进来。实现走官方 DWM 通道 DWMWA_SYSTEMBACKDROP_TYPE(=38)，
 * 这是 Win11 22H2+ 的正式接口（比老的 SetWindowCompositionAttribute 稳、无掉帧）。
 *
 * 实测要点（E:\code\Music\_scratch\micatest 验证过）：
 *  - 窗口必须有 alpha buffer（QML Window 里 color: "transparent" 即可），
 *    否则 Qt 用不透明 backing store，模糊层根本透不上来。
 *  - **必须把窗口样式补回标准边框**（WS_POPUP → WS_OVERLAPPEDWINDOW）。纯 WS_POPUP 的
 *    无边框窗请求 backdrop 时 DWM 只给一层暗色（实测对比度只掉 25%，不是模糊）；
 *    补齐边框后模糊才真正生效。边框本身被 WM_NCCALCSIZE 归零吃掉，视觉上仍是全透明。
 *  - Mica(=2) 在本机（Win11 26300）实测渲染成纯黑，不可用 → 只用 Acrylic(=3)。
 *  - 角落圆角由 DWMWA_WINDOW_CORNER_PREFERENCE(=33)=2 交给系统画（配合 DWM 阴影）。
 *
 * 关闭时把样式/边框/backdrop 全部还原，窗口回到不透明观感。
 */
class Backdrop : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool available READ available CONSTANT)
    /// 系统「透明效果」开关关闭时为 true（毛玻璃开关仍可点，但 DWM 不会做模糊；QML 显示提示）。
    /// 程序启用毛玻璃时会自动把该开关打开（见 applyToWindow 里的 enableSystemTransparency），
    /// 所以这个值通常只在"写注册表失败"时仍为 true。
    Q_PROPERTY(bool glassTransparencyOff READ glassTransparencyOff NOTIFY glassTransparencyOffChanged)

public:
    explicit Backdrop(QObject *parent = nullptr);
    ~Backdrop() override;

    /// 绑定主窗（可重复调用；HWND 变了会自动重挂）
    Q_INVOKABLE void attach(QWindow *window);

    /// 重新挂一次（窗口可见性/全屏切换后样式位被 Qt 改写时用）
    Q_INVOKABLE void refresh();

    bool enabled() const { return m_enabled; }
    void setEnabled(bool on);

    /// 当前系统是否支持 DWM 亚克力（Win11 22H2+）
    bool available() const;

    /// 系统「透明效果」开关是否关闭（关闭时 Acrylic 退化为纯色，不模糊）
    bool glassTransparencyOff() const;

    /// 跟随主题深浅色（影响系统绘制的阴影/圆角取色）
    Q_INVOKABLE void setDark(bool dark);

    /// 诊断：把本进程当前所有顶层/子窗口（hwnd、类名、标题、样式、矩形、可见性）打到日志。
    /// 只用于排查"窗口边缘多出一圈框"来自哪个窗口；MUYUN_UI_DUMP=1 时由 main.cpp 定时调用。
    static void dumpProcessWindows(const char *tag);

    /// 玻璃是否正在接管窗口的非客户区计算。FramelessWindow 的 WM_NCCALCSIZE 分支据此让路：
    /// 两处都想改 rgrc[0]，谁后装谁先收到消息 → 实测是 FramelessWindow 抢先按"缩进一圈边框"
    /// 算（最大化态），把亚克力该用的工作区矩形顶掉，屏幕四边就留出一条边带。
    static bool glassActive();

    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;

signals:
    void enabledChanged();
    void glassTransparencyOffChanged();

private:
    void applyToWindow();          ///< 按 m_enabled 实际改 HWND
    void resetWindowStyles();      ///< 还原 WS_POPUP / 去掉 backdrop
    /// 窗口移动/样式污染后先 DWMSBT_NONE 再 Acrylic，逼 DWM 丢弃旧采样并重合成模糊层。
    void reassertBackdrop();
    /// 剥 WS_CAPTION/WS_THICKFRAME 并让 DWM 重算非客户区。light=true 用于自愈定时器
    /// （样式不脏时不重画整框，避免 4s 内十几次全量重绘闪屏；标题栏带 WS_CAPTION 时
    /// 走脏路径，照样完整清掉）。
    void stripStandardFrame(bool light = false);
    void normalizeAfterRestore();  ///< 最小化→恢复后把异常放大的窗口拉回正确几何
    /// 非几何刷新 DWM 表面：压回无标题栏状态，要求 DWM 重算非客户区并整框重绘。
    /// 不改变窗口位置、尺寸或最大化状态，避免 QML 跟随 +1px nudge 产生尺寸抖动。
    void forceSurfaceRebuild();
    /// 恢复/激活切换时 shell 会把 DWM 非客户区渲染策略（NCRENDERING）重置回默认
    /// ENABLED，DWM 就按"标准窗"重画系统标题栏/描边。这里把非客户区压回玻璃态：
    /// NCRENDERING=DISABLED + BORDER_COLOR=NONE + 剥 WS_CAPTION/WS_THICKFRAME。
    /// 轻量：干净时只两次 DwmSetWindowAttribute + 一次 GetWindowLongPtr，不重画整框。
    /// 供 forceSurfaceRebuild（确保重合成用"无标题栏"状态）与
    /// WM_NCACTIVATE 放行后（防 DefWindowProc 激活处理把 NCRENDERING 重置回来）调用。
    void cleanNonClientFrame();
    /// 窗口是否已离开最小化/任务栏恢复的图标坐标，可安全交给 DWM 做激活合成。
    /// IsIconic 会早于真实几何还原变成 false，因此还必须检查窗口矩形与恢复护栏。
    bool hasSafeDwmGeometry() const;
    /// 在安全几何上同步执行一次 WM_NCACTIVATE 默认处理，随后压回玻璃非客户区。
    /// 返回 DefWindowProcW 的结果；不经过 nativeEventFilter，避免递归。
    qintptr applyNcActivateDefault(bool active, qintptr lParam);
    /// 补放恢复过渡期间缓存的最后一次 WM_NCACTIVATE（只在几何安全后执行）。
    void flushDeferredNcActivate();
    void scheduleDeferredNcActivate(int delayMs);
    /// 首次显示稳定后主动合成一次焦点外观，避免首启必须最小化/恢复才正常着色。
    void composeInitialFocusAppearance();
    void startHealTimer();         ///< 恢复/激活后开启一段持续"剥标准帧+压DWM属性"自愈
    /// 常驻低频样式守护：玻璃开着时每 ~500ms 复核一次样式，发现 WS_CAPTION 被系统/Qt
    /// 带回就当场剥掉并强制 DWM 整窗重合成。与"仅恢复后 4s 的 heal 定时器"互补：用户机
    /// 上 shell 可能在恢复动画/自愈窗口结束之后才把 WS_CAPTION 带回来（或晚于 4s 才画
    /// 标题栏），heal 停表后无人再管 → 标题栏永久留在顶上。常驻守护用低频换覆盖，健康
    /// 态每拍只读一次样式位，开销可忽略；发现脏才做重活。窗口隐藏/全屏/玻璃关闭时停。
    void ensureStyleGuard();

    QWindow *m_window = nullptr;
    bool m_enabled = false;
    bool m_applied = false;        ///< 当前 HWND 上是否已生效（WM_NCCALCSIZE 归零的门闩）
    bool m_dark = true;
    QTimer *m_moveTimer = nullptr; ///< 移动结束防抖：只在拖动停稳后重合成一次
    /// 最小化→恢复后的焦点表面单发清理。观察窗内焦点事件只重启这一发，
    /// 到点执行一次非几何 forceSurfaceRebuild；最小化时停表。
    QTimer *m_focusSurfaceTimer = nullptr;
    /// 恢复后焦点表面观察窗的截止时间（epoch ms，0 表示未启用）。独立于 5s 亚克力
    /// 重挂护栏，覆盖任务管理器关闭等更晚才到来的激活；观察窗内只做非几何表面刷新。
    qint64 m_restoreSurfaceWatchUntilMs = 0;
    /// 任务栏恢复过渡中窗口可能仍在图标坐标但 IsIconic 已为 false。此时同步放行
    /// WM_NCACTIVATE 会让 DWM 在错误坐标合成系统标题栏，因此缓存最后一次真实
    /// 激活状态，等几何安全后用 DefWindowProcW 同步补放一次。
    QTimer *m_deferredNcTimer = nullptr;
    bool m_deferredNcValid = false;
    bool m_deferredNcActive = false;
    qintptr m_deferredNcLParam = 0;
    /// 首次可见后补一次焦点合成；成功后不再重复，窗口/HWND 重绑时复位。
    QTimer *m_initialFocusTimer = nullptr;
    bool m_initialFocusComposed = false;
    QTimer *m_guardTimer = nullptr;///< 常驻样式守护（见 ensureStyleGuard）
    /// 窗口最近一次"正常态"的物理矩形（非最小化、非最大化时的 GetWindowRect 原始像素）。
    /// 任务栏还原时 Windows 会把旧物理尺寸当逻辑尺寸用（×DPR），把窗口放大一档（DWM 借
    /// 机重建窗口框、画出系统标题栏）；存下来用于恢复时检测放大并立即拉回正常矩形。
    QRect m_normalRect;
    /// 刚收到过 SIZE_MINIMIZED（窗口最小化过）。任务栏恢复的 WM_WINDOWPOSCHANGING 只在
    /// 这个标志为真时才做"放大拉回"修正，避免把用户正常放大误判成恢复错位。
    bool m_minimizedPending = false;
    /// 最近一次非最小化态是否为原生最大化。某些最小化命令会先清 WS_MAXIMIZE 再发
    /// SIZE_MINIMIZED，因此不能只在最小化瞬间读样式，必须从稳定态缓存来源。
    bool m_lastMaximized = false;
    /// 本次最小化前是否处于原生最大化态（SIZE_MINIMIZED 时从 m_lastMaximized 复制）。
    /// 最大化窗恢复时矩形天然大于正常矩形，不能套用窗口化恢复的 DPI 放大修正；
    /// 否则会把系统还原的窗口强行改成窗口化，而 WS_MAXIMIZE 位仍在，QML/客户区失配。
    bool m_minimizedFromMaximized = false;
    /// 恢复归一化进行中（多拍 SetWindowPos 期间）。这段时间不把窗口矩形写回 m_normalRect，
    /// 防止把任务栏恢复后"被放大/被弄乱"的错值记进去，下次恢复就失去基准。
    bool m_restoreGuard = false;
    /// 最小化→恢复过渡期间的"亚克力销毁重建护栏"。
    ///
    /// 根因（2026-11-01 实测锁定）：reassertBackdrop() 里"先 DWMSBT_NONE 再 Acrylic"的
    /// 销毁重建序列，若在最小化→任务栏恢复的过渡期间执行（normalizeAfterRestore 的
    /// 0/80/250/600ms 多拍），DWM 会在扩展帧里把系统标题栏（图标+标题+最小化/最大化/关闭）
    /// 画出来并残留在亚克力层下面（用户截图左上角"暮云音乐"白框）。MUYUN_BD_SKIP=backdrop
    /// 实测让白框消失，而 applyToWindow 直接设 Acrylic 从不触发 → 只有"NONE→Acrylic 销毁
    /// 重建"在恢复过渡期间是触发器。这里在恢复稳定（~5s，覆盖 heal 自愈窗口）前只拦
    /// destructive=true 的销毁重建：backdrop 保持 applyToWindow 已设好的 Acrylic，DWM
    /// 不会经过 NONE 态去重画标题栏。稳定坐标上的同值刷新不受影响，否则普通失焦/回焦
    /// 会被 5s 护栏误伤；拖动（WM_MOVE/EXITSIZEMOVE）不在恢复过渡内，照旧走完整
    /// NONE→Acrylic 重采样，"拖完顶框颜色切不回去"的修复不受影响。
    bool m_restoreBackdropHold = false;
    /// 恢复/激活后的持续自愈：DWM 可能在恢复动画/焦点转移的任意一拍才把系统标题栏
    /// 画进窗口帧（用户机器最小化→任务栏恢复必现，前几版固定 60~1400ms 的单拍拦不住
    /// 后到的波次）。用 250ms 重复定时刷 4s，每拍都剥 WS_CAPTION/THICKFRAME + 压回
    /// DWM 非客户区属性 + 重画整框，保证不管 DWM 哪一拍画，都会在下一拍被清掉。
    QTimer *m_healTimer = nullptr;
    int m_healTicks = 0;           ///< 剩余自愈拍数（到 0 停表）
    /// WM_WINDOWPOSCHANGING 里记下的"本次将要变成的窗口矩形"。
    /// **只用于诊断打印**（MUYUN_GLASS_DEBUG 里对照 propos）：非客户区计算已改成直接用
    /// 系统给的 proposed（它本身就等于本次将生效的窗口矩形），不再依赖这份快照 ——
    /// 快照在最大化/全屏往返后可能残留旧坐标，曾把客户区缩到旧尺寸，窗口边上留一圈带子。
    QRect m_pendingRect;
    /// 贴边态（最大化/全屏）下的系统描边/圆角是否已关掉；只在状态切换时下 DWM 指令。
    bool m_edgeHints = false;
    static bool s_glassActive;
};

} // namespace Muyun
