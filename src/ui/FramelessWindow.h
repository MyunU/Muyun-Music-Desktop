#pragma once

#include <QObject>
#include <QAbstractNativeEventFilter>

class QWindow;

namespace Muyun {

/**
 * @brief Windows 无边框窗口的原生缩放/最大化修复
 *
 * 玻璃（Backdrop）接管窗口样式与非客户区：**不再补 WS_THICKFRAME**（DWM 会按标准可缩放
 * 窗画一圈 1px 描边，黑/白框根因，见 Backdrop 45）；缩放走 QML 手动 ResizeHandle +
 * applyWindowGeometry，最大化走 setNativeMaximized(ShowWindow)。本类只负责：
 *  - bindMaxWindow + WM_WINDOWPOSCHANGING：原生最大化贴工作区对齐（修顶部"缺一行"）；
 *  - setMaximizedStyle：同步 WS_MAXIMIZE 位（第三方任务栏工具认 IsZoomed）；
 *  - minimizeWindow：SW_SHOWMINIMIZED（防任务栏恢复烤入系统标题栏）；
 *  - globalCursorLogical：拖动时读系统光标（绕开窗口几何，防拖边正反馈抖动）。
 */
class FramelessWindow : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT
public:
    explicit FramelessWindow(QObject *parent = nullptr);
    ~FramelessWindow() override;

    /// 绑定"样式位同步"用的窗口句柄。刻意与 attach 分开：
    /// setMaximizedStyle 只想动 WS_MAXIMIZE 一个位，不碰缩放的样式位。
    void bindMaxWindow(QWindow *window);
    /// 手动最大化时把 WS_MAXIMIZE 样式位补上/摘掉（第三方任务栏工具如 TranslucentTB
    /// 靠 IsZoomed() 认"最大化"；我们手动改几何从不带这个位 → 工具认不出）
    Q_INVOKABLE void setMaximizedStyle(bool on);

    /// 边缘拖拽缩放的**原子**几何写入：一次 setGeometry(x,y,w,h) → 平台层一次
    /// SetWindowPos（移动+缩放同一拍完成）。
    /// QML 里分别赋 width 再赋 x（或 height 再赋 y）看着等价，实际是两次独立的
    /// SetWindowPos：第一次先把窗口向右/向下撑开、第二次才把左/上边挪过去 ——
    /// 一帧内两次几何跳变，拖左/上边框时整界面就是肉眼可见的"激烈抖动"（右/下只改
    /// 一个维度所以不抖，正好对上用户报的症状）。必须一次写全。
    Q_INVOKABLE void applyWindowGeometry(int x, int y, int w, int h);

    /// 方案②：走 Windows 原生最大化（ShowWindow SW_MAXIMIZE），而不是手动赋几何。
    /// 好处：IsZoomed() 为真、任务栏工具/贴边/最小化后从任务栏恢复都按系统行为走，
    /// 还原目标由系统自己记（QML 不用再存 _rx/_ry/_rw/_rh）。
    /// 副作用处理：无边框 WS_POPUP 窗被 Windows 最大化后会整体下移一个标题栏高度
    /// （实测 1536x816 的窗落在 y=24）→ 这里补一次 SetWindowPos 对齐工作区。
    /// 返回 false 表示没有窗口句柄（非 Windows / 未 bind），QML 侧应退回手动几何方案。
    Q_INVOKABLE bool setNativeMaximized(bool on);
    /// 当前是否处于原生最大化态（IsZoomed）
    Q_INVOKABLE bool isNativeMaximized() const;

    /// 最小化到任务栏。根因修复（2026-11-01）：Qt 的 showMinimized() 走 SW_MINIMIZE
    /// **不激活**，窗口最小化后处于非激活态；任务栏/系统恢复时 shell 会先激活仍在图标
    /// 位置的窗口再还原几何，DWM 在那一拍把系统标题栏（图标+标题）烤进窗口表面，恢复后
    /// 左上角留下"暮云音乐"白框。改用 SW_SHOWMINIMIZED（最小化**并激活**）后，窗口最小化
    /// 期间保持激活态，恢复时不会发生"激活→还原"的错序，白框不再产生（实测锁定）。
    /// QML 的 `-` 按钮调用这个而不是 showMinimized()。
    Q_INVOKABLE void minimizeWindow();

    /// 当前鼠标全局位置（逻辑像素，Windows 下直接读系统光标，不依赖窗口自身位置）。
    /// QML 的 mapToGlobal(m.x, m.y) 在窗口被拖动时会把「窗口新位置」和「鼠标旧局部坐标」
    /// 混在一起算出错的全局点，拖左/上边形成正反馈 → 剧烈抖动；这里绕开窗口几何，
    /// 取真实光标，天然稳定。
    Q_INVOKABLE QPointF globalCursorLogical() const;

    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;

private:
    QWindow *m_window = nullptr;      ///< 原生过滤器用（GUI 不 attach，保持 null；见类注释）
    QWindow *m_maxWindow = nullptr;   ///< 手动最大化样式位用
};

} // namespace Muyun
