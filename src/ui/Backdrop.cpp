#include "Backdrop.h"
#include "WindowHwnd.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>
#include <QTimer>
#include <QWindow>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#include <windowsx.h>
#endif

#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_NONE
#define DWMWA_COLOR_NONE 0xFFFFFFFE
#endif
// ⚠ 真实枚举值（对照 E:/Qt/Tools/Tools/mingw1310_64/.../dwmapi.h）：
//   DWMWA_NCRENDERING_POLICY = 2（紧跟 DWMWA_NCRENDERING_ENABLED=1），
//   DWMNCRP_USEWINDOWSTYLE=0 / DWMNCRP_DISABLED=1 / DWMNCRP_ENABLED=2。
//   注意 DWMWA_WINDOW_CORNER_PREFERENCE 才是 33 —— 前面曾把 NCRENDERING 误设成 33，
//   等于去写"圆角偏好"属性，真正的非客户区渲染策略从未被禁用 → 标题栏照画。这里
//   显式锁定为 2（头文件枚举值已正确，只作防呆，避免再被误改成 33）。
#ifndef DWMWA_NCRENDERING_POLICY
#define DWMWA_NCRENDERING_POLICY 2
#endif

namespace Muyun {

namespace {
#ifdef Q_OS_WIN
constexpr int kCornerRound     = 2;   ///< DWMWCP_ROUND
constexpr int kCornerDoNotRound = 1;  ///< DWMWCP_DONOTROUND
constexpr int kNoRender        = 1;   ///< DWMNCRP_DISABLED=1：DWM **不**画非客户区（标题栏/按钮/描边）
constexpr int kRenderEnabled   = 2;   ///< DWMNCRP_ENABLED=2：DWM 按系统窗口规则渲染非客户区

/// DPI 感知枚举名（诊断打印用）。GetProcessDpiAwareness/GetWindowDpiAwareness 都返回这套值。
const char *dpiAwareName(int a)
{
    switch (a) {
    case 0: return "UNAWARE";
    case 1: return "SYSTEM";
    case 2: return "PERMON";
    case 3: return "PERMONV2";
    default: return "?";
    }
}

/// 读进程 DPI 感知（shcore.dll 的 GetProcessDpiAwareness，只能区分到 PER_MONITOR，
/// 区分不了 PER_MONITOR_V2——那个要靠 GetWindowDpiAwarenessContext 对常量）。
/// 只在诊断路径用；shcore 未链接，用 GetProcAddress 拿，拿不到就当 -1。
int processDpiAwareness()
{
    using Fn = HRESULT(WINAPI *)(HANDLE, int *);
    static Fn fn = []() -> Fn {
        if (HMODULE m = GetModuleHandleW(L"shcore.dll"))
            return reinterpret_cast<Fn>(GetProcAddress(m, "GetProcessDpiAwareness"));
        return nullptr;
    }();
    int a = -1;
    if (fn && SUCCEEDED(fn(nullptr, &a))) return a;
    return -1;
}

/// 读窗口 DPI 感知上下文并映射成 DPI_AWARENESS 值（0..3，V2=3）。Win11 的
/// shcore.dll 不再导出 GetWindowDpiAwareness，改用 user32 的 GetWindowDpiAwarenessContext；
/// 返回的上下文指针要跟四个已知常量（-1..-4）比对。拿不到就 -1。
int windowDpiAwareness(HWND hwnd)
{
    using GetCtx = HANDLE(WINAPI *)(HWND);
    using AreEq  = BOOL(WINAPI *)(HANDLE, HANDLE);
    static GetCtx getCtx = []() -> GetCtx {
        if (HMODULE m = GetModuleHandleW(L"user32.dll"))
            return reinterpret_cast<GetCtx>(GetProcAddress(m, "GetWindowDpiAwarenessContext"));
        return nullptr;
    }();
    static AreEq areEq = []() -> AreEq {
        if (HMODULE m = GetModuleHandleW(L"user32.dll"))
            return reinterpret_cast<AreEq>(GetProcAddress(m, "AreDpiAwarenessContextsEqual"));
        return nullptr;
    }();
    if (!getCtx || !areEq) return -1;
    HANDLE ctx = getCtx(hwnd);
    if (!ctx) return -1;
    // 常量：UNAWARE=-1 SYSTEM=-2 PER_MONITOR=-3 PER_MONITOR_V2=-4
    const int known[] = { 3, 2, 1, 0 };
    const LONG_PTR vals[] = { -4, -3, -2, -1 };
    for (int i = 0; i < 4; ++i) {
        if (areEq(ctx, reinterpret_cast<HANDLE>(vals[i]))) return known[i];
    }
    return -1;
}

/// 全屏/贴边态：DWM 的圆角与 1px 描边必须关掉。
/// 全屏窗是 WS_POPUP，系统不当它是"最大化"，圆角偏好（=ROUND）会一直生效 →
/// 屏幕四角被切掉、看上去像"整块屏被套了一个黑框"；描边则会在边缘画一条浅线。
/// 另外禁用 DWM 非客户区渲染：窗口失焦时 DWM 会画"非活动标题栏"（左上角白带）
/// 和一圈描边（有焦深色=黑框、失焦浅色=白框），QML 在应用层盖不住 DWM 合成层。
void suppressSystemFrame(HWND hwnd)
{
    int corner = kCornerDoNotRound;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    int ncr = kNoRender;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncr, sizeof(ncr));
    DWORD borderNone = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderNone, sizeof(borderNone));
}

/// Win11 22H2（build 22621）起才有 DWMWA_SYSTEMBACKDROP_TYPE
bool osSupportsBackdrop()
{
    static const bool ok = []() {
        OSVERSIONINFOEXW vi{};
        vi.dwOSVersionInfoSize = sizeof(vi);
        // RtlGetVersion 不受兼容层撒谎影响（GetVersionEx 会报 6.2）
        using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOEXW *);
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
            auto fn = reinterpret_cast<RtlGetVersionFn>(
                reinterpret_cast<void *>(GetProcAddress(nt, "RtlGetVersion")));
            if (fn && fn(&vi) == 0) return vi.dwBuildNumber >= 22621;
        }
        return false;
    }();
    return ok;
}

/// 系统「透明效果」开关（设置 → 个性化 → 颜色 → 透明效果）。
/// 关掉后 DWM Acrylic 会退化成纯色、不做模糊 —— 实测 2026-12-31：EnableTransparency=0
/// 时 WS_POPUP|WS_THICKFRAME 请求 Acrylic 只得到均匀灰；=1 才有模糊。
/// 开关在 HKCU\...\Themes\Personalize\EnableTransparency（REG_DWORD，缺省视为开）。
/// ⚠ 2027-01-01：此检查**不**放进 available()。之前放进 available() 导致系统关了透明效果时
///   整个毛玻璃设置区被禁用（opacity 0.45、开关不可点），用户看着"默认锁定开但没打开"。
///   现在 available() 只判断系统能力（Win11 22H2+），开关始终可点；是否真模糊由 DWM 决定，
///   系统关着透明效果时由 QML 显示提示（glassTransparencyOff）。
bool systemTransparencyEnabled()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return true;   // 读不到就按默认（开）处理，别误伤
    DWORD value = 1;
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(key, L"EnableTransparency", nullptr, &type,
                                     reinterpret_cast<LPBYTE>(&value), &size);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || type != REG_DWORD) return true;
    return value != 0;
}

/// 只认主屏合成器可用（远程桌面/无 DWM 时 backdrop 无效，避免白忙）
bool compositionEnabled()
{
    BOOL on = FALSE;
    return SUCCEEDED(DwmIsCompositionEnabled(&on)) && on;
}

/// 把系统「透明效果」打开（写 HKCU，无需管理员权限），让 DWM 的亚克力恢复模糊。
/// 其他用户的机器默认是关闭状态（EnableTransparency=0），只提示用户去改系统设置不可靠，
/// 所以程序启用毛玻璃时自动打开；写失败（只读注册表/组策略）返回 false，界面仍显示提示。
bool enableSystemTransparency()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return false;
    const DWORD value = 1;
    const LONG rc = RegSetValueExW(key, L"EnableTransparency", 0, REG_DWORD,
                                   reinterpret_cast<const BYTE *>(&value), sizeof(value));
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) return false;
    // 广播主题/个性化变化：DWM 重新读取 EnableTransparency 并给已有窗口重着色。
    // WM_SETTINGCHANGE 的 lParam 用 "ImmersiveColorSet"（Win11 颜色/透明效果变化的消息名）。
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        reinterpret_cast<LPARAM>(L"ImmersiveColorSet"),
                        SMTO_ABORTIFHUNG, 1000, nullptr);
    return true;
}

/// 旧式亚克力通道：SetWindowCompositionAttribute(WCA_ACCENT_POLICY=19) + ACCENT_ENABLE_ACRYLICBLURBEHIND=3。
/// ⚠ 为什么不用 DWM 官方的 DWMWA_SYSTEMBACKDROP_TYPE(38)：实测（2027-01-01）
///   纯 WS_POPUP 请求 backdrop 只给均匀暗色不模糊；补 WS_THICKFRAME 才模糊，但 DWM 会给带
///   WS_THICKFRAME 的窗口画 1px 描边（白边回归），DWMWA_BORDER_COLOR 设了无效。
///   旧通道 + 纯 WS_POPUP：EnableTransparency=1 时真模糊且**没有描边**（t24 实测）。
///   系统透明效果关闭时它也退化（实测 tr=0 整块黑），和 DWM 通道一样被系统开关挡住。
struct AccentPolicy {
    DWORD AccentState;
    DWORD AccentFlags;
    DWORD GradientColor;
    DWORD AnimationId;
};
struct WindowCompositionAttribData {
    DWORD Attribute;
    PVOID pData;
    SIZE_T DataSize;
};
using SetWindowCompositionAttributeFn = BOOL(WINAPI *)(HWND, WindowCompositionAttribData *);

/// 返回是否成功调到了 API（false = 旧系统没有这个导出，退回 DWM 通道）。
bool setAccentAcrylic(HWND hwnd, DWORD gradientColor)
{
    static SetWindowCompositionAttributeFn fn = []() -> SetWindowCompositionAttributeFn {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        return u ? reinterpret_cast<SetWindowCompositionAttributeFn>(
                       reinterpret_cast<void *>(GetProcAddress(u, "SetWindowCompositionAttribute")))
                 : nullptr;
    }();
    if (!fn) return false;
    AccentPolicy ap{};
    ap.AccentState = 3;                 // ACCENT_ENABLE_ACRYLICBLURBEHIND
    ap.AccentFlags = 0;
    ap.GradientColor = gradientColor;   // ABGR（0 = 不染色，纯模糊）
    ap.AnimationId = 0;
    WindowCompositionAttribData data{ 19 /* WCA_ACCENT_POLICY */, &ap, sizeof(ap) };
    return fn(hwnd, &data) != FALSE;
}

/// 关掉旧式 accent（切回不透明观感）。
void clearAccent(HWND hwnd)
{
    static SetWindowCompositionAttributeFn fn = []() -> SetWindowCompositionAttributeFn {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        return u ? reinterpret_cast<SetWindowCompositionAttributeFn>(
                       reinterpret_cast<void *>(GetProcAddress(u, "SetWindowCompositionAttribute")))
                 : nullptr;
    }();
    if (!fn) return;
    AccentPolicy ap{};
    ap.AccentState = 0;   // ACCENT_DISABLED
    WindowCompositionAttribData data{ 19, &ap, sizeof(ap) };
    fn(hwnd, &data);
}
#endif
} // namespace

void Backdrop::dumpProcessWindows(const char *tag)
{
#ifdef Q_OS_WIN
    struct Ctx {
        DWORD pid;
        const char *tag;
    } ctx{GetCurrentProcessId(), tag};

    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto *c = reinterpret_cast<Ctx *>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != c->pid) return TRUE;
            wchar_t cls[128]{}, title[256]{};
            GetClassNameW(h, cls, 128);
            GetWindowTextW(h, title, 256);
            RECT wr{};
            GetWindowRect(h, &wr);
            const LONG_PTR st = GetWindowLongPtr(h, GWL_STYLE);
            const LONG_PTR ex = GetWindowLongPtr(h, GWL_EXSTYLE);
            int kids = 0;
            EnumChildWindows(h, [](HWND, LPARAM n) -> BOOL {
                ++*reinterpret_cast<int *>(n);
                return TRUE;
            }, reinterpret_cast<LPARAM>(&kids));
            qInfo().noquote()
                << QStringLiteral("[ui] %1 hwnd=%2 class=%3 title=%4 vis=%5 style=%6 ex=%7"
                                  " thick=%8 caption=%9 popup=%10 layered=%11 tool=%12"
                                  " rect=%13,%14,%15,%16 kids=%17")
                       .arg(QString::fromLatin1(c->tag),
                            QString::number(reinterpret_cast<quintptr>(h), 16),
                            QString::fromWCharArray(cls), QString::fromWCharArray(title),
                            QString::number(IsWindowVisible(h) ? 1 : 0),
                            QStringLiteral("0x%1").arg(st, 8, 16, QLatin1Char('0')),
                            QStringLiteral("0x%1").arg(ex, 8, 16, QLatin1Char('0')),
                            QString::number((st & WS_THICKFRAME) ? 1 : 0),
                            QString::number((st & WS_CAPTION) ? 1 : 0),
                            QString::number((st & WS_POPUP) ? 1 : 0),
                            QString::number((ex & WS_EX_LAYERED) ? 1 : 0),
                            QString::number((ex & WS_EX_TOOLWINDOW) ? 1 : 0))
                       .arg(wr.left)
                       .arg(wr.top)
                       .arg(wr.right)
                       .arg(wr.bottom)
                       .arg(kids);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
#else
    Q_UNUSED(tag)
#endif
}

Backdrop::Backdrop(QObject *parent) : QObject(parent)
{
    qApp->installNativeEventFilter(this);
    // 移动/缩放结束的防抖：拖动过程中 WM_MOVE 高频触发，不能每帧都重发 DWM 属性
    // （会闪）；等停稳 120ms 后再重合成一次。
    m_moveTimer = new QTimer(this);
    m_moveTimer->setSingleShot(true);
    m_moveTimer->setInterval(120);
    // 移动/缩放结束：完整销毁重建（修"拖完顶框颜色切不回去"）
    connect(m_moveTimer, &QTimer::timeout, this, &Backdrop::reassertBackdrop);
    // 最小化→恢复后的焦点事件只合并到这一个单发定时器。到点做一次非几何表面清理，
    // 不再通过改变窗口尺寸迫使 DWM 重建，避免 QML 跟随临时尺寸产生抖动。
    m_focusSurfaceTimer = new QTimer(this);
    m_focusSurfaceTimer->setSingleShot(true);
    m_focusSurfaceTimer->setInterval(300);
    connect(m_focusSurfaceTimer, &QTimer::timeout, this, [this]() {
        const bool dbg = !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG");
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (!m_restoreSurfaceWatchUntilMs || now > m_restoreSurfaceWatchUntilMs) {
            if (dbg) qInfo("[bd] focusSurface skip=expired t=%lld until=%lld", now,
                           m_restoreSurfaceWatchUntilMs);
            return;
        }
        // 恢复归一化仍在改几何时等它结束，避免在同一轮恢复里交错刷新表面。
        if (m_restoreGuard) {
            if (dbg) qInfo("[bd] focusSurface retry=guard t=%lld", now);
            m_focusSurfaceTimer->start(160);
            return;
        }
        // 窗口还在图标位置时不碰 DWM 表面，等系统真正完成还原后再执行一次。
        HWND hwnd = hwndWithoutCreating(m_window);
        if (hwnd && IsIconic(hwnd)) {
            if (dbg) qInfo("[bd] focusSurface retry=iconic t=%lld", now);
            m_focusSurfaceTimer->start(160);
            return;
        }
        const LONG_PTR style = hwnd ? GetWindowLongPtr(hwnd, GWL_STYLE) : 0;
        if (dbg)
            qInfo("[bd] focusSurface fire t=%lld hold=%d guard=%d iconic=%d zoom=%d style=%#lx",
                  static_cast<long long>(now), m_restoreBackdropHold ? 1 : 0,
                  m_restoreGuard ? 1 : 0, hwnd && IsIconic(hwnd) ? 1 : 0,
                  hwnd && IsZoomed(hwnd) ? 1 : 0, static_cast<unsigned long>(style));
        forceSurfaceRebuild();
    });
    m_deferredNcTimer = new QTimer(this);
    m_deferredNcTimer->setSingleShot(true);
    connect(m_deferredNcTimer, &QTimer::timeout,
            this, &Backdrop::flushDeferredNcActivate);
    // applyToWindow() 首次完成时可能还没有收到可用的 WM_NCACTIVATE。稍等一轮显示/渲染
    // 稳定后主动合成焦点外观，避免首启必须缩小恢复一次才出现正确的亚克力着色。
    m_initialFocusTimer = new QTimer(this);
    m_initialFocusTimer->setSingleShot(true);
    m_initialFocusTimer->setInterval(280);
    connect(m_initialFocusTimer, &QTimer::timeout,
            this, &Backdrop::composeInitialFocusAppearance);
    // 常驻样式守护（默认停，applyToWindow 里按玻璃开关启停）。低频 500ms 复查：健康态
    // 每拍只一次 GetWindowLongPtr，开销可忽略；只有发现 WS_CAPTION 被带回才做重活。
    m_guardTimer = new QTimer(this);
    m_guardTimer->setInterval(500);
    connect(m_guardTimer, &QTimer::timeout, this, &Backdrop::ensureStyleGuard);
#ifdef Q_OS_WIN
    // 诊断：MUYUN_GLASS_DEBUG=1 时每秒打一次窗口/客户区几何差（白框排查用，后台静默）。
    // 差 = 0 才说明客户区真的铺满窗口；>0 就是系统边框/拖动框留下来的band。
    if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        auto *t = new QTimer(this);
        t->setInterval(1000);
        QObject::connect(t, &QTimer::timeout, this, [this]() {
            if (!m_window) return;
            HWND h = hwndWithoutCreating(m_window);
            if (!h) return;
            RECT wr{}, cr{};
            if (!GetWindowRect(h, &wr) || !GetClientRect(h, &cr)) return;
            const LONG_PTR st = GetWindowLongPtr(h, GWL_STYLE);
            // 回读 DWM 的两个关键属性：描边色（NONE 才不会画那圈 1px 亮线）与圆角偏好。
            // 只打数字，便于判断"边上那条线"是系统画的还是 QML 画的。
            DWORD border = 0xFFFFFFFF;
            DwmGetWindowAttribute(h, DWMWA_BORDER_COLOR, &border, sizeof(border));
            int corner = -1;
            DwmGetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
        // DPI 感知 + 最小化前的"正常位置"（WINDOWPLACEMENT.normalPosition）：
        // 任务栏还原的放大怀疑就出在这 —— 若恢复把旧物理尺寸当逻辑用，normalPosition
        // 里存的矩形坐标系会露馅（进程/窗口感知变化、或尺寸本身被放大一档）。
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        GetWindowPlacement(h, &wp);
        UINT dpi = GetDpiForWindow(h);
            qInfo("[bd] tick vis=%d zoom=%d thick=%d popup=%d win=%ld,%ld,%ld,%ld client=%dx%d"
              " diff=%dx%d border=%#lx corner=%d dpi=%u aware=proc:%s/win:%s"
              " norm=%d,%d %dx%d show=%d",
                  m_window->isVisible() ? 1 : 0, IsZoomed(h) ? 1 : 0,
                  (st & WS_THICKFRAME) ? 1 : 0, (st & WS_POPUP) ? 1 : 0, wr.left, wr.top,
                  wr.right, wr.bottom, cr.right, cr.bottom,
                  (wr.right - wr.left) - (cr.right - cr.left),
                  (wr.bottom - wr.top) - (cr.bottom - cr.top),
              static_cast<unsigned long>(border), corner,
              dpi, dpiAwareName(processDpiAwareness()), dpiAwareName(windowDpiAwareness(h)),
              wp.rcNormalPosition.left, wp.rcNormalPosition.top,
              wp.rcNormalPosition.right - wp.rcNormalPosition.left,
              wp.rcNormalPosition.bottom - wp.rcNormalPosition.top,
              static_cast<int>(wp.showCmd));
        });
        t->start();
    }
#endif
}

Backdrop::~Backdrop() = default;

bool Backdrop::s_glassActive = false;

bool Backdrop::glassActive()
{
    return s_glassActive;
}

bool Backdrop::available() const
{
#ifdef Q_OS_WIN
    return osSupportsBackdrop() && compositionEnabled();
#else
    return false;
#endif
}

bool Backdrop::glassTransparencyOff() const
{
#ifdef Q_OS_WIN
    return !systemTransparencyEnabled();
#else
    return false;
#endif
}

void Backdrop::attach(QWindow *window)
{
    if (m_window == window && m_applied == m_enabled) return;
    m_window = window;
    m_applied = false;
    m_initialFocusComposed = false;
    m_deferredNcValid = false;
    if (m_deferredNcTimer) m_deferredNcTimer->stop();
    if (m_initialFocusTimer) m_initialFocusTimer->stop();
    if (m_window) {
        // 窗口若还没落 HWND（未显示），等第一次可见再挂
        QObject::connect(m_window, &QWindow::visibleChanged, this,
                         [this]() { if (m_window && m_window->isVisible()) applyToWindow(); });
        applyToWindow();
    } else {
        emit enabledChanged();
    }
}

void Backdrop::refresh()
{
    if (!m_window) return;
    m_applied = false;
    // F11 全屏：样式位由 Qt 接管，别跟它抢（退出全屏时这次信号会再把 backdrop 挂回来）。
    // 但圆角/描边必须当场关掉：全屏窗是 WS_POPUP，系统不当它是最大化，之前设的
    // DWMWCP_ROUND 会留着 → 屏幕四个角被切掉，看起来就是"全屏后多了一圈黑框"。
    if (m_window->visibility() == QWindow::FullScreen) {
#ifdef Q_OS_WIN
        if (HWND h = hwndWithoutCreating(m_window)) suppressSystemFrame(h);
#endif
        return;
    }
    // ⚠ 必须延到下一轮事件循环再挂：visibleChanged/visibilityChanged 是在 Qt 自己的
    // 状态切换**过程中**发的，此刻同步改样式会被 Qt 随后的 SetWindowPos/SetWindowLongPtr
    // 覆盖，留下"样式已加边框、客户区却没归零"的半截状态 → DWM 把系统标题栏画出来
    // （v1.4.0 实测：F11 全屏往返后再最大化，系统标题栏糊在应用顶上）。延后一拍等 Qt 收工。
    QTimer::singleShot(0, this, [this]() { applyToWindow(); });
    // 最小化→恢复/任务栏还原这条路径，Qt 会在更晚的某一拍才整份重写样式（把 WS_CAPTION
    // 带回来）。singleShot(0) 只够拦住"同步那一次"，拦不住 Qt 的**晚到**写入。所以这里再
    // 排多拍复查：恢复动画/焦点转移/样式整写可能在几百 ms 内分几波来，单拍 180ms 拦不住
    // 后到的波次。每拍都剥样式 + 强制 DWM 重合成（丢掉已画的标题栏/描边像素）。
    static const int kStripDelaysMs[] = { 60, 180, 400, 800, 1400 };
    for (int d : kStripDelaysMs)
        QTimer::singleShot(d, this, [this]() { stripStandardFrame(); });
}

void Backdrop::setEnabled(bool on)
{
    if (m_enabled == on) return;
    m_enabled = on;
    applyToWindow();
    emit enabledChanged();
}

void Backdrop::setDark(bool dark)
{
    if (m_dark == dark) return;
    m_dark = dark;
    // 只需重刷 DWM 属性（样式不必再动）
    applyToWindow();
}

void Backdrop::reassertBackdrop()
{
#ifdef Q_OS_WIN
    if (!m_window || !m_enabled || !available()) return;
    if (m_window->visibility() == QWindow::FullScreen) return;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;

    // ---- 移动后重挂亚克力：修"顶框被底层颜色污染、拖完不切换回来" ----
    // 根因（用户 2026-10-31 报）：DWM 的 Acrylic backdrop 在某些 GPU/驱动上不随窗口
    // 位置更新。窗口拖动时 backdrop 采样的是"移动前"背后的内容，顶框（窗口上部那圈
    // 渐变带）就停留在旧底色的颜色上，松手也不重采样 → 拖完颜色切不回去。
    // 解法：移动停稳后把 backdrop 类型重设一遍（同值重设也足以让 DWM 重新合成），
    // 并扩展 frame 到整窗。样式位不动（那是 45 之后精心调出来的，动它会带回描边）。
    if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
        qInfo("[bd] reassert backdrop after move");
    const QString skip = QString::fromLocal8Bit(qgetenv("MUYUN_BD_SKIP"));
    if (!skip.contains(QStringLiteral("backdrop"), Qt::CaseInsensitive)) {
        // ⚠ 根因（2026-11-01 实测锁定）：最小化→任务栏恢复的过渡期间（m_restoreBackdropHold
        //   为真），**绝不做"NONE→Acrylic"销毁重建**。窗口刚被 DWM 从图标位置恢复，此刻把
        //   backdrop 归 NONE 再设 Acrylic，DWM 会在扩展帧里重新画一遍系统标题栏（图标+
        //   "暮云音乐"+最小化/最大化/关闭），且残留在亚克力层下清不掉（MUYUN_BD_SKIP=backdrop
        //   实测白框消失；applyToWindow 直接设 Acrylic 从不触发）。backdrop 保持 applyToWindow
        //   已设好的 Acrylic 即可，DWM 不会经过 NONE 态去重画标题栏。拖动（非恢复过渡）照旧
        //   走完整 NONE→Acrylic，修"拖完顶框颜色切不回去"。
        // 恢复过渡期间绝不经过 NONE 中间态，否则 DWM 会在图标坐标把系统标题栏
        // 重新合成进窗口表面。其余时机保持完整的 NONE→Acrylic 重采样。
        if (!m_restoreBackdropHold && hasSafeDwmGeometry()) {
            // 旧 accent 通道的重采样：先关再开（同值重设 DWM 不重排），窗口移动后
            // 让 DWM 重新采样背后内容。最小化→恢复过渡期（m_restoreBackdropHold）不做
            // 销毁重建，避免 DWM 在图标坐标重合成表面。
            clearAccent(hwnd);
            setAccentAcrylic(hwnd, 0);
        }
    }
    if (!skip.contains(QStringLiteral("extend"), Qt::CaseInsensitive)) {
        // ⚠ 根因（2026-11-01 实测锁定）：`DwmExtendFrameIntoClientArea(-1)` 不能在窗口
        //   最小化（IsIconic）期间调用。窗口已落到 (-32000,-32000) 的图标位置，DWM 会把
        //   这段"扩展玻璃帧"缓存到错误坐标，恢复后就在屏幕原点画出一条带图标/标题/按钮的
        //   系统标题栏（用户截图左上角 "暮云音乐" 白框），而且它不在主窗像素里（PrintWindow
        //   抓不到、WindowFromPoint 命中的是桌面），所以之前查 DWM/样式位全都白费。最小化
        //   期间把扩展帧归零，等恢复稳定后再重挂 -1（该操作在正常位置安全，单独实测不复发）。
        MARGINS mg{0, 0, 0, 0};
        if (hasSafeDwmGeometry()) {
            mg = {-1, -1, -1, -1};
        }
        DwmExtendFrameIntoClientArea(hwnd, &mg);
    }
    RedrawWindow(hwnd, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
#endif
}

void Backdrop::stripStandardFrame(bool light)
{
#ifdef Q_OS_WIN
    if (!m_window) return;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;

    // 剥掉会让 DWM 当"标准窗"的样式位。DWM 只要看到 WS_CAPTION 就画真标题栏（左上角
    // 最小化/最大化/关闭三连钮）；WS_THICKFRAME 则画一圈 1px 描边。两者在最小化→恢复、
    // 任务栏还原、置顶切换这类"系统整份重写样式"的路径上会被 Qt/系统带回来。
    // ⚠ 连 WS_SYSMENU|WS_MINIMIZEBOX|WS_MAXIMIZEBOX 一起剥：这三者必须配 WS_CAPTION，
    //   留下它们（无 CAPTION）就是非法组合，Windows 在状态切换时会自动补回 WS_CAPTION，
    //   补完又画标题栏 → 前一版只剥 CAPTION 反复被补，治标不治本。
    // ⚠ 同时**强制补回 WS_POPUP**（方案A）：一旦某个过渡把 WS_POPUP 也剥掉，窗口就变成
    //   裸 WS_OVERLAPPED 标准窗，shell 恢复时会自动补 CAPTION。popup 永远不是标准窗。
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    const LONG_PTR kStdBits = WS_CAPTION
                            | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    const bool dirty = (style & kStdBits) != 0 || (style & WS_POPUP) == 0;

    if (dirty) {
        const LONG_PTR clean = (style & ~static_cast<LONG_PTR>(kStdBits)) | WS_POPUP;
        SetWindowLongPtr(hwnd, GWL_STYLE, clean);
        // ⚠ 必须 SWP_FRAMECHANGED：只 SetWindowLongPtr 不刷 frame，DWM 会继续按"有标题栏"
        //   画非客户区（上一版漏了这步，最小化→恢复后左上角系统标题栏必现）。重算非客户区
        //   才能让 DWM 丢掉已画的标题栏，同时 RDW_FRAME 清残留像素。
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                         | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
            qInfo("[bd] stripStandardFrame %#lx -> %#lx", static_cast<unsigned long>(style),
                  static_cast<unsigned long>(clean));
    }

    // ⚠ 最小化→任务栏恢复时 DWM 会把非客户区渲染策略重置回默认（ENABLED），于是即使
    //   WS_CAPTION 已被剥掉，DWM 仍按"标准窗"画标题栏/描边（用户实测：样式位 0 但左上角
    //   系统标题栏仍在）。所以这里**每拍都**把 DWM 属性压回玻璃态：
    //   - NCRENDERING=DISABLED：DWM 不再画任何非客户区（标题栏/按钮/描边）
    //   - BORDER_COLOR=NONE：不画那圈 1px 描边（DWMWA_COLOR_NONE）
    //   - 圆角偏好：贴边态 DONOTROUND，窗口态 ROUND
    int ncr = kNoRender;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncr, sizeof(ncr));
    DWORD borderNone = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderNone, sizeof(borderNone));
    const bool edge = IsZoomed(hwnd) || m_window->visibility() == QWindow::FullScreen;
    int corner = edge ? kCornerDoNotRound : kCornerRound;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    if (dirty) {
        // ⚠ 关键：DWM 可能已把标题栏合成进窗口帧了，光剥样式 + FRAMECHANGED 不足以让 DWM
        //   丢弃那些像素。强制重挂 backdrop：先归零再设回 Acrylic + 重扩 frame，逼 DWM 按
        //   "无标题栏"的当前样式整窗重合成一遍，已画的非客户区才会被覆盖/丢弃。
        reassertBackdrop();
        // 再补一发更狠的：frame 归零→重扩 + 整窗(含 frame)重画 + 等 DWM 收工。某些 DWM 版本
        // 对"同值"的 backdrop/扩展指令不重排，只有几何/状态真变才重算；归零再重扩是明确
        // 的"重新计算非客户区"指令，DwmFlush 确保这一轮合成真正完成（否则标题栏像素排队
        // 到下一帧、可能又被 DWM 按旧状态画回来）。
        MARGINS zero{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(hwnd, &zero);
        // ⚠ 同上：最小化期间不重挂 -1（会把扩展帧画到错误坐标，恢复后左上角冒系统栏）。
        //   恢复稳定后由 normalizeAfterRestore / reassertBackdrop 在正常位置重挂。
        if (!IsIconic(hwnd)) {
            MARGINS mg{-1, -1, -1, -1};
            DwmExtendFrameIntoClientArea(hwnd, &mg);
        }
        RedrawWindow(hwnd, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        DwmFlush();
    } else if (!light) {
        // 没污染样式时也轻刷一遍整框，覆盖 DWM 可能刚画上又没被 QML 盖住的一圈。
        // （自愈定时器的 light 路径跳过这步：样式没脏说明没有标题栏要清，不必反复重绘。）
        RedrawWindow(hwnd, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }
#endif
}

void Backdrop::ensureStyleGuard()
{
#ifdef Q_OS_WIN
    // 常驻低频样式守护：只在玻璃开着、窗口可见、非全屏时工作。全屏窗是 WS_POPUP（无
    // CAPTION），样式归 Qt 管，别去碰；隐藏/关玻璃时 applyToWindow 已停表。
    if (!m_window || !m_enabled || !m_window->isVisible()) return;
    if (m_window->visibility() == QWindow::FullScreen) return;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;
    // 最小化态：窗口已落到图标位置，系统正在管理它的显示状态，别在这时改样式/刷 frame
    // （等恢复路径的 normalizeAfterRestore + heal 再管）。
    if (IsIconic(hwnd)) return;
    // ① 直接看样式位：WS_CAPTION 被带回（用户机 shell 恢复路径）→ 完整剥除+强制重合成。
    const LONG_PTR kStdBits = WS_CAPTION
                            | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    const LONG_PTR stNow = GetWindowLongPtr(hwnd, GWL_STYLE);
    const bool styleDirty = (stNow & kStdBits) != 0 || (stNow & WS_POPUP) == 0;
    // ② 再看 DWM 非客户区渲染策略：shell 可能把它重置回默认(ENABLED)，DWM 就按"标准窗"
    //    重画标题栏/描边（即使样式位干净，用户实测标题栏仍在）。被重置 → 也要完整重合成。
    int ncr = -1;
    bool ncrDirty = false;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncr, sizeof(ncr))))
        ncrDirty = (ncr != kNoRender);
    if (styleDirty || ncrDirty) {
        if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
            qInfo("[bd] styleGuard persistent style=%d ncr=%d", styleDirty ? 1 : 0, ncr);
        stripStandardFrame(false);   // 完整：剥样式 + SWP_FRAMECHANGED + 重挂 backdrop 重合成
        // DWM 渲染策略被 shell 重置、且样式位本身干净时，stripStandardFrame 内部不会走
        // reassertBackdrop（只有样式脏才走）。这里补一发强制重合成，丢掉 DWM 已画的标题栏。
        if (ncrDirty) reassertBackdrop();
    } else {
        // 干净：只轻压回 DWM 属性，不重画整框（防闪）。用户机 shell 可能在恢复动画/自愈
        // 窗口(4s)之后才把 WS_CAPTION 带回来或才画标题栏，单靠"恢复后 4s 的 heal 定时器"
        // 停表后就没人管了 → 这里低频兜底，覆盖到永远；健康态每拍只两次读，开销可忽略。
        stripStandardFrame(true);
    }
#endif
}

void Backdrop::normalizeAfterRestore()
{
#ifdef Q_OS_WIN
    if (!m_window || !m_enabled) return;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;
    // 只处理"已恢复正常态"的窗口：最小化/最大化/全屏期间不动（几何归它们管）。
    if (IsIconic(hwnd) || IsZoomed(hwnd)) return;
    if (m_window->visibility() == QWindow::FullScreen) return;

    if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
        qInfo("[bd] normalizeAfterRestore rect=%d,%d %dx%d", m_normalRect.x(),
              m_normalRect.y(), m_normalRect.width(), m_normalRect.height());

    // ---- 1) 把窗口拉回任务栏恢复前的正常物理矩形 ----
    // 任务栏点击恢复会把窗口的 DPI 坐标空间弄乱（外部 DPI-unaware 视角从 1290 变 1613，
    // DWM 按"标准窗"重画标题栏/描边）。应用自身（PERMONV2）读到的正常矩形仍是正确的物理
    // 值（m_normalRect，启动即 1613×940@154,70）。这里强制 SetWindowPos 回该矩形 +
    // SWP_FRAMECHANGED，逼 DWM 按当前真实几何重算非客户区，丢掉已画的系统标题栏。
    if (!m_normalRect.isNull() && m_normalRect.width() > 100 && m_normalRect.height() > 100) {
        RECT cur{};
        if (GetWindowRect(hwnd, &cur)) {
            const int cw = cur.right - cur.left;
            const int ch = cur.bottom - cur.top;
            if (cw != m_normalRect.width() || ch != m_normalRect.height()
                || cur.left != m_normalRect.x() || cur.top != m_normalRect.y()) {
                SetWindowPos(hwnd, nullptr, m_normalRect.x(), m_normalRect.y(),
                             m_normalRect.width(), m_normalRect.height(),
                             SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE
                                 | SWP_NOOWNERZORDER);
            }
        }
    }
#endif
}

void Backdrop::cleanNonClientFrame()
{
#ifdef Q_OS_WIN
    if (!m_window) return;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;
    // 最小化（图标位置）时窗口处于系统托管的显示态，别在这时改样式/刷 frame
    // （等恢复路径的 normalizeAfterRestore + heal 再管）。
    if (IsIconic(hwnd)) return;
    // shell 在最小化→恢复/激活切换时会把 NCRENDERING 策略重置回默认 ENABLED，
    // DWM 就按"标准窗"重画系统标题栏（左上角三连钮）与 1px 描边。这里压回玻璃态。
    int ncr = kNoRender;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncr, sizeof(ncr));
    DWORD borderNone = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderNone, sizeof(borderNone));
    // 剥掉会被系统带回的 WS_CAPTION/WS_THICKFRAME（及必须配 CAPTION 的 SYSMENU/BOX），
    // 并强制保持 WS_POPUP；发现脏才 SetWindowPos(SWP_FRAMECHANGED) 重算非客户区。
    const LONG_PTR kStdBits = WS_CAPTION
                            | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    if ((style & kStdBits) || (style & WS_POPUP) == 0) {
        SetWindowLongPtr(hwnd, GWL_STYLE, (style & ~kStdBits) | WS_POPUP);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                         | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
#endif
}

bool Backdrop::hasSafeDwmGeometry() const
{
#ifdef Q_OS_WIN
    if (!m_window) return false;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd || IsIconic(hwnd)) return false;

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;
    const int width = wr.right - wr.left;
    const int height = wr.bottom - wr.top;
    if (width < 50 || height < 50) return false;

    // Windows 在最小化/恢复交界处会短暂返回图标坐标（常见 -32000/-25600），
    // 此时 IsIconic 可能已经先变为 false，绝不能把这种矩形交给 DWM 做激活合成。
    if (wr.left <= -30000 || wr.top <= -30000) return false;

    // 归一化多拍期间还要求窗口已经回到缓存的正常矩形附近。最大化矩形的尺寸天然
    // 大于窗口态基准，不做这项比较。
    if (m_restoreGuard && !IsZoomed(hwnd)
        && m_window->visibility() != QWindow::FullScreen
        && !m_normalRect.isNull()
        && m_normalRect.width() > 100 && m_normalRect.height() > 100) {
        static constexpr int kGeometryTolerance = 8;
        if (qAbs(width - m_normalRect.width()) > kGeometryTolerance
            || qAbs(height - m_normalRect.height()) > kGeometryTolerance
            || qAbs(static_cast<int>(wr.left) - m_normalRect.x()) > kGeometryTolerance
            || qAbs(static_cast<int>(wr.top) - m_normalRect.y()) > kGeometryTolerance) {
            return false;
        }
    }
    return true;
#else
    return false;
#endif
}

qintptr Backdrop::applyNcActivateDefault(bool active, qintptr lParam)
{
#ifdef Q_OS_WIN
    if (!m_window || !m_enabled || !hasSafeDwmGeometry()) return TRUE;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return TRUE;

    // DWM 只有在该消息处理期间看到 NCRENDERING=ENABLED 才更新焦点外观；扩展帧先收零，
    // 防止这次默认处理按标准窗在错误位置合成非客户区。处理完立即压回玻璃态。
    MARGINS zero{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd, &zero);
    int ncrEnabled = kRenderEnabled;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncrEnabled, sizeof(ncrEnabled));
    const qintptr defResult =
        DefWindowProcW(hwnd, WM_NCACTIVATE, active ? TRUE : FALSE, static_cast<LPARAM>(lParam));
    cleanNonClientFrame();
    return defResult;
#else
    Q_UNUSED(active)
    Q_UNUSED(lParam)
    return TRUE;
#endif
}

void Backdrop::scheduleDeferredNcActivate(int delayMs)
{
    if (!m_window || !m_deferredNcValid || !m_deferredNcTimer) return;
    // 最小化态没有安全几何可补放；等 SIZE_RESTORED/MAXIMIZED 的恢复调度重新启动。
    if (m_minimizedPending || IsIconic(hwndWithoutCreating(m_window))) return;
    if (!m_deferredNcTimer->isActive()) m_deferredNcTimer->start(delayMs);
}

void Backdrop::flushDeferredNcActivate()
{
    if (!m_deferredNcValid || !m_window || !m_enabled) return;
    if (m_restoreGuard || !hasSafeDwmGeometry()) {
        scheduleDeferredNcActivate(160);
        return;
    }

    const bool active = m_deferredNcActive;
    const qintptr lParam = m_deferredNcLParam;
    m_deferredNcValid = false;
    const qintptr defResult = applyNcActivateDefault(active, lParam);
    if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        RECT wr{};
        HWND hwnd = hwndWithoutCreating(m_window);
        if (hwnd) GetWindowRect(hwnd, &wr);
        qInfo("[bd] ncactivate replay active=%d lparam=%lld result=%lld win=%ld,%ld %ldx%ld",
              active ? 1 : 0, static_cast<long long>(lParam),
              static_cast<long long>(defResult), wr.left, wr.top,
              wr.right - wr.left, wr.bottom - wr.top);
    }
}

void Backdrop::composeInitialFocusAppearance()
{
    if (m_initialFocusComposed || !m_window || !m_enabled || !m_window->isVisible()) return;
    if (m_restoreGuard || !hasSafeDwmGeometry()) {
        m_initialFocusTimer->start(180);
        return;
    }

    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) {
        m_initialFocusTimer->start(180);
        return;
    }
    const bool active = GetForegroundWindow() == hwnd;
    const qintptr defResult = applyNcActivateDefault(active, 0);
    m_initialFocusComposed = true;
    if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        qInfo("[bd] initial focus compose active=%d result=%lld win=%ld,%ld %ldx%ld",
              active ? 1 : 0, static_cast<long long>(defResult), wr.left, wr.top,
              wr.right - wr.left, wr.bottom - wr.top);
    }
}

void Backdrop::forceSurfaceRebuild()
{
#ifdef Q_OS_WIN
    const bool dbg = !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG");
    if (!m_window || !m_enabled) {
        if (dbg) qInfo("[bd] forceSurfaceRebuild skip=disabled");
        return;
    }
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) {
        if (dbg) qInfo("[bd] forceSurfaceRebuild skip=no-hwnd");
        return;
    }
    if (IsIconic(hwnd)) {
        if (dbg)
            qInfo("[bd] forceSurfaceRebuild skip=iconic");
        return;
    }
    if (m_window->visibility() == QWindow::FullScreen) {
        if (dbg) qInfo("[bd] forceSurfaceRebuild skip=fullscreen");
        return;
    }

    // 先把样式与 DWM 非客户区策略压回玻璃态，再要求 DWM 重算非客户区并重绘。
    // 整个过程只发 SWP_NOMOVE | SWP_NOSIZE，不碰窗口几何或 WS_MAXIMIZE。
    cleanNonClientFrame();
    DwmFlush();
    RedrawWindow(hwnd, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    DwmFlush();
    if (dbg)
        qInfo("[bd] forceSurfaceRebuild refresh max=%d", IsZoomed(hwnd) ? 1 : 0);
#endif
}

void Backdrop::startHealTimer()
{
    if (!m_healTimer) {
        m_healTimer = new QTimer(this);
        m_healTimer->setInterval(250);
        connect(m_healTimer, &QTimer::timeout, this, [this]() {
            stripStandardFrame(true);   // light：不脏时不重画整框，防闪屏
            if (--m_healTicks <= 0) m_healTimer->stop();
        });
    }
    // 16 拍 × 250ms = 4s：覆盖恢复动画 + 焦点转移 + DWM 可能晚画的标题栏波次
    m_healTicks = 16;
    m_healTimer->start();
}

void Backdrop::applyToWindow()
{
#ifdef Q_OS_WIN
    if (!m_window || !m_window->isVisible()) return;
    // 全屏期间样式位归 Qt 管（它会把窗切回 WS_POPUP 盖满屏幕），别去动它；
    // 但圆角/描边要关（见 refresh() 里的说明），否则全屏四角是缺的。
    if (m_window->visibility() == QWindow::FullScreen) {
        if (HWND h = hwndWithoutCreating(m_window)) suppressSystemFrame(h);
        if (m_enabled) s_glassActive = true;
        if (m_guardTimer) m_guardTimer->stop();   // 全屏样式归 Qt，守护让路
        if (m_initialFocusTimer) m_initialFocusTimer->stop();
        if (m_deferredNcTimer) m_deferredNcTimer->stop();
        m_deferredNcValid = false;
        return;
    }
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;
    m_applied = false;
    // 初始化/刷新"最近稳定最大化态"缓存。最小化期间样式位可能已被系统清掉，
    // 不能用它覆盖最小化前记录的真实来源状态。
    if (!IsIconic(hwnd)) {
        const LONG_PTR stableStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
        m_lastMaximized = IsZoomed(hwnd) || (stableStyle & WS_MAXIMIZE) != 0;
    }

    if (!m_enabled || !available()) {
        s_glassActive = false;
        if (m_guardTimer) m_guardTimer->stop();   // 玻璃关了就停守护
        if (m_initialFocusTimer) m_initialFocusTimer->stop();
        if (m_deferredNcTimer) m_deferredNcTimer->stop();
        m_initialFocusComposed = false;
        m_deferredNcValid = false;
        resetWindowStyles();
        return;
    }

    // ---- 0) 系统「透明效果」自动开启 ----
    // 其他用户机器默认 EnableTransparency=0（DWM 所有模糊通道退化），只提示用户去改系统设置
    // 不可靠。程序启用毛玻璃时自动写 HKCU 打开它（无需管理员权限）并广播主题变化让 DWM
    // 立即重着色；写失败（只读注册表/组策略）时 glassTransparencyOff 仍为 true，QML 显示提示。
    if (!systemTransparencyEnabled() && enableSystemTransparency()) {
        emit glassTransparencyOffChanged();
    }

    // ---- 1) 样式：保留无边框，但**必须补回 WS_THICKFRAME** ----
    // ⚠ 根因（2026-12-31 实测锁定）：纯 WS_POPUP（无 WS_THICKFRAME）的窗口请求
    //    DWMWA_SYSTEMBACKDROP_TYPE=Acrylic 时，DWM 只给一层**均匀暗色**、不是模糊
    //    （截图窗口区域是均匀 (62,62,63)，窗口外壁纸 (134,55,83) 的颜色透不进来）。
    //    头注释里的 micatest 实测结论正是「纯 WS_POPUP 请求 backdrop 只给暗色，
    //    补齐标准边框后模糊才真正生效」。
    //    v1.4.0 曾为了去掉 1px 描边把 WS_THICKFRAME 剥掉（注释在 829-841 行），
    //    代价就是亚克力退化成均匀暗色 → 不透明度拉到 0 也看不到底层。
    //    现在补回 WS_THICKFRAME（同时保留 WS_POPUP 防止 shell 恢复时补回 WS_CAPTION），
    //    描边改用 DWMWA_BORDER_COLOR=COLOR_NONE 关（本机 Set 返回 0 成功）。
    //    WS_CAPTION 依然绝不加（带 CAPTION 时 DWM 会画真标题栏并在最大化/全屏往返残留）。
    //
    // ⚠ 门闩必须先上：下面的 SetWindowPos(SWP_FRAMECHANGED) 会同步发一次 WM_NCCALCSIZE，
    //    此时若 m_applied 还是 false，过滤器会让 DefWindowProc 按"有边框"算客户区。
    m_applied = true;
    // 诊断开关：MUYUN_BD_SKIP=extend,corner,border,thick,nudge（逗号分隔，跳过对应步骤）
    const QString skip = QString::fromLocal8Bit(qgetenv("MUYUN_BD_SKIP"));
    const auto skipped = [&skip](const char *name) {
        return skip.contains(QString::fromLatin1(name), Qt::CaseInsensitive);
    };
    const bool dbg = !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG");
    // 建立过程逐步快照：样式位 + 窗口矩形 + 客户区 + Qt 侧几何/边距 + 内容项位置
    const auto dumpState = [&](const char *tag) {
        if (!dbg) return;
        RECT wr{}, cr{};
        GetWindowRect(hwnd, &wr);
        GetClientRect(hwnd, &cr);
        const LONG_PTR st = GetWindowLongPtr(hwnd, GWL_STYLE);
        const QMargins fm = m_window->frameMargins();
        QQuickItem *ci = nullptr;
        if (auto *qw = qobject_cast<QQuickWindow *>(m_window)) ci = qw->contentItem();
        qInfo("[bd] %s style=%#08lx thick=%d caption=%d popup=%d"
              " win=%ld,%ld,%ld,%ld client=%ld,%ld"
              " qt=%dx%d dpr=%.2f margins=%d,%d,%d,%d content=%s",
              tag, static_cast<unsigned long>(st), (st & WS_THICKFRAME) ? 1 : 0,
              (st & WS_CAPTION) ? 1 : 0, (st & WS_POPUP) ? 1 : 0, wr.left, wr.top, wr.right,
              wr.bottom, cr.right, cr.bottom, m_window->width(), m_window->height(),
              m_window->devicePixelRatio(), fm.left(), fm.top(), fm.right(), fm.bottom(),
              ci ? QStringLiteral("%1,%2 %3x%4")
                       .arg(ci->x()).arg(ci->y()).arg(ci->width()).arg(ci->height())
                       .toUtf8().constData()
                 : "-");
    };
    dumpState("apply-in");
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    // ⚠ 根因修复（2026-11-01，方案A）：**保留 WS_POPUP**，把窗口维持成纯 popup 无边框窗。
    //   之前把 WS_POPUP 也剥掉，窗口变成"无 popup、无边框位"的裸 WS_OVERLAPPED 标准窗；
    //   任务栏恢复时 shell 用 ShowWindow(SW_RESTORE) 还原这种"标准窗"，Windows 会**自动补回
    //   WS_CAPTION** 整套 → DWM 画真标题栏（用户机器必现，前几版剥 CAPTION 无效）。popup 窗
    //   不是标准窗，shell 恢复不会给它补 CAPTION，标题栏就永远不会被画出来。
    //   WS_SYSMENU|WS_MINIMIZEBOX|WS_MAXIMIZEBOX 必须配 WS_CAPTION（Win32 文档），当前"有
    //   SYSMENU/BOX 而无 CAPTION"是非法组合，也可能诱使系统补 CAPTION，所以一并剥掉。
    //   最小化/最大化/任务栏恢复走应用自己的按钮 + ShowWindow，不依赖这三个位。
    style = (style & ~(WS_CAPTION
                       | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) | WS_POPUP;
    SetWindowLongPtr(hwnd, GWL_STYLE, style);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                     | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    dumpState("after-style");

    // ---- 2) 边框扩展满整窗（-1 margins），客户区才可能铺满 ----
    // ⚠ 最小化期间（IsIconic）不扩 -1：窗口已在图标位置，DWM 会把扩展帧缓存到错误坐标，
    //   恢复后屏幕原点残留一条系统标题栏。最小化时归零，恢复稳定后再由 reassertBackdrop
    //   在正常位置重挂 -1。
    MARGINS mg{0, 0, 0, 0};
    if (!IsIconic(hwnd)) {
        mg = {-1, -1, -1, -1};
    }
    const HRESULT hrExtent = skipped("extend")
        ? 0x7FFFFFFF
        : DwmExtendFrameIntoClientArea(hwnd, &mg);

    // ---- 3) 系统绘制的深色阴影 / 圆角 ----
    BOOL dark = m_dark ? TRUE : FALSE;
    const HRESULT hrDark = DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark,
                                                 sizeof(dark));
    int corner = kCornerRound;
    const HRESULT hrCorner = skipped("corner")
        ? 0x7FFFFFFF
        : DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner,
                                sizeof(corner));

    // ---- 4) 亚克力背景：走旧式 SetWindowCompositionAttribute 通道 ----
    // ⚠ 不用 DWMWA_SYSTEMBACKDROP_TYPE(38)：实测（2027-01-01）纯 WS_POPUP 请求它只给均匀
    //   暗色不模糊；补 WS_THICKFRAME 才模糊，但 DWM 会给带 THICKFRAME 的窗口画 1px 描边
    //   （白边回归，DWMWA_BORDER_COLOR 设了无效）。旧通道 + 纯 WS_POPUP 在系统透明效果开启
    //   时真模糊且没有描边（t24 实测）。系统透明效果关闭时它也退化（tr=0 整块黑）。
    //   GradientColor=0：不染色，纯模糊（窗口底色由 QML 的 glassBaseColor 渐变提供）。
    int type = 0;   // 先把 DWM backdrop 归零，避免与旧通道叠出双重效果
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof(type));
    const bool accentOk = setAccentAcrylic(hwnd, 0);

    // ---- 5) 不画窗口描边：带 WS_THICKFRAME 的窗口 DWM 会给一圈 1px 边框（浅色 = 白框），
    //         窗口化态在浅色壁纸下特别碍眼；DWMWA_COLOR_NONE 关掉它（Win11 22000+）
    DWORD borderNone = DWMWA_COLOR_NONE;
    const HRESULT hrBorder = skipped("border")
        ? 0x7FFFFFFF
        : DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderNone, sizeof(borderNone));
    // 窗口态也要禁用 DWM 非客户区渲染：失焦时 DWM 画的"非活动标题栏"（左上角白带）
    // 和描边（有焦深/失焦浅）都在 DWM 合成层，QML 盖不住，只能让 DWM 别画。
    int ncr = kNoRender;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncr, sizeof(ncr));

    m_applied = true;
    s_glassActive = true;
    m_edgeHints = IsZoomed(hwnd) || m_window->visibility() == QWindow::FullScreen;
    // 窗口态也要显式写一遍圆角偏好：F11 全屏退回来时 suppressSystemFrame 给它设过
    // DONOTROUND，如果这里不恢复，窗口会一直方角到下次进出最大化才被 WM_SIZE 修正。
    if (!m_edgeHints && !skipped("corner")) {
        int winCorner = kCornerRound;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &winCorner, sizeof(winCorner));
    }
    if (dbg) {
        auto *qw = qobject_cast<QQuickWindow *>(m_window);
        const int colorA = qw ? qw->color().alpha() : -1;
        const int api = qw ? static_cast<int>(qw->rendererInterface()->graphicsApi()) : -1;
        qInfo("[bd] glass on hwnd=%p dark=%d accent=%d corner=%ld extent=%ld darkmode=%ld"
              " border=%ld alpha=%d colorA=%d api=%d",
              hwnd, m_dark ? 1 : 0, accentOk ? 1 : 0, static_cast<long>(hrCorner),
              static_cast<long>(hrExtent), static_cast<long>(hrDark),
              static_cast<long>(hrBorder),
              m_window->format().alphaBufferSize(), colorA, api);
        dumpState("after-dwm");
        // 延迟复核：Qt 可能在随后的 SetWindowPos/尺寸协商里重算边距并把内容整体内缩
        QTimer::singleShot(400, this, [this]() {
            if (!m_window || !m_window->isVisible()) return;
            HWND h = hwndWithoutCreating(m_window);
            if (!h) return;
            RECT wr{}, cr{};
            GetWindowRect(h, &wr);
            GetClientRect(h, &cr);
            const QMargins f = m_window->frameMargins();
            QString extra;
            if (auto *qw2 = qobject_cast<QQuickWindow *>(m_window)) {
                if (QQuickItem *ci = qw2->contentItem()) {
                    extra = QStringLiteral(" content=%1,%2 %3x%4")
                                .arg(ci->x())
                                .arg(ci->y())
                                .arg(ci->width())
                                .arg(ci->height());
                }
            }
            qInfo("[bd] +400ms win=%ld,%ld,%ld,%ld client=%ld,%ld qt=%dx%d margins=%d,%d,%d,%d%s",
                  wr.left, wr.top, wr.right, wr.bottom, cr.right, cr.bottom, m_window->width(),
                  m_window->height(), f.left(), f.top(), f.right(), f.bottom(),
                  extra.toUtf8().constData());
        });
    }
    // 连 frame 一起重画：改完样式后旧标题栏/边框的像素归 non-client 区管，
    // 光 invalidate 客户区不会擦掉它们（实测：F11 往返后那条系统标题栏就赖在顶上不走）
    RedrawWindow(hwnd, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);

    // ---- 6) 兜底：确认非客户区真的被抹平了。若此刻客户区仍小于窗口矩形（说明上面那次
    //         SWP_FRAMECHANGED 的 WM_NCCALCSIZE 被谁吃了），再逼一次重算，避免留下一圈
    //         系统边框（浅色壁纸下就是那圈"白框"）。
    {
        RECT wr{}, cr{};
        if (GetWindowRect(hwnd, &wr) && GetClientRect(hwnd, &cr)) {
            const int fw = (wr.right - wr.left) - (cr.right - cr.left);
            const int fh = (wr.bottom - wr.top) - (cr.bottom - cr.top);
            if ((fw > 0 || fh > 0) && !IsZoomed(hwnd)) {
                if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
                    qInfo("[bd] nc leftover %dx%d → redo SetWindowPos", fw, fh);
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                             SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                                 | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            }
        }
    }

    // ---- 7) 贴边态也要关系统描边 ----
    // 启动即最大化 / 全屏时状态不会再"变"，WM_SIZE 里那次状态切换守不住，这里补一发。
    // （之后的进出最大化/全屏由 nativeEventFilter 的 WM_SIZE 分支负责。）
    if (m_edgeHints) suppressSystemFrame(hwnd);

    // ---- 8) 这里**不要**做任何"强制 resize / nudge"去修正窗口边缘的一条浅色带。
    //         实测过两种写法都不成立：裸 SetWindowPos 尺寸 +1 再还原会让客户区比窗口大 1px；
    //         走 m_window->resize() 则让窗口永久变大 1px，F11 往返后还会越缩越大。
    //         那条"白框"的真因在 QML：窗口底渐变的顶部端色曾经是「白色 alpha 10」，
    //         窗口最上沿只有 4% 不透明度，桌面从那儿透上来。见 Theme::glassSheen()。
    // ---- 记录正常态物理矩形（权威基准）----
    // 供任务栏恢复后的归一化使用。最小化瞬间窗口已落到图标位置 (-25600,-25600)，
    // 不能在那一刻记；这里在稳定正常态记一次，WM_SIZE 的正常分支也会持续刷新。
    if (!IsIconic(hwnd) && !IsZoomed(hwnd)) {
        RECT wr{};
        if (GetWindowRect(hwnd, &wr) && wr.right > wr.left && wr.bottom > wr.top)
            m_normalRect = QRect(wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top);
    }
    // 玻璃已生效：开常驻样式守护，兜底覆盖"恢复自愈(4s)结束之后 WS_CAPTION 才被带回"
    // 的用户机场景。停表逻辑见上（全屏/关玻璃两处）。
    if (m_guardTimer) m_guardTimer->start();
    // 首次显示未必会先收到可用的 WM_NCACTIVATE。显示/渲染稳定后主动补一次焦点合成，
    // 否则用户必须缩小再恢复窗口，DWM 才会按真实焦点状态重着色亚克力。
    if (!m_initialFocusComposed && m_initialFocusTimer && !m_initialFocusTimer->isActive())
        m_initialFocusTimer->start();
    dumpState("apply-out");
#endif
}

void Backdrop::resetWindowStyles()
{
#ifdef Q_OS_WIN
    if (m_initialFocusTimer) m_initialFocusTimer->stop();
    if (m_deferredNcTimer) m_deferredNcTimer->stop();
    m_initialFocusComposed = false;
    m_deferredNcValid = false;
    if (!m_window || !m_window->isVisible()) return;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd) return;
    // 去掉 backdrop + 边框扩展 + 旧式 accent，样式回到 Qt 的无边框窗（WS_POPUP 家族）
    clearAccent(hwnd);
    int type = 0;                                   // DWMSBT_NONE
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &type, sizeof(type));
    DWORD borderDefault = 0xFFFFFFFF;               // DWMWA_COLOR_DEFAULT：恢复系统描边
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderDefault, sizeof(borderDefault));
    MARGINS mg{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd, &mg);

    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    style &= ~(WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    style |= WS_POPUP;
    SetWindowLongPtr(hwnd, GWL_STYLE, style);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER
                     | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    s_glassActive = false;
#endif
}

bool Backdrop::nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result)
{
#ifdef Q_OS_WIN
    if (eventType != "windows_generic_MSG") return false;
    MSG *m = static_cast<MSG *>(message);
    // ⚠ 门闩用 m_enabled 而不是 m_applied：refresh()/applyToWindow() 里有"先清 m_applied、
    // 延后一拍再挂"的窗口期，这期间要是来一次 WM_NCCALCSIZE，DefWindowProc 就按"有边框"算客户区
    // → 一圈系统边框（浅色壁纸下表现为"白框"）留在窗口边缘。只要玻璃是开的，客户区就该归零。
    if (!m_window || !m_enabled) return false;
    HWND hwnd = hwndWithoutCreating(m_window);
    if (!hwnd || m->hwnd != hwnd) return false;

    // ---- 自愈式样式守护（兜底）----
    // WS_CAPTION/WS_THICKFRAME（及必须配 CAPTION 的 SYSMENU/BOX）一旦被 Qt/系统在任意过渡
    // （F11 往返、最大化、最小化恢复、置顶切换）里带回来，DWM 就按"标准窗"画真标题栏
    // （左上角冒最小化/最大化/关闭三连钮）和一整圈 1px 描边。上面的 WM_STYLECHANGING 里改
    // styleNew 不是所有系统都生效，所以这里在**每条消息**上复核实际样式：发现被带坏就当场
    // 剥掉并重画整框，把可能已画出的标题栏/描边像素清掉。正常态只多一次 GetWindowLongPtr，
    // 开销可忽略。剥掉后不会再带这些位，重画触发的下一轮消息不会再次命中 → 不会死循环。
    {
        const LONG_PTR curStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
        const LONG_PTR kStdBits = WS_CAPTION
                                | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        // ⚠ 也抓"WS_POPUP 被剥掉"：那一步是窗口变成裸标准窗的前兆，等 CAPTION 被补回来
        //   再抓就晚了（标题栏已画）。发现 POPUP 丢失就当场剥干净并补回 POPUP（方案A）。
        if ((curStyle & kStdBits) || (curStyle & WS_POPUP) == 0) {
            // 走统一入口：剥样式 + SWP_FRAMECHANGED + 重画，DWM 才会丢掉已画的标题栏。
            stripStandardFrame();
            if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
                qInfo("[bd] style guard tripped %#lx", static_cast<unsigned long>(curStyle));
        }
    }

    // ---- 样式位守护：不要让 DWM 把它当"标准可缩放窗" ----
    // 1) WS_CAPTION：左上角冒出来的"最小化/最大化/关闭"三连按钮就是它。进出 F11、
    //    最小化恢复、切换置顶时，Qt（或系统）会整份重写窗口样式；只要哪一次把
    //    WS_CAPTION 带回来，DWM 就认这是"真标题栏"，拿窗口标题去画它。
    // 2) WS_THICKFRAME：会让 DWM 画一圈 1px 外沿描边（失焦白、有焦深色），这是
    //    "黑框/白框"的根因（DWMWA_BORDER_COLOR(34) 本系统 E_FAIL，无法用属性关）。
    //    任何过渡（最大化/全屏/最小化恢复）若把它带回来，描边就会复现。所以也剥掉。
    // 3) WS_SYSMENU/WS_MINIMIZEBOX/WS_MAXIMIZEBOX：必须配 WS_CAPTION 的位，无 CAPTION 时
    //    留下它们 = 非法组合，系统会自己补 CAPTION 再画标题栏，所以一并剥掉。
    // 4) WS_POPUP（方案A）：强制保持。系统整份重写样式时可能把 WS_POPUP 一起剥掉，窗口
    //    变成裸 WS_OVERLAPPED 标准窗，shell 恢复就会自动补回 CAPTION → 补回 POPUP 才安全。
    if (m->message == WM_STYLECHANGING && m->lParam) {
        auto *ss = reinterpret_cast<STYLESTRUCT *>(m->lParam);
        // 旧 accent 通道不依赖 WS_THICKFRAME；样式守护只剥 WS_CAPTION/SYSMENU/BOX
        // 并强制 WS_POPUP（保留纯 popup，不让 DWM 当标准窗画描边）。
        ss->styleNew = (ss->styleNew & ~static_cast<DWORD>(WS_CAPTION
                        | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) | WS_POPUP;
    }
    // ---- 激活状态切换：DWM 会把"非活动窗口描边"画回来 ----
    // 平时 applyToWindow() 里用 DWMWA_BORDER_COLOR=COLOR_NONE 关掉了那圈 1px 描边，
    // 但点击别的程序（本窗失活）时 DWM 会重新按系统"非活动描边色"画一圈（浅色主题
    // 下就是白条，用户报的"点其它程序时窗口边缘出现白色边框条纹"）。激活/失活各重写
    // 一次"无描边"。⚠ 这里**绝不能吞掉** WM_NCACTIVATE 的系统默认处理：DWM 对
    // Acrylic backdrop 的失焦/回焦重着色（非活动窗口整体变亮/降饱和）由系统默认激活
    // 处理驱动。**不能吞掉**：必须让 DefWindowProc 跑默认激活处理，DWM 才能拿到激活
    // 状态变化并重着色亚克力（否则用户报"点程序外不变色、点回来也没动静"）。下面在
    // 同一消息内显式调 DefWindowProc 后立即补压 NCRENDERING，既保住默认处理又堵住回潮。
    // 标题栏/描边由上面的样式守护（每消息剥 WS_CAPTION/WS_THICKFRAME）与下面的
    // NCRENDERING=DISABLED 兜底；客户区重绘由下面的亚克力重挂负责。
    if (m->message == WM_NCACTIVATE) {
        const bool active = m->wParam != FALSE;
        const qintptr lParam = m->lParam;
        const bool dbg = !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG");
        // m_restoreBackdropHold 持续 5s，不能直接拿它判断几何是否安全：稳定后的普通
        // 失焦/回焦也必须及时放行，否则亚克力焦点着色会停在旧状态。真正的安全门槛
        // 是窗口已离开图标坐标，且恢复归一化没有停在异常矩形上。
        const bool geometrySafe = hasSafeDwmGeometry() && !m_minimizedPending;
        RECT beginWin{}, beginClient{};
        GetWindowRect(hwnd, &beginWin);
        GetClientRect(hwnd, &beginClient);
        const QRect beginQt = m_window->geometry();
        if (dbg)
            qInfo("[bd] ncactivate begin active=%d lparam=%lld safe=%d"
                  " hold=%d pending=%d guard=%d iconic=%d"
                  " win=%ld,%ld %ldx%ld client=%ldx%ld qt=%d,%d %dx%d normal=%d,%d %dx%d",
                  active ? 1 : 0, static_cast<long long>(lParam), geometrySafe ? 1 : 0,
                  m_restoreBackdropHold ? 1 : 0, m_minimizedPending ? 1 : 0,
                  m_restoreGuard ? 1 : 0, IsIconic(hwnd) ? 1 : 0,
                  beginWin.left, beginWin.top, beginWin.right - beginWin.left,
                  beginWin.bottom - beginWin.top, beginClient.right - beginClient.left,
                  beginClient.bottom - beginClient.top, beginQt.x(), beginQt.y(),
                  beginQt.width(), beginQt.height(), m_normalRect.x(), m_normalRect.y(),
                  m_normalRect.width(), m_normalRect.height());
        DWORD borderNone = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderNone, sizeof(borderNone));
        int ncr = kNoRender;
        DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncr, sizeof(ncr));
        qintptr defResult = TRUE;
        if (geometrySafe) {
            // 当前消息的几何已经可信：旧缓存必然过期，直接丢弃，按本次真实状态同步
            // 放行。applyNcActivateDefault 不经过 nativeEventFilter，避免递归。
            if (m_deferredNcTimer) m_deferredNcTimer->stop();
            m_deferredNcValid = false;
            defResult = applyNcActivateDefault(active, lParam);
            // 恢复观察窗内晚到的焦点事件并入同一发非几何表面清理。lParam==-1 表示本次
            // 最小化不改激活态，不启动清理。
            const qint64 focusNow = QDateTime::currentMSecsSinceEpoch();
            if (lParam != -1 && m_restoreSurfaceWatchUntilMs > focusNow) {
                m_focusSurfaceTimer->start();
                if (dbg)
                    qInfo("[bd] focusSurface arm msg=ncactivate t=%lld remain=%lld"
                          " hold=%d guard=%d",
                          static_cast<long long>(focusNow),
                          static_cast<long long>(m_restoreSurfaceWatchUntilMs - focusNow),
                          m_restoreBackdropHold ? 1 : 0, m_restoreGuard ? 1 : 0);
            }
        } else {
            // 窗口仍在任务栏图标坐标，但 IsIconic 已提前变成 false。此时交给
            // DefWindowProc 会在错误坐标合成系统标题栏。只缓存最后一次真实激活状态，
            // 等 SIZE_RESTORED/MAXIMIZED 后的几何安全窗口再补放一次。lParam==-1 不改
            // 激活态，不需要缓存。
            if (lParam != -1) {
                m_deferredNcActive = active;
                m_deferredNcLParam = lParam;
                m_deferredNcValid = true;
                if (dbg)
                    qInfo("[bd] ncactivate defer active=%d win=%ld,%ld %ldx%ld",
                          active ? 1 : 0, beginWin.left, beginWin.top,
                          beginWin.right - beginWin.left, beginWin.bottom - beginWin.top);
            }
            cleanNonClientFrame();
        }
        if (dbg) {
            RECT endWin{}, endClient{};
            GetWindowRect(hwnd, &endWin);
            GetClientRect(hwnd, &endClient);
            const QRect endQt = m_window->geometry();
            qInfo("[bd] ncactivate done active=%d safe=%d deferred=%d win=%ld,%ld %ldx%ld"
                  " client=%ldx%ld qt=%d,%d %dx%d normal=%d,%d %dx%d",
                  active ? 1 : 0, geometrySafe ? 1 : 0, m_deferredNcValid ? 1 : 0,
                  endWin.left, endWin.top, endWin.right - endWin.left,
                  endWin.bottom - endWin.top, endClient.right - endClient.left,
                  endClient.bottom - endClient.top, endQt.x(), endQt.y(),
                  endQt.width(), endQt.height(), m_normalRect.x(), m_normalRect.y(),
                  m_normalRect.width(), m_normalRect.height());
        }
        if (result) *result = defResult;
        return true;
    }
    // ---- 任务栏点击/系统命令：还原路径诊断 ----
    // 任务栏按钮恢复走 WM_SYSCOMMAND(SC_RESTORE) 或系统内部 SetWindowPlacement，与
    // ShowWindow(SW_RESTORE) 不同（后者不触发本 bug，见 probe）。这里只打日志，先把
    // 真实恢复路径摸清楚，再决定在哪一拍拦截/归一化。
    if (m->message == WM_SYSCOMMAND && !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        const int cmd = LOWORD(m->wParam);
        const int code = m->lParam ? HIWORD(m->lParam) : 0;
        qInfo("[bd] syscmd 0x%04x code=%d", static_cast<unsigned>(cmd), code);
    }
    if (m->message == WM_COMMAND && !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        qInfo("[bd] command 0x%04x", static_cast<unsigned>(LOWORD(m->wParam)));
    }
    if (m->message == WM_SHOWWINDOW && !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        qInfo("[bd] showwindow shown=%d cmd=%d", static_cast<int>(m->wParam),
              static_cast<int>(m->lParam));
    }
    if (m->message == WM_SHOWWINDOW && m->wParam && m_enabled && !m_initialFocusComposed
        && m_initialFocusTimer && !m_initialFocusTimer->isActive()) {
        m_initialFocusTimer->start();
    }
    if (m->message == WM_ACTIVATE && !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        const LONG_PTR st = GetWindowLongPtr(hwnd, GWL_STYLE);
        qInfo("[bd] activate state=%d t=%lld hold=%d guard=%d iconic=%d zoom=%d style=%#lx",
              static_cast<int>(LOWORD(m->wParam)),
              static_cast<long long>(QDateTime::currentMSecsSinceEpoch()),
              m_restoreBackdropHold ? 1 : 0, m_restoreGuard ? 1 : 0,
              IsIconic(hwnd) ? 1 : 0, IsZoomed(hwnd) ? 1 : 0,
              static_cast<unsigned long>(st));
    }
    // 激活/失活时 DWM 会重画非客户区（标题栏/描边）。用户机器点回主窗（激活）时标题栏
    // 可能被 DWM 重新画上来，所以激活也开一段持续自愈兜底（不只靠恢复那一拍）。
    if (m->message == WM_ACTIVATE && LOWORD(m->wParam) != 0 && !IsIconic(hwnd)
        && m_window->visibility() != QWindow::FullScreen) {
        startHealTimer();
    }
    if (m->message == WM_ACTIVATE) {
        // 恢复观察窗内晚到的回焦/失焦事件都并入同一个单发表面清理。
        const qint64 focusNow = QDateTime::currentMSecsSinceEpoch();
        if (m_restoreSurfaceWatchUntilMs > focusNow) {
            m_focusSurfaceTimer->start();
            if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
                qInfo("[bd] focusSurface arm msg=activate t=%lld remain=%lld hold=%d guard=%d",
                      static_cast<long long>(focusNow),
                      static_cast<long long>(m_restoreSurfaceWatchUntilMs - focusNow),
                      m_restoreBackdropHold ? 1 : 0, m_restoreGuard ? 1 : 0);
        }
    }
    // ---- 非客户区一律不画 ----
    // 系统偶尔会自己发 WM_NCPAINT 去补画边框/标题栏（F11 往返、从最小化恢复时最明显），
    // 画出来就压在窗口边缘上 → 用户看到的那条白线/黑边。吞掉，交给 QML 画。
    if (m->message == WM_NCPAINT) {
        if (result) *result = 0;
        return true;
    }

    // 诊断用：记下本次将要生效的窗口矩形（MUYUN_GLASS_DEBUG 里与 propos 对照）。
    // 注意：本过滤器装得比 FramelessWindow 早，Qt 按"后装先收"派发 → 这里拿到的
    // WINDOWPOS 已经是 FramelessWindow 修正过最大化贴边之后的最终值。
    // ---- 任务栏还原的 DPI 坐标系修正（在尺寸生效前拦下）----
    // 最小化→点任务栏恢复：窗口此刻仍带 WS_MINIMIZE（IsIconic=1），WINDOWPOS 就是本次
    // 将生效的恢复矩形。Windows 会把"最小化前窗口的物理矩形"当逻辑尺寸用（×DPR），
    // 恢复矩形被放大（本机 125%：1290×752 → 1613×940）。DWM 借这次放大重建窗口框，就在
    // 左上角画出系统标题栏（用户机器必现）。在 WINDOWPOS 生效前改回正常矩形，DWM 就没
    // 机会按放大尺寸重排。⚠ 不能等到 SIZE_RESTORED 才改：那会儿窗口已放大、DWM 已重排。
    if (m->message == WM_WINDOWPOSCHANGING && m->lParam
        && !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        auto *wp = reinterpret_cast<WINDOWPOS *>(m->lParam);
        if (wp->cx > 0 && wp->cy > 0) {
            RECT gr{};
            if (!GetWindowRect(hwnd, &gr)) return false;
            const int x = (wp->flags & SWP_NOMOVE) ? gr.left : wp->x;
            const int y = (wp->flags & SWP_NOMOVE) ? gr.top : wp->y;
            m_pendingRect = QRect(x, y, wp->cx, wp->cy);
            static int wpn = 0;
            qInfo("[bd] wpos #%d %d,%d %dx%d flags=%#x", ++wpn, x, y, wp->cx, wp->cy,
                  static_cast<unsigned>(wp->flags));
        }
    }
    if (m->message == WM_WINDOWPOSCHANGING && m->lParam && m_minimizedPending
        && !m_minimizedFromMaximized && !m_normalRect.isNull()) {
        auto *wp = reinterpret_cast<WINDOWPOS *>(m->lParam);
        if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
            qInfo("[bd] wpos-restore-gate cx=%d cy=%d normal=%dx%d",
                  wp->cx, wp->cy, m_normalRect.width(), m_normalRect.height());
        // 只在"明显放大"时修正：正常还原/用户拖动不会超过记下的尺寸太多
        if ((wp->flags & SWP_NOSIZE) == 0 && wp->cx > m_normalRect.width() + 8
            && wp->cy > m_normalRect.height() + 8) {
            if ((wp->flags & SWP_NOMOVE) == 0) {
                wp->x = m_normalRect.x();
                wp->y = m_normalRect.y();
            }
            wp->cx = m_normalRect.width();
            wp->cy = m_normalRect.height();
            m_minimizedPending = false;
            if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
                qInfo("[bd] restore wpos fix -> %d,%d %dx%d", wp->x, wp->y, wp->cx, wp->cy);
        }
    }
    if (m->message == WM_WINDOWPOSCHANGING && m->lParam && m_minimizedPending
        && m_minimizedFromMaximized && !qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
        auto *wp = reinterpret_cast<WINDOWPOS *>(m->lParam);
        qInfo("[bd] restore wpos keep maximized %d,%d %dx%d", wp->x, wp->y, wp->cx, wp->cy);
    }

    // ---- 拖动缩放结束：整窗(含 frame)重画一遍 ----
    // 拉边框时 Windows 按实时尺寸反复重排客户区，松手那一下偶尔会留下一像素没被 QML
    // 盖住的边（浅壁纸下就是拖动那一侧的一条白条）。结束时强制重画，成本只有一次。
    if (m->message == WM_EXITSIZEMOVE) {
        RedrawWindow(hwnd, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        // 移动/缩放停稳：重挂亚克力，让 DWM 按新位置重新采样背后内容（修"拖完顶框
        // 颜色切不回去"）。拖标题栏走 startSystemMove 是系统模态循环，只发 EXITSIZEMOVE；
        // 边缘缩放走 applyWindowGeometry 的 SetWindowPos，靠下面的 WM_MOVE 兜底。
        m_moveTimer->start();
    }

    // ---- 移动（含程序化 SetWindowPos）：防抖后重挂亚克力 ----
    // 拖动过程中 WM_MOVE 高频到来，这里只重启防抖，真正重合成在 m_moveTimer 里做一次。
    if (m->message == WM_MOVE) {
        m_moveTimer->start();
    }

    // ---- 贴边态的系统描边/圆角 ----
    // 最大化/全屏时窗口铺满工作区（或整屏），DWM 还按"带 WS_THICKFRAME 的普通窗"画
    // 一圈 1px 描边 + 圆角：全屏下就是屏幕边上的亮线、四角缺一块。
    // 这里在每次 WM_SIZE 里守一遍（进出最大化/全屏都会来），只在状态切换时真正下指令。
    if (m->message == WM_SIZE) {
        if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            WINDOWPLACEMENT wp{};
            wp.length = sizeof(wp);
            GetWindowPlacement(hwnd, &wp);
            qInfo("[bd] size evt=%u %d,%d %dx%d norm=%d,%d %dx%d aware=proc:%s/win:%s dpi=%u",
                  static_cast<unsigned>(m->wParam), wr.left, wr.top,
                  wr.right - wr.left, wr.bottom - wr.top,
                  wp.rcNormalPosition.left, wp.rcNormalPosition.top,
                  wp.rcNormalPosition.right - wp.rcNormalPosition.left,
                  wp.rcNormalPosition.bottom - wp.rcNormalPosition.top,
                  dpiAwareName(processDpiAwareness()), dpiAwareName(windowDpiAwareness(hwnd)),
                  GetDpiForWindow(hwnd));
        }
        if (m->wParam != SIZE_MINIMIZED && !m_restoreGuard) {
            const LONG_PTR stableStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
            m_lastMaximized = IsZoomed(hwnd) || (stableStyle & WS_MAXIMIZE) != 0;
        }
        // ---- 任务栏还原的 DPI 坐标系修正 ----
        // 最小化→点任务栏恢复这条路径，Windows 会把"最小化前窗口的物理矩形"当逻辑尺寸
        // 用（×DPR），窗口被放大一档（本机 125%：1290×752 → 1613×940），DWM 借这次重排
        // 重建窗口框，就在左上角画出系统标题栏（用户机器必现）。
        // ⚠ 不能在 SIZE_MINIMIZED 里用 GetWindowRect 记矩形：那一刻窗口已落到图标位置
        //   （159×27@-25600,-25600），记下来的不是正常矩形，恢复时把它 SetWindowPos 回去
        //   会把窗口卡在屏幕外（用户实测"恢复不起来"）。所以改为**持续跟踪正常态矩形**：
        //   非最小化、非最大化时的每次 WM_SIZE/WM_MOVE 都刷新 m_normalRect。
        if (m->wParam == SIZE_MINIMIZED) {
            m_restoreSurfaceWatchUntilMs = 0;
            if (m_focusSurfaceTimer) m_focusSurfaceTimer->stop();
            // 54：最小化命令可能先清 WS_MAXIMIZE 再发 SIZE_MINIMIZED（SW_MINIMIZE 实测如此），
            // 最小化瞬间读样式不可靠。复制最近非最小化态的缓存，最大化恢复不走窗口化纠正。
            m_minimizedFromMaximized = m_lastMaximized;
            if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
                qInfo("[bd] restore hold begin t=%lld fromMax=%d",
                      static_cast<long long>(QDateTime::currentMSecsSinceEpoch()),
                      m_minimizedFromMaximized ? 1 : 0);
            // 标记"刚最小化过"：任务栏恢复的 WINDOWPOS 修正只认这个标志，避免误伤用户放大
            m_minimizedPending = true;
            // ⚠ 同时置位"亚克力销毁重建护栏"：窗口落到图标位置时会发 WM_MOVE → moveTimer
            //   → reassertBackdrop，若此刻做 NONE→Acrylic，DWM 会在图标位置把系统标题栏画
            //   进扩展帧，恢复后残留在亚克力层下（用户截图左上角白框）。护栏在恢复稳定前
            //   一直拦着 reassertBackdrop 的销毁重建。
            m_restoreBackdropHold = true;
        }
        // 最大化窗从任务栏恢复会发 SIZE_MAXIMIZED，而非 SIZE_RESTORED；两条都要
        // 按 m_minimizedPending 启动恢复调度，否则最大化恢复完全绕过 heal/表面重建。
        if (m->wParam == SIZE_RESTORED || m->wParam == SIZE_MAXIMIZED) {
            // 清"刚最小化"标志；若确实从最小化恢复（之前标过），任务栏/系统恢复已把
            // 窗口的 DPI 坐标空间弄乱（外部 DPI-unaware 视角从 1290 变 1613，DWM 按"标准窗"
            // 重画标题栏/描边）。不追坐标修正——应用自身读到的是正确物理矩形，追坐标没意义；
            // 改为**归一化**：多拍强制拉回正常矩形 + 剥标准帧 + 重挂亚克力，逼 DWM 丢弃已画
            // 的系统标题栏。多拍是因为恢复动画/焦点转移可能在几百 ms 内分几波重写样式/重排，
            // 单拍拦不住后到的波次。
            const bool fromMinimize = m_minimizedPending;
            const bool restoreFromMaximized = m_minimizedFromMaximized;
            m_minimizedPending = false;
            m_minimizedFromMaximized = false;
            if (fromMinimize) {
                // 焦点表面观察窗从恢复算起持续 15s。任务管理器关闭、shell 前台交接等
                // 晚到激活可能越过 5s 亚克力护栏，期间由单一 focusSurfaceTimer 合并处理。
                static constexpr qint64 kRestoreSurfaceWatchMs = 15000;
                const qint64 restoreNow = QDateTime::currentMSecsSinceEpoch();
                m_restoreSurfaceWatchUntilMs = restoreNow + kRestoreSurfaceWatchMs;
                // 恢复稳定后只安排一次非几何表面清理；晚到的焦点事件会重启同一发。
                m_focusSurfaceTimer->start(900);
                if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG"))
                    qInfo("[bd] restore schedule t=%lld fromMax=%d focusWatch=%lld",
                          static_cast<long long>(restoreNow),
                          restoreFromMaximized ? 1 : 0,
                          static_cast<long long>(kRestoreSurfaceWatchMs));
                static const int kNormMs[] = { 0, 80, 250, 600 };
                // 归一化进行中：护栏置位，期间不把窗口矩形写回 m_normalRect（见成员注释）
                m_restoreGuard = true;
                QTimer::singleShot(kNormMs[sizeof(kNormMs) / sizeof(kNormMs[0]) - 1] + 200,
                                   this, [this]() {
                                       m_restoreGuard = false;
                                       // 恢复过渡中最后一条 WM_NCACTIVATE 只能缓存。
                                       // 归一化结束后补放，DWM 才能在正确几何上更新焦点着色。
                                       scheduleDeferredNcActivate(0);
                                   });
                // ⚠ 恢复稳定后才放行 reassertBackdrop 的 NONE→Acrylic 销毁重建：5s 覆盖
                //   normalizeAfterRestore(0~600ms) + heal 自愈(4s)，期间 DWM 已把窗口从
                //   图标位置还原、帧已重算，再销毁重建亚克力不会再画系统标题栏。
                QTimer::singleShot(5000, this, [this]() { m_restoreBackdropHold = false; });
                for (int d : kNormMs)
                    QTimer::singleShot(d, this, [this]() { normalizeAfterRestore(); });
                // 持续自愈：DWM 可能在恢复动画/焦点转移的任意一拍才画系统标题栏，
                // 单拍拦不住，开一段重复清理兜底。
                startHealTimer();
            }
        }
        // ---- 正常态持续记录窗口矩形（物理，权威基准）----
        // 非最小化、非最大化、非"恢复归一化中"的每次 WM_SIZE/WM_MOVE 都刷新。最小化时
        // 窗口落到 (-25600,-25600) 199x34，绝不能记；恢复瞬间可能先放大（任务栏把旧物理
        // 当逻辑用），有 m_restoreGuard 挡着也不记。只有稳定正常态的矩形才配当"下次恢复
        // 的基准"，这样下次恢复检测放大才不会被污染的 1613 骗过去。
        if (!IsIconic(hwnd) && !IsZoomed(hwnd) && !m_restoreGuard) {
            RECT wr{};
            if (GetWindowRect(hwnd, &wr) && wr.right > wr.left && wr.bottom > wr.top)
                m_normalRect = QRect(wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top);
        }
        const bool edge = IsZoomed(hwnd) || m_window->visibility() == QWindow::FullScreen;
        if (edge != m_edgeHints) {
            m_edgeHints = edge;
            if (edge) {
                suppressSystemFrame(hwnd);
            } else {
                // 还原态只把圆角偏好放回去。描边色保持 NONE（applyToWindow 里设的常态），
                // 不要在每次进出最大化时去动它 —— DWM 属性写多了会在标题栏/边框上留下旧位图。
                int corner = kCornerRound;
                DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner,
                                      sizeof(corner));
            }
        }
    }

    // 亚克力生效时窗口带标准边框，客户区必须自己抹平：
    //  - 普通态：客户区 = 整个窗口矩形（边框被吃掉，内容铺到窗口边缘，圆角交给 DWM 裁）
    //  - 最大化：客户区 = **监视器工作区**。带边框的窗口最大化后，Windows 会把窗口矩形
    //    在工作区外各扩一圈（本机 125% DPI 是 9 物理像素）——那圈是边框该待的地方。
    //    若照抄系统建议的 rgrc[0]（= 扩过圈的窗口矩形），内容会宽出工作区：左边/顶部各丢
    //    9px 看不见、底部那 9px 钻进任务栏。所以这里按工作区重算，边框仍在工作区外，不动。
    //  - F11 全屏：客户区 = 整块屏幕（Qt 的全屏窗贴的是 rcMonitor，不是工作区）
    if (m->message == WM_NCCALCSIZE && m->wParam == TRUE && result && m->lParam) {
        auto *p = reinterpret_cast<NCCALCSIZE_PARAMS *>(m->lParam);
        const RECT proposed = p->rgrc[0];   // 系统建议的新客户区
        // ⚠ 普通态**保持系统建议的 proposed（rgrc[0]）不变**（见 else 分支）。玻璃态窗口
        //   无 WS_CAPTION/WS_THICKFRAME（非客户区=0），系统建议的 proposed 就是"新窗口矩形"
        //   本身，客户区随窗口同量变化、天然铺满整窗。不要抄 rgrc[1]（旧矩形，窗口尺寸在变
        //   时会把客户区冻在旧尺寸），也不要去抄 WM_WINDOWPOSCHANGING 记下的快照（最大化/
        //   全屏往返后会残留，尺寸变小就按旧坐标缩进去，窗口边上留一圈没人画的带子）。
        if (IsZoomed(hwnd)) {
            const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (mon && GetMonitorInfoW(mon, &mi)) p->rgrc[0] = mi.rcWork;
        } else if (m_window->visibility() == QWindow::FullScreen) {
            const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (mon && GetMonitorInfoW(mon, &mi)) p->rgrc[0] = mi.rcMonitor;
        } else {
            // ⚠ 普通态**保持系统建议的 proposed（rgrc[0]）不变，不要抄 rgrc[1]**！
            //   玻璃态窗口无 WS_CAPTION/WS_THICKFRAME（非客户区=0），系统建议的 proposed
            //   就是"新窗口矩形"本身（实测 propos == 新尺寸）。rgrc[1] 是**移动/缩放前**的
            //   旧窗口矩形；窗口尺寸一在变（F11 全屏、拖边缩放、最大化往返），抄它就会把
            //   客户区冻在旧尺寸 → 窗口已放大、内容停在原态（复现：F11 后 win=1920x1080
            //   但 client=1613x940，diff=307x140）。若最小化→恢复过渡瞬时带回 WS_CAPTION，
            //   proposed 会被减标题栏，但那由样式守护在每条消息上剥 WS_CAPTION + 重发
            //   SWP_FRAMECHANGED 触发新的 NCCALCSIZE 自愈，这里不必强行覆盖。
        }
        *result = 0;
        if (!qEnvironmentVariableIsEmpty("MUYUN_GLASS_DEBUG")) {
            static int n = 0;
            ++n;
            RECT gr{};
            GetWindowRect(hwnd, &gr);
            QQuickItem *ci = nullptr;
            if (auto *qw = qobject_cast<QQuickWindow *>(m_window)) ci = qw->contentItem();
            qInfo("[bd] nccalcsize #%d zoomed=%d fs=%d rgrc=%ld,%ld,%ld,%ld"
                  " getrect=%ld,%ld,%ld,%ld propos=%ld,%ld,%ld,%ld"
                  " qt=%d,%d %dx%d content=%s",
                  n, IsZoomed(hwnd) ? 1 : 0,
                  m_window->visibility() == QWindow::FullScreen ? 1 : 0, p->rgrc[0].left,
                  p->rgrc[0].top, p->rgrc[0].right, p->rgrc[0].bottom, gr.left, gr.top,
                  gr.right, gr.bottom, proposed.left, proposed.top, proposed.right,
                  proposed.bottom, m_window->x(), m_window->y(), m_window->width(),
                  m_window->height(),
                  ci ? QStringLiteral("%1,%2 %3x%4")
                           .arg(ci->x()).arg(ci->y()).arg(ci->width()).arg(ci->height())
                           .toUtf8().constData()
                     : "-");
        }
        return true;
    }

    // 最大化几何对齐交给 FramelessWindow 的 WM_WINDOWPOSCHANGING 分支（避免两处重复改）
#else
    Q_UNUSED(eventType) Q_UNUSED(message) Q_UNUSED(result)
#endif
    return false;
}

} // namespace Muyun
