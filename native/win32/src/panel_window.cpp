#include "panel_window.h"

#include <dwmapi.h>
#include <mmsystem.h>
#include <shlobj.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <cmath>

#include "mini_json.h"

namespace agy {
namespace {

constexpr wchar_t kPanelClass[] = L"AgyIslandPanelWindow";
constexpr UINT_PTR kSuspendTimerId = 201;
constexpr UINT kSuspendDelayMs = 60000;
constexpr UINT WM_APP_ANIM_TICK = WM_APP + 21;
constexpr double kExpandAnimMs = 195.0;
constexpr double kCollapseAnimMs = 155.0;
constexpr int kResizeGripDip = 7;

#ifndef DWMWA_TRANSITIONS_FORCEDISABLED
#define DWMWA_TRANSITIONS_FORCEDISABLED 3
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMSBT_NONE
#define DWMSBT_NONE 1
#endif
#ifndef DWMSBT_TRANSIENTWINDOW
#define DWMSBT_TRANSIENTWINDOW 3
#endif

// Strictly monotonic ease-out curves: crisp launch, smooth zero-overshoot settle.
double EaseOutQuart(double t) {
  const double inv = 1.0 - t;
  return 1.0 - inv * inv * inv * inv;
}

double EaseInOutCubic(double t) {
  return (t < 0.5) ? (4.0 * t * t * t) : (1.0 - std::pow(-2.0 * t + 2.0, 3.0) / 2.0);
}

int LerpInt(int a, int b, double t) {
  return static_cast<int>(std::lround(static_cast<double>(a) + (static_cast<double>(b - a) * t)));
}

std::wstring GetWebViewUserDataDir() {
  wchar_t localApp[MAX_PATH]{};
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localApp))) {
    std::wstring base = std::wstring(localApp) + L"\\agy-island";
    CreateDirectoryW(base.c_str(), nullptr);
    std::wstring dir = base + L"\\webview2";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
  }
  return L"";
}

// Lightweight zero-WRL COM handler for WebView2 async callbacks.
template <typename Interface, typename Arg1, typename Arg2>
class SimpleComHandler : public Interface {
 public:
  using Fn = std::function<HRESULT(Arg1, Arg2)>;
  explicit SimpleComHandler(Fn fn) : refCount_(1), fn_(std::move(fn)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(Interface)) {
      *ppv = static_cast<Interface*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG c = --refCount_;
    if (c == 0) delete this;
    return c;
  }

  HRESULT STDMETHODCALLTYPE Invoke(Arg1 a1, Arg2 a2) override {
    return fn_(a1, a2);
  }

 private:
  ~SimpleComHandler() = default;
  std::atomic<ULONG> refCount_;
  Fn fn_;
};

// Process-wide shared CoreWebView2Environment so multiple independent PanelWindows
// share a single Browser/GPU/Network process (~25-40MB incremental per open window).
ICoreWebView2Environment* gSharedWebViewEnv = nullptr;
bool gSharedEnvCreating = false;
std::vector<std::function<void(HRESULT, ICoreWebView2Environment*)>> gSharedEnvWaiters;

void AcquireSharedWebView2Environment(
    const std::wstring& userData,
    std::function<void(HRESULT, ICoreWebView2Environment*)> onReady) {
  if (gSharedWebViewEnv) {
    onReady(S_OK, gSharedWebViewEnv);
    return;
  }
  gSharedEnvWaiters.push_back(std::move(onReady));
  if (gSharedEnvCreating) return;
  gSharedEnvCreating = true;

  auto* handler = new SimpleComHandler<
      ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
      HRESULT,
      ICoreWebView2Environment*>(
      [](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
        gSharedEnvCreating = false;
        if (SUCCEEDED(hr) && env) {
          gSharedWebViewEnv = env;
          gSharedWebViewEnv->AddRef();
        }
        auto waiters = std::move(gSharedEnvWaiters);
        gSharedEnvWaiters.clear();
        for (auto& cb : waiters) {
          cb(hr, gSharedWebViewEnv);
        }
        return S_OK;
      });
  CreateCoreWebView2EnvironmentWithOptions(
      nullptr,
      userData.empty() ? nullptr : userData.c_str(),
      nullptr,
      handler);
}

}  // namespace

void ShutdownSharedWebViewEnvironment() {
  if (gSharedWebViewEnv) {
    gSharedWebViewEnv->Release();
    gSharedWebViewEnv = nullptr;
  }
  gSharedEnvCreating = false;
  gSharedEnvWaiters.clear();
}

PanelWindow::PanelWindow(int port, std::string token, std::string slotId, IslandStateMachine& sm, Callbacks cb)
    : port_(port), token_(std::move(token)), slotId_(slotId.empty() ? "primary" : std::move(slotId)), sm_(sm), cb_(std::move(cb)) {}

PanelWindow::~PanelWindow() {
  if (alive_) alive_->store(false);
  StopAnimation();
  if (solidBgBrush_) {
    DeleteObject(solidBgBrush_);
    solidBgBrush_ = nullptr;
  }
  if (webview_) webview_->Release();
  if (controller_) {
    controller_->Close();
    controller_->Release();
  }
  if (env_) env_->Release();
  if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

RECT PanelWindow::GetCurrentRect() const {
  RECT rc{};
  if (hwnd_ && IsWindow(hwnd_)) {
    GetWindowRect(hwnd_, &rc);
  }
  return rc;
}

bool PanelWindow::Create(HINSTANCE hInst) {
  static bool classRegistered = false;
  if (!classRegistered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PanelWindow::WndProc;
    wc.hInstance = hInst;
    wc.hbrBackground = nullptr;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kPanelClass;
    if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
      classRegistered = true;
    }
  }

  // Use WS_THICKFRAME alongside WS_POPUP (and override WM_NCCALCSIZE to 0) so Win32
  // provides native smooth edge/corner resizing without visible system titlebar borders.
  hwnd_ = CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
      kPanelClass,
      L"Agy Island",
      WS_POPUP | WS_CLIPCHILDREN | WS_THICKFRAME,
      0, 0, 560, 540,
      nullptr,
      nullptr,
      hInst,
      this);
  if (!hwnd_) return false;

  SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
  BOOL disableTransitions = TRUE;
  DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTransitions, sizeof(disableTransitions));
  int cornerPref = DWMWCP_ROUND;
  DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
  ApplyDwmBackdropAndTheme();
  return true;
}

void PanelWindow::SetVisualStyle(
    ThemeId theme,
    MotionTier motionTier,
    bool acrylicBackdrop,
    const ThemeOverrides& overrides) {
  const bool changed =
      (theme_ != theme || acrylicBackdrop_ != acrylicBackdrop || themeOverrides_ != overrides);
  theme_ = theme;
  themeOverrides_ = overrides;
  motionTier_ = motionTier;
  acrylicBackdrop_ = acrylicBackdrop;
  if (changed && hwnd_) {
    ApplyDwmBackdropAndTheme();
  }
}

void PanelWindow::ApplyDwmBackdropAndTheme() {
  if (!hwnd_) return;
  const ThemeId eff = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
  const OpticalThemePalette pal = GetOpticalPalette(eff, themeOverrides_);

  if (!solidBgBrush_ || solidBgRgb_ != pal.surfaceRgb) {
    if (solidBgBrush_) DeleteObject(solidBgBrush_);
    solidBgRgb_ = pal.surfaceRgb;
    const COLORREF cr = RGB(
        (pal.surfaceRgb >> 16) & 0xFF,
        (pal.surfaceRgb >> 8) & 0xFF,
        pal.surfaceRgb & 0xFF);
    solidBgBrush_ = CreateSolidBrush(cr);
  }

  BOOL darkMode = pal.isLight ? FALSE : TRUE;
  DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));

  if (acrylicBackdrop_) {
    MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    int backdrop = DWMSBT_TRANSIENTWINDOW;
    DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
  } else {
    MARGINS margins{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    int backdrop = DWMSBT_NONE;
    DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
  }

  if (controller_) {
    ICoreWebView2Controller2* ctrl2 = nullptr;
    if (SUCCEEDED(controller_->QueryInterface(IID_PPV_ARGS(&ctrl2))) && ctrl2) {
      const BYTE r = static_cast<BYTE>((pal.surfaceRgb >> 16) & 0xFF);
      const BYTE g = static_cast<BYTE>((pal.surfaceRgb >> 8) & 0xFF);
      const BYTE b = static_cast<BYTE>(pal.surfaceRgb & 0xFF);
      COREWEBVIEW2_COLOR bg = acrylicBackdrop_
          ? COREWEBVIEW2_COLOR{0, r, g, b}
          : COREWEBVIEW2_COLOR{255, r, g, b};
      ctrl2->put_DefaultBackgroundColor(bg);
      ctrl2->Release();
    }
  }
}

void PanelWindow::SetConfiguredSize(int widthDip, int heightDip) {
  configuredWidthDip_ = std::clamp(widthDip, 360, 1100);
  configuredHeightDip_ = std::clamp(heightDip, 340, 1000);
}

void PanelWindow::SetSideDockConfig(const std::wstring& edge, int widthDip, int heightDip) {
  sidePanelEdge_ = (edge == L"left") ? L"left" : L"right";
  sidePanelWidthDip_ = std::clamp(widthDip, 380, 1400);
  sidePanelHeightDip_ = (heightDip <= 0) ? 0 : std::clamp(heightDip, 420, 2400);
}

void PanelWindow::SetAnimationFps(int fps) {
  animationFps_ = std::clamp(fps, 30, 120);
}

void PanelWindow::ApplyOpacity(float opacity) {
  targetOpacity_ = std::clamp(opacity, 0.72f, 1.0f);
  if (!hwnd_ || animState_ != AnimState::None) return;
  BYTE alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(targetOpacity_ * 255.0f)), 180, 255));
  SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
}

RECT PanelWindow::ComputeTargetRect(const std::wstring& expandMode, bool followActiveMonitor, float& outScale) {
  MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor);
  outScale = mon.dpiScale;
  const float s = mon.dpiScale;
  const int monW = mon.monitorArea.right - mon.monitorArea.left;
  const int monH = mon.monitorArea.bottom - mon.monitorArea.top;

  const int w = std::min(monW - 32, static_cast<int>(std::lround(static_cast<float>(configuredWidthDip_) * s)));
  const int h = std::min(monH - 48, static_cast<int>(std::lround(static_cast<float>(configuredHeightDip_) * s)));

  int x = 0;
  int y = 0;
  const bool hasCapRect = (lastCapsuleRect_.right > lastCapsuleRect_.left && lastCapsuleRect_.bottom > lastCapsuleRect_.top);
  const int capCenterX = hasCapRect ? ((lastCapsuleRect_.left + lastCapsuleRect_.right) / 2) : (mon.monitorArea.left + static_cast<int>(std::lround(monW * sm_.anchorXRatio())));
  const int capCenterY = hasCapRect ? ((lastCapsuleRect_.top + lastCapsuleRect_.bottom) / 2) : (mon.monitorArea.top + static_cast<int>(std::lround(monH * sm_.anchorYRatio())));
  const DockEdge edge = anchorDockEdge_;

  if (anchorTaskbarDock_ != TaskbarDock::None) {
    const int margin = std::max(8, static_cast<int>(std::lround(10.0f * s)));
    if (anchorTaskbarDock_ == TaskbarDock::Right) {
      x = hasCapRect ? (lastCapsuleRect_.right - w) : (mon.workArea.right - w - margin);
    } else {
      x = hasCapRect ? lastCapsuleRect_.left : (mon.workArea.left + margin);
    }
    x = std::clamp(x, static_cast<int>(mon.workArea.left + 8), std::max(static_cast<int>(mon.workArea.left + 8), static_cast<int>(mon.workArea.right - w - 8)));
    y = mon.workArea.bottom - h - margin;
    y = std::max(static_cast<int>(mon.workArea.top + 8), y);
  } else if (expandMode == L"spotlight" && edge == DockEdge::Top) {
    x = mon.monitorArea.left + (monW - w) / 2;
    y = mon.monitorArea.top + static_cast<int>(std::lround(monH * 0.16f));
  } else if (edge == DockEdge::Left) {
    const int margin = std::max(8, static_cast<int>(std::lround(10.0f * s)));
    x = mon.workArea.left + margin;
    y = capCenterY - h / 2;
    y = std::max(static_cast<int>(mon.workArea.top + 8), std::min(static_cast<int>(mon.workArea.bottom - h - 10), y));
  } else if (edge == DockEdge::Right) {
    const int margin = std::max(8, static_cast<int>(std::lround(10.0f * s)));
    x = mon.workArea.right - w - margin;
    y = capCenterY - h / 2;
    y = std::max(static_cast<int>(mon.workArea.top + 8), std::min(static_cast<int>(mon.workArea.bottom - h - 10), y));
  } else {
    x = capCenterX - w / 2;
    x = std::max(static_cast<int>(mon.monitorArea.left + 12), std::min(static_cast<int>(mon.monitorArea.right - w - 12), x));
    if (edge == DockEdge::Top) {
      y = mon.monitorArea.top + static_cast<int>(std::lround(6.0f * s));
    } else {
      y = hasCapRect
          ? (lastCapsuleRect_.bottom + static_cast<int>(std::lround(6.0f * s)))
          : (mon.monitorArea.top + static_cast<int>(std::lround(6.0f * s)) + static_cast<int>(std::lround(monH * sm_.anchorYRatio())));
    }
    y = std::max(static_cast<int>(mon.monitorArea.top + 6), std::min(static_cast<int>(mon.workArea.bottom - h - 10), y));
  }

  return RECT{x, y, x + w, y + h};
}

RECT PanelWindow::ComputeSideDockRect(float& outScale) {
  RECT workArea{};
  float scale = currentDpiScale_ >= 0.75f ? currentDpiScale_ : 1.0f;

  HMONITOR hMon = hwnd_ ? MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) : nullptr;
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (hMon && GetMonitorInfoW(hMon, &mi)) {
    workArea = mi.rcWork;
    scale = GetMonitorDpiScale(hMon);
  } else {
    MonitorInfoBox mon = GetTargetMonitor(currentFollowActive_);
    workArea = mon.workArea;
    scale = mon.dpiScale;
  }

  outScale = scale;
  const int workW = std::max(400L, workArea.right - workArea.left);
  const int workH = std::max(360L, workArea.bottom - workArea.top);
  const int margin = std::max(4, static_cast<int>(std::lround(6.0f * scale)));
  const int fullH = std::max(340, workH - margin * 2);

  const int minW = static_cast<int>(std::lround(380.0f * scale));
  const int maxW = std::max(minW, static_cast<int>(std::lround(static_cast<float>(workW) * 0.85f)));
  const int w = std::clamp(static_cast<int>(std::lround(static_cast<float>(sidePanelWidthDip_) * scale)), minW, maxW);

  const int minH = std::min(fullH, static_cast<int>(std::lround(420.0f * scale)));
  const int h = (sidePanelHeightDip_ <= 0)
      ? fullH
      : std::clamp(static_cast<int>(std::lround(static_cast<float>(sidePanelHeightDip_) * scale)), minH, fullH);

  const int x = (sidePanelEdge_ == L"left") ? (workArea.left + margin) : (workArea.right - margin - w);
  const int y = workArea.top + margin + (fullH - h) / 2;
  return RECT{x, y, x + w, y + h};
}

void PanelWindow::ResizeWebView() {
  if (!controller_ || !hwnd_) return;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int grip = std::max(3, static_cast<int>(std::lround(4.0f * currentDpiScale_)));

  // During expand/collapse animation, keep WebView2 bounds locked to the target panel size
  // so text never reflows mid-animation and scrollTop never jumps back/forth on open!
  LONG boundsW = std::max<LONG>(10, (rc.right - rc.left) - grip * 2);
  LONG boundsH = std::max<LONG>(10, (rc.bottom - rc.top) - grip - 1);
  if (animState_ != AnimState::None && animTargetW_ > 0 && animTargetH_ > 0) {
    boundsW = std::max<LONG>(10, static_cast<LONG>(animTargetW_) - grip * 2);
    boundsH = std::max<LONG>(10, static_cast<LONG>(animTargetH_) - grip - 1);
  }
  RECT webRc{rc.left + grip, rc.top + 1, rc.left + grip + boundsW, rc.top + 1 + boundsH};
  controller_->put_Bounds(webRc);
}

void PanelWindow::StopAnimation() {
  if (hwnd_) {
    FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_ANIM_TICK);
  }
  animState_ = AnimState::None;
}

void PanelWindow::StartAnimation(AnimState mode, const RECT& fromRect, const RECT& toRect) {
  StopAnimation();
  animState_ = mode;
  LARGE_INTEGER freq{}, now{};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&now);
  qpcFreq_ = static_cast<uint64_t>(std::max<LONGLONG>(1, freq.QuadPart));
  animStartQpc_ = static_cast<uint64_t>(now.QuadPart);
  lastAnimQpc_ = animStartQpc_;
  animDurationMs_ = (mode == AnimState::Expanding) ? kExpandAnimMs : kCollapseAnimMs;
  animFromRect_ = fromRect;
  animToRect_ = toRect;
  const RECT& stableRect = (mode == AnimState::Collapsing) ? fromRect : toRect;
  animTargetW_ = stableRect.right - stableRect.left;
  animTargetH_ = stableRect.bottom - stableRect.top;
  if (mode == AnimState::SideDocking) {
    sideDockSpring_.Snap(fromRect);
    sideDockSpring_.Retarget(toRect, motionTier_);
  }

  StepAnimation();

  if (animState_ != AnimState::None && hwnd_) {
    FrameConductor::Instance().Subscribe(hwnd_, WM_APP_ANIM_TICK, animationFps_, FrameRateMode::HighFps);
  }
}

void PanelWindow::StepAnimation() {
  if (animState_ == AnimState::None || !hwnd_) return;

  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  const uint64_t nowQpc = static_cast<uint64_t>(now.QuadPart);
  const double elapsedMs = static_cast<double>(nowQpc - animStartQpc_) * 1000.0 /
      static_cast<double>(qpcFreq_);
  const float dtSec = (lastAnimQpc_ > 0 && nowQpc >= lastAnimQpc_)
      ? std::clamp(static_cast<float>(static_cast<double>(nowQpc - lastAnimQpc_) / static_cast<double>(qpcFreq_)), 0.001f, 0.05f)
      : (1.0f / static_cast<float>(std::max(30, animationFps_)));
  lastAnimQpc_ = nowQpc;
  const double rawT = std::clamp(elapsedMs / animDurationMs_, 0.0, 1.0);

  if (animState_ == AnimState::SideDocking) {
    const SpringParams sp = GetSpringPreset("snappy");
    const bool stillMoving = sideDockSpring_.Step(dtSec, sp, motionTier_);
    const RECT cur = stillMoving ? sideDockSpring_.CurrentRect() : animToRect_;
    const int curW = std::max<int>(120, cur.right - cur.left);
    const int curH = std::max<int>(120, cur.bottom - cur.top);
    SetWindowPos(
        hwnd_, HWND_TOPMOST,
        cur.left, cur.top, curW, curH,
        SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!stillMoving) {
      StopAnimation();
      animTargetW_ = 0;
      animTargetH_ = 0;
      ApplyOpacity(targetOpacity_);
      ResizeWebView();
    }
    return;
  }

  if (animState_ == AnimState::Expanding) {
    // Damped-spring slide + smooth opacity fade at locked target dimensions (zero WebView reflow).
    const SpringParams sp = GetSpringPreset("gentle");
    const double geoT = static_cast<double>(EvalDampedSpring(static_cast<float>(elapsedMs), sp, motionTier_));
    const double alphaT = (keepOpaqueDuringAnim_ || useCssFadeDuringAnim_ || motionTier_ == MotionTier::Off)
        ? 1.0
        : EaseOutQuart(std::clamp(elapsedMs / 150.0, 0.0, 1.0));
    const int x = LerpInt(animFromRect_.left, animToRect_.left, geoT);
    const int y = LerpInt(animFromRect_.top, animToRect_.top, geoT);

    if (useCssFadeDuringAnim_) {
      SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    } else {
      BYTE alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(alphaT * targetOpacity_ * 255.0)), 1, 255));
      SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
    }
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);

    if (IsSpringSettled(static_cast<float>(elapsedMs), sp, motionTier_)) {
      StopAnimation();
      keepOpaqueDuringAnim_ = false;
      useCssFadeDuringAnim_ = false;
      animTargetW_ = 0;
      animTargetH_ = 0;
      SetWindowPos(
          hwnd_, HWND_TOPMOST,
          animToRect_.left, animToRect_.top,
          0, 0,
          SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
      ApplyOpacity(targetOpacity_);
      ResizeWebView();
    }
  } else if (animState_ == AnimState::Collapsing) {
    const double collapseT = (motionTier_ == MotionTier::Off) ? 1.0 : rawT;
    const double geoT = EaseInOutCubic(collapseT);
    const double alphaT = 1.0 - EaseOutQuart(collapseT);
    const int x = LerpInt(animFromRect_.left, animToRect_.left, geoT);
    const int y = LerpInt(animFromRect_.top, animToRect_.top, geoT);

    if (useCssFadeDuringAnim_) {
      SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    } else {
      BYTE alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(alphaT * targetOpacity_ * 255.0)), 1, 255));
      SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
    }
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);

    if (collapseT >= 1.0) {
      StopAnimation();
      useCssFadeDuringAnim_ = false;
      animTargetW_ = 0;
      animTargetH_ = 0;
      ShowWindow(hwnd_, SW_HIDE);
      if (controller_) controller_->put_IsVisible(FALSE);
      SetTimer(hwnd_, kSuspendTimerId, kSuspendDelayMs, nullptr);
      if (cb_.onCollapseAnimationDone) cb_.onCollapseAnimationDone();
    }
  }
}

void PanelWindow::InitWebView2() {
  if (webViewReady_ || webViewInitializing_ || !hwnd_) return;
  webViewInitializing_ = true;

  std::wstring userData = GetWebViewUserDataDir();
  auto alive = alive_;
  AcquireSharedWebView2Environment(
      userData,
      [this, alive](HRESULT hr, ICoreWebView2Environment* env) {
        if (!alive->load() || !hwnd_ || !IsWindow(hwnd_)) return;
        if (FAILED(hr) || !env) {
          webViewInitializing_ = false;
          return;
        }
        env_ = env;
        env_->AddRef();

        auto* ctrlHandler = new SimpleComHandler<
            ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
            HRESULT,
            ICoreWebView2Controller*>(
            [this, alive](HRESULT hrCtrl, ICoreWebView2Controller* ctrl) -> HRESULT {
              if (!alive->load() || !hwnd_ || !IsWindow(hwnd_)) {
                if (SUCCEEDED(hrCtrl) && ctrl) ctrl->Close();
                return S_OK;
              }
              webViewInitializing_ = false;
              if (FAILED(hrCtrl) || !ctrl) return hrCtrl;

              controller_ = ctrl;
              controller_->AddRef();
              controller_->get_CoreWebView2(&webview_);

              ApplyDwmBackdropAndTheme();
              ResizeWebView();
              controller_->put_IsVisible(TRUE);

              if (webview_) {
                ICoreWebView2Settings* settings = nullptr;
                if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
                  settings->put_AreDefaultContextMenusEnabled(TRUE);
                  settings->put_IsStatusBarEnabled(FALSE);
                  settings->put_IsZoomControlEnabled(FALSE);
                  settings->Release();
                }

                std::wstring script =
                    L"window.__AGY_ISLAND_BOOTSTRAP__ = { port: " +
                    std::to_wstring(port_) +
                    L", token: \"" + EscapeJsonWide(Utf8ToWide(token_)) +
                    L"\", slotId: \"" + EscapeJsonWide(Utf8ToWide(slotId_)) +
                    L"\", native: true };";
                webview_->AddScriptToExecuteOnDocumentCreated(script.c_str(), nullptr);

                EventRegistrationToken accToken{};
                controller_->add_AcceleratorKeyPressed(
                    new SimpleComHandler<
                        ICoreWebView2AcceleratorKeyPressedEventHandler,
                        ICoreWebView2Controller*,
                        ICoreWebView2AcceleratorKeyPressedEventArgs*>(
                        [this, alive](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                          if (!alive->load()) return S_OK;
                          COREWEBVIEW2_KEY_EVENT_KIND kind{};
                          UINT key = 0;
                          if (SUCCEEDED(args->get_KeyEventKind(&kind)) &&
                              SUCCEEDED(args->get_VirtualKey(&key)) &&
                              key == VK_ESCAPE &&
                              (kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN ||
                               kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN)) {
                            args->put_Handled(TRUE);
                            if (uiOverlayOpen_) {
                              if (webview_) {
                                webview_->PostWebMessageAsJson(L"{\"type\":\"close_overlay\"}");
                              }
                            } else if (cb_.onCollapseRequested) {
                              cb_.onCollapseRequested(CollapseReason::Escape);
                            }
                          }
                          return S_OK;
                        }),
                    &accToken);

                EventRegistrationToken msgToken{};
                webview_->add_WebMessageReceived(
                    new SimpleComHandler<
                        ICoreWebView2WebMessageReceivedEventHandler,
                        ICoreWebView2*,
                        ICoreWebView2WebMessageReceivedEventArgs*>(
                        [this, alive](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                          if (!alive->load()) return S_OK;
                          LPWSTR rawJson = nullptr;
                          if (SUCCEEDED(args->get_WebMessageAsJson(&rawJson)) && rawJson) {
                            std::wstring rawMsg(rawJson);
                            CoTaskMemFree(rawJson);
                            JsonValue parsed;
                            if (ParseJson(WideToUtf8(rawMsg), parsed) && parsed.isObject()) {
                              const std::string type = parsed.GetString("type");
                              if (type == "escape_action") {
                                if (cb_.onCollapseRequested) cb_.onCollapseRequested(CollapseReason::Escape);
                              } else if (type == "collapse") {
                                if (cb_.onCollapseRequested) cb_.onCollapseRequested(CollapseReason::CloseButton);
                              } else if (type == "focus_host") {
                                if (cb_.onFocusHost) cb_.onFocusHost();
                              } else if (type == "toggle_side_dock") {
                                if (cb_.onSideDockToggleRequested) cb_.onSideDockToggleRequested(false, true);
                              } else if (type == "set_side_dock") {
                                bool enabled = parsed.GetBool("enabled", false);
                                if (cb_.onSideDockToggleRequested) cb_.onSideDockToggleRequested(enabled, false);
                              } else if (type == "set_pinned") {
                                bool pinned = parsed.GetBool("pinned", false);
                                if (cb_.onPinnedChanged) cb_.onPinnedChanged(pinned);
                              } else if (type == "begin_drag") {
                                // Allow dragging panel by empty topbar area to reposition island dock or switch side edge.
                                userModifyingGeometry_ = true;
                                ReleaseCapture();
                                SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                                userModifyingGeometry_ = false;
                                CommitCurrentGeometry();
                              } else if (type == "set_ui_overlay") {
                                uiOverlayOpen_ = parsed.GetBool("open", false);
                              } else if (type == "capture_screen") {
                                std::wstring capMode = Utf8ToWide(parsed.GetString("mode"));
                                std::wstring reqId = Utf8ToWide(parsed.GetString("requestId"));
                                if (cb_.onCaptureRequested) cb_.onCaptureRequested(capMode, reqId);
                              } else if (type == "open_file") {
                                std::wstring filePath = Utf8ToWide(parsed.GetString("path"));
                                bool reveal = parsed.GetBool("reveal", false);
                                OpenLocalFileOrReveal(filePath, reveal);
                              }
                            }
                          }
                          return S_OK;
                        }),
                    &msgToken);

                std::wstring url = L"http://127.0.0.1:" + std::to_wstring(port_) +
                    L"/?slot=" + Utf8ToWide(UrlEncodePathSegment(slotId_));
                webview_->Navigate(url.c_str());
              }

              webViewReady_ = true;
              if (pendingEnterAnim_ && webview_) {
                pendingEnterAnim_ = false;
                std::wstring enterJson = L"{\"type\":\"panel_enter\",\"originX\":" +
                    std::to_wstring(pendingOriginX_) + L",\"originY\":" +
                    std::to_wstring(pendingOriginY_) + L",\"useCssFade\":" +
                    (pendingCssFade_ ? L"true}" : L"false}");
                webview_->PostWebMessageAsJson(enterJson.c_str());
              }
              if (pendingShowFocus_) {
                pendingShowFocus_ = false;
                controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
                SendFocusMessage();
                SendSideDockState();
              }
              return S_OK;
            });

        env_->CreateCoreWebView2Controller(hwnd_, ctrlHandler);
      });
}

void PanelWindow::ResumeWebViewIfNeeded() {
  if (!isSuspended_ || !controller_) return;
  controller_->put_IsVisible(TRUE);
  isSuspended_ = false;
}

void PanelWindow::SuspendWebViewIfIdle() {
  if (!webview_ || sm_.isExpanded() || isSuspended_) return;
  if (controller_) controller_->put_IsVisible(FALSE);
  ICoreWebView2_3* wv3 = nullptr;
  if (SUCCEEDED(webview_->QueryInterface(IID_PPV_ARGS(&wv3))) && wv3) {
    auto alive = alive_;
    wv3->TrySuspend(
        new SimpleComHandler<
            ICoreWebView2TrySuspendCompletedHandler,
            HRESULT,
            BOOL>(
            [this, alive](HRESULT hr, BOOL ok) -> HRESULT {
              if (!alive->load()) return S_OK;
              if (SUCCEEDED(hr) && ok) isSuspended_ = true;
              return S_OK;
            }));
    wv3->Release();
  }
}

void PanelWindow::SendFocusMessage() {
  if (!webview_) return;
  std::wstring json = L"{\"type\":\"focus_input\",\"prevContext\":{\"title\":\"" +
      EscapeJsonWide(pendingPrevCtx_.title) + L"\",\"process\":\"" +
      EscapeJsonWide(pendingPrevCtx_.processName) + L"\"}}";
  webview_->PostWebMessageAsJson(json.c_str());
}

void PanelWindow::SendSideDockState() {
  if (!webview_) return;
  std::wstring json = std::wstring(L"{\"type\":\"side_dock_state\",\"active\":") +
      (isSideDock_ ? L"true" : L"false") +
      L",\"edge\":\"" + EscapeJsonWide(sidePanelEdge_) + L"\"}";
  webview_->PostWebMessageAsJson(json.c_str());
}

void PanelWindow::SendPanelMotionMessage(
    const wchar_t* type,
    const RECT& capsuleRect,
    const RECT& panelRect,
    bool useCssFade) {
  float ox = 50.0f;
  float oy = (anchorTaskbarDock_ != TaskbarDock::None) ? 100.0f : 0.0f;
  const int pW = panelRect.right - panelRect.left;
  const int pH = panelRect.bottom - panelRect.top;
  if (pW > 0 && pH > 0 && capsuleRect.right > capsuleRect.left && capsuleRect.bottom > capsuleRect.top) {
    const float capCx = static_cast<float>(capsuleRect.left + capsuleRect.right) * 0.5f;
    const float capCy = static_cast<float>(capsuleRect.top + capsuleRect.bottom) * 0.5f;
    ox = std::clamp((capCx - static_cast<float>(panelRect.left)) * 100.0f / static_cast<float>(pW), 0.0f, 100.0f);
    oy = std::clamp((capCy - static_cast<float>(panelRect.top)) * 100.0f / static_cast<float>(pH), 0.0f, 100.0f);
  }
  if (!webview_) {
    if (wcscmp(type, L"panel_enter") == 0) {
      pendingEnterAnim_ = true;
      pendingOriginX_ = ox;
      pendingOriginY_ = oy;
      pendingCssFade_ = useCssFade;
    }
    return;
  }
  std::wstring json = std::wstring(L"{\"type\":\"") + type +
      L"\",\"originX\":" + std::to_wstring(ox) +
      L",\"originY\":" + std::to_wstring(oy) +
      L",\"useCssFade\":" + (useCssFade ? L"true}" : L"false}");
  webview_->PostWebMessageAsJson(json.c_str());
}

void PanelWindow::ApplySideDock(bool enabled) {
  if (!hwnd_) return;
  RECT curRect{};
  const bool wasVisible = IsWindowVisible(hwnd_) != FALSE;
  if (wasVisible) {
    GetWindowRect(hwnd_, &curRect);
  }
  StopAnimation();
  isSideDock_ = enabled;

  float scale = currentDpiScale_;
  RECT target = enabled
      ? ComputeSideDockRect(scale)
      : ComputeTargetRect(currentExpandMode_, currentFollowActive_, scale);
  currentDpiScale_ = scale;

  SendSideDockState();
  if (wasVisible && motionTier_ != MotionTier::Off && !EqualRect(&curRect, &target)) {
    // Lock WebView2 layout to target dimensions before animating HWND bounds -> zero text reflow.
    animState_ = AnimState::SideDocking;
    animTargetW_ = target.right - target.left;
    animTargetH_ = target.bottom - target.top;
    ResizeWebView();
    StartAnimation(AnimState::SideDocking, curRect, target);
    return;
  }

  SetWindowPos(
      hwnd_, HWND_TOPMOST,
      target.left, target.top,
      target.right - target.left, target.bottom - target.top,
      SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  ResizeWebView();
  ApplyOpacity(targetOpacity_);
}

void PanelWindow::ShowAndFocus(
    const std::wstring& expandMode,
    bool followActiveMonitor,
    float opacity,
    const WindowContextInfo& prevCtx,
    const RECT& startCapsuleRect,
    DockEdge anchorDockEdge,
    TaskbarDock anchorTaskbarDock,
    const std::vector<RECT>& avoidRects) {
  if (!hwnd_) return;
  const bool alreadyVisible = IsWindowVisible(hwnd_) && !isSideDock_;
  RECT existingRect{};
  if (alreadyVisible) {
    GetWindowRect(hwnd_, &existingRect);
  }
  KillTimer(hwnd_, kSuspendTimerId);
  StopAnimation();
  isSideDock_ = false;
  lastCapsuleRect_ = startCapsuleRect;
  anchorDockEdge_ = anchorDockEdge;
  anchorTaskbarDock_ = anchorTaskbarDock;
  pendingPrevCtx_ = prevCtx;
  currentExpandMode_ = expandMode;
  currentFollowActive_ = followActiveMonitor;
  targetOpacity_ = std::clamp(opacity, 0.72f, 1.0f);

  float scale = 1.0f;
  RECT targetRect = ComputeTargetRect(expandMode, followActiveMonitor, scale);
  currentDpiScale_ = scale;

  // Smart side-by-side placement when multiple independent panels are open simultaneously:
  // nudge cleanly next to already-open panels so they don't bury each other.
  if (!alreadyVisible && !avoidRects.empty()) {
    MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor);
    const int gap = std::max(10, static_cast<int>(std::lround(12.0f * scale)));
    const int targetW = targetRect.right - targetRect.left;
    const int targetH = targetRect.bottom - targetRect.top;
    for (int pass = 0; pass < 4; ++pass) {
      bool shifted = false;
      for (const RECT& other : avoidRects) {
        if (std::abs(targetRect.left - other.left) < 120 && std::abs(targetRect.top - other.top) < 80) {
          int candX = other.right + gap;
          if (candX + targetW <= mon.workArea.right - 8) {
            targetRect.left = candX;
            targetRect.right = candX + targetW;
          } else if (other.left - gap - targetW >= mon.workArea.left + 8) {
            targetRect.left = other.left - gap - targetW;
            targetRect.right = targetRect.left + targetW;
          } else {
            const int cascX = std::clamp(
                static_cast<int>(other.left + 36),
                static_cast<int>(mon.workArea.left + 8),
                std::max(static_cast<int>(mon.workArea.left + 8), static_cast<int>(mon.workArea.right - targetW - 8)));
            const int cascY = std::clamp(
                static_cast<int>(other.top - 28),
                static_cast<int>(mon.workArea.top + 8),
                std::max(static_cast<int>(mon.workArea.top + 8), static_cast<int>(mon.workArea.bottom - targetH - 8)));
            targetRect = RECT{cascX, cascY, cascX + targetW, cascY + targetH};
          }
          shifted = true;
          break;
        }
      }
      if (!shifted) break;
    }
  }

  const int targetW = targetRect.right - targetRect.left;
  const int targetH = targetRect.bottom - targetRect.top;
  const int slidePx = std::max(10, static_cast<int>(std::lround(14.0f * scale)));
  int slideDx = 0;
  int slideDy = -slidePx;
  if (anchorTaskbarDock_ != TaskbarDock::None) {
    slideDx = 0;
    slideDy = slidePx;  // Slide upward smoothly from the taskbar
  } else if (anchorDockEdge_ == DockEdge::Left) {
    slideDx = -slidePx;
    slideDy = 0;
  } else if (anchorDockEdge_ == DockEdge::Right) {
    slideDx = slidePx;
    slideDy = 0;
  }
  const RECT fromRect = alreadyVisible
      ? RECT{existingRect.left, existingRect.top, existingRect.left + targetW, existingRect.top + targetH}
      : RECT{
            targetRect.left + slideDx,
            targetRect.top + slideDy,
            targetRect.left + slideDx + targetW,
            targetRect.top + slideDy + targetH,
        };

  // Ensure WS_EX_NOACTIVATE is absent so Windows IME candidate window binds properly to WebView2.
  LONG_PTR exStyle = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
  if (exStyle & WS_EX_NOACTIVATE) {
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, exStyle & ~WS_EX_NOACTIVATE);
  }

  // Lock WebView2 target dimensions BEFORE sizing/showing HWND so it never transiently snaps to an old size.
  animState_ = AnimState::Expanding;
  keepOpaqueDuringAnim_ = alreadyVisible;
  useCssFadeDuringAnim_ = (!alreadyVisible && acrylicBackdrop_ && targetOpacity_ >= 0.99f && motionTier_ != MotionTier::Off);
  animTargetW_ = targetW;
  animTargetH_ = targetH;
  if (!alreadyVisible) {
    SetLayeredWindowAttributes(hwnd_, 0, useCssFadeDuringAnim_ ? 255 : 1, LWA_ALPHA);
  }
  SetWindowPos(
      hwnd_, HWND_TOPMOST,
      fromRect.left, fromRect.top,
      targetW, targetH,
      SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  ResizeWebView();

  if (!alreadyVisible && motionTier_ != MotionTier::Off) {
    SendPanelMotionMessage(L"panel_enter", startCapsuleRect, targetRect, useCssFadeDuringAnim_);
  }

  if (webViewReady_) {
    ResumeWebViewIfNeeded();
    if (controller_) {
      controller_->put_IsVisible(TRUE);
    }
  }

  ShowWindow(hwnd_, SW_SHOW);

  HWND curFg = GetForegroundWindow();
  DWORD curTid = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
  DWORD myTid = GetCurrentThreadId();
  if (curTid && curTid != myTid) {
    AttachThreadInput(myTid, curTid, TRUE);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    AttachThreadInput(myTid, curTid, FALSE);
  } else {
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
  }

  StartAnimation(AnimState::Expanding, fromRect, targetRect);

  if (!webViewReady_) {
    pendingShowFocus_ = true;
    InitWebView2();
  } else {
    if (controller_) {
      controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
    SendFocusMessage();
    SendSideDockState();
  }
}

void PanelWindow::HideAndMaybeScheduleSuspend(const RECT& targetCapsuleRect) {
  if (!hwnd_) return;
  uiOverlayOpen_ = false;
  isSideDock_ = false;
  SendSideDockState();
  StopAnimation();

  RECT curRect{};
  GetWindowRect(hwnd_, &curRect);
  useCssFadeDuringAnim_ = (acrylicBackdrop_ && targetOpacity_ >= 0.99f && motionTier_ != MotionTier::Off);
  if (motionTier_ != MotionTier::Off) {
    SendPanelMotionMessage(L"panel_leave", targetCapsuleRect, curRect, useCssFadeDuringAnim_);
  }
  if (webview_) {
    webview_->PostWebMessageAsJson(L"{\"type\":\"panel_collapsed\"}");
  }
  const int slidePx = std::max(10, static_cast<int>(std::lround(14.0f * currentDpiScale_)));
  const DockEdge edge = sm_.dockEdge();
  int slideDx = 0;
  int slideDy = -slidePx;
  if (sm_.isTaskbarDocked()) {
    slideDx = 0;
    slideDy = slidePx;  // Slide downward back into the taskbar
  } else if (edge == DockEdge::Left) {
    slideDx = -slidePx;
    slideDy = 0;
  } else if (edge == DockEdge::Right) {
    slideDx = slidePx;
    slideDy = 0;
  }
  RECT toRect{
      curRect.left + slideDx,
      curRect.top + slideDy,
      curRect.right + slideDx,
      curRect.bottom + slideDy,
  };
  StartAnimation(AnimState::Collapsing, curRect, toRect);
}

void PanelWindow::NotifyHotkeyConflict(const std::wstring& msg) {
  if (!webview_) return;
  std::wstring json = L"{\"type\":\"hotkey_error\",\"message\":\"" + EscapeJsonWide(msg) + L"\"}";
  webview_->PostWebMessageAsJson(json.c_str());
}

void PanelWindow::OpenSettingsView() {
  if (!webview_) return;
  webview_->PostWebMessageAsJson(L"{\"type\":\"open_settings\"}");
}

void PanelWindow::SetCaptureInProgress(bool active) {
  captureInProgress_ = active;
}

void PanelWindow::SendCaptureResult(
    const std::wstring& requestId,
    bool ok,
    const std::wstring& mode,
    const std::wstring& name,
    const std::wstring& label,
    const std::string& base64Png,
    const std::wstring& errorMsg) {
  if (!webview_) return;
  std::wstring json = L"{\"type\":\"capture_result\",\"requestId\":\"" + EscapeJsonWide(requestId) +
      L"\",\"ok\":" + (ok ? L"true" : L"false") +
      L",\"mode\":\"" + EscapeJsonWide(mode) +
      L"\",\"name\":\"" + EscapeJsonWide(name) +
      L"\",\"label\":\"" + EscapeJsonWide(label) +
      L"\",\"mimeType\":\"image/png\",\"dataUrl\":\"";
  if (ok && !base64Png.empty()) {
    json += L"data:image/png;base64,";
    json += Utf8ToWide(base64Png);
  }
  json += L"\",\"error\":\"" + EscapeJsonWide(errorMsg) + L"\"}";
  webview_->PostWebMessageAsJson(json.c_str());
}

void PanelWindow::CommitCurrentGeometry() {
  if (!hwnd_) return;
  RECT rc{};
  GetWindowRect(hwnd_, &rc);
  const int wPx = rc.right - rc.left;
  const int hPx = rc.bottom - rc.top;
  if (wPx <= 0 || hPx <= 0) return;

  HMONITOR hMon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  GetMonitorInfoW(hMon, &mi);
  const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
  const int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;

  currentDpiScale_ = GetMonitorDpiScale(hMon);

  if (isSideDock_) {
    // Isolate side-dock geometry from regular compact window settings.
    const int workW = std::max(400L, mi.rcWork.right - mi.rcWork.left);
    const int workH = std::max(360L, mi.rcWork.bottom - mi.rcWork.top);
    const int marginPx = std::max(4, static_cast<int>(std::lround(6.0f * currentDpiScale_)));
    const int fullHDip = static_cast<int>(std::lround(static_cast<float>(workH - marginPx * 2) / currentDpiScale_));
    const int curHDip = static_cast<int>(std::lround(static_cast<float>(hPx) / currentDpiScale_));

    sidePanelWidthDip_ = std::clamp(static_cast<int>(std::lround(static_cast<float>(wPx) / currentDpiScale_)), 380, 1400);
    // Magnetically snap back to auto full-height when resized close to work-area height.
    sidePanelHeightDip_ = (std::abs(curHDip - fullHDip) <= 24) ? 0 : std::clamp(curHDip, 420, 2400);

    const double centerRelX =
        static_cast<double>(rc.left + wPx * 0.5 - mi.rcWork.left) / static_cast<double>(workW);
    if (centerRelX < 0.42) sidePanelEdge_ = L"left";
    else if (centerRelX > 0.58) sidePanelEdge_ = L"right";

    float scaleOut = currentDpiScale_;
    RECT snapped = ComputeSideDockRect(scaleOut);
    if (std::abs(snapped.left - rc.left) > 2 ||
        std::abs(snapped.top - rc.top) > 2 ||
        std::abs((snapped.right - snapped.left) - wPx) > 2 ||
        std::abs((snapped.bottom - snapped.top) - hPx) > 2) {
      SetWindowPos(
          hwnd_, HWND_TOPMOST,
          snapped.left, snapped.top,
          snapped.right - snapped.left, snapped.bottom - snapped.top,
          SWP_NOACTIVATE | SWP_NOOWNERZORDER);
      ResizeWebView();
    }
    SendSideDockState();
    if (cb_.onSideDockGeometryChanged) {
      cb_.onSideDockGeometryChanged(sidePanelEdge_, sidePanelWidthDip_, sidePanelHeightDip_);
    }
    return;
  }

  configuredWidthDip_ = std::clamp(static_cast<int>(std::lround(static_cast<float>(wPx) / currentDpiScale_)), 360, 1100);
  configuredHeightDip_ = std::clamp(static_cast<int>(std::lround(static_cast<float>(hPx) / currentDpiScale_)), 340, 1000);

  if (sm_.isTaskbarDocked()) {
    if (cb_.onGeometryChanged) {
      cb_.onGeometryChanged(configuredWidthDip_, configuredHeightDip_, sm_.anchorXRatio(), sm_.anchorYRatio());
    }
    return;
  }

  const int topGap = static_cast<int>(std::lround(6.0f * currentDpiScale_));
  double rawY = (monH > 0) ? (static_cast<double>(rc.top - mi.rcMonitor.top - topGap) / static_cast<double>(monH)) : 0.0;
  const int leftGap = rc.left - mi.rcWork.left;
  const int rightGap = mi.rcWork.right - rc.right;
  const int sideSnapPx = std::max(16, static_cast<int>(std::lround(24.0f * currentDpiScale_)));

  if (rawY < 0.025) {
    const double cx = static_cast<double>(rc.left + wPx / 2 - mi.rcMonitor.left);
    double ratioX = (monW > 0) ? (cx / static_cast<double>(monW)) : sm_.anchorXRatio();
    sm_.SetAnchorXRatio(std::clamp(ratioX, 0.08, 0.92));
    sm_.SetAnchorYRatio(0.0);
  } else if (leftGap <= sideSnapPx) {
    const double cy = static_cast<double>(rc.top + hPx / 2 - mi.rcMonitor.top);
    double ratioY = (monH > 0) ? (cy / static_cast<double>(monH)) : 0.36;
    sm_.SetAnchorXRatio(0.0);
    sm_.SetAnchorYRatio(std::clamp(ratioY, 0.08, 0.86));
  } else if (rightGap <= sideSnapPx) {
    const double cy = static_cast<double>(rc.top + hPx / 2 - mi.rcMonitor.top);
    double ratioY = (monH > 0) ? (cy / static_cast<double>(monH)) : 0.36;
    sm_.SetAnchorXRatio(1.0);
    sm_.SetAnchorYRatio(std::clamp(ratioY, 0.08, 0.86));
  } else {
    const double cx = static_cast<double>(rc.left + wPx / 2 - mi.rcMonitor.left);
    double ratioX = (monW > 0) ? (cx / static_cast<double>(monW)) : sm_.anchorXRatio();
    sm_.SetAnchorXRatio(std::clamp(ratioX, 0.06, 0.94));
    sm_.SetAnchorYRatio(std::clamp(rawY, 0.03, 0.85));
  }

  if (cb_.onGeometryChanged) {
    cb_.onGeometryChanged(configuredWidthDip_, configuredHeightDip_, sm_.anchorXRatio(), sm_.anchorYRatio());
  }
}

int PanelWindow::HitTestBorder(POINT screenPt) const {
  RECT rc{};
  GetWindowRect(hwnd_, &rc);
  const int grip = std::max(6, static_cast<int>(std::lround(static_cast<float>(kResizeGripDip) * currentDpiScale_)));

  const bool left = screenPt.x >= rc.left && screenPt.x < rc.left + grip;
  const bool right = screenPt.x <= rc.right && screenPt.x > rc.right - grip;
  const bool top = screenPt.y >= rc.top && screenPt.y < rc.top + grip;
  const bool bottom = screenPt.y <= rc.bottom && screenPt.y > rc.bottom - grip;

  if (top && left) return HTTOPLEFT;
  if (top && right) return HTTOPRIGHT;
  if (bottom && left) return HTBOTTOMLEFT;
  if (bottom && right) return HTBOTTOMRIGHT;
  if (left) return HTLEFT;
  if (right) return HTRIGHT;
  if (top) return HTTOP;
  if (bottom) return HTBOTTOM;
  return HTCLIENT;
}

LRESULT CALLBACK PanelWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  PanelWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    self = static_cast<PanelWindow*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<PanelWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) return self->HandleMessage(msg, wParam, lParam);
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PanelWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
  switch (msg) {
    case WM_NCCALCSIZE:
      // Remove standard WS_THICKFRAME non-client inset so window looks borderless while keeping resize hooks.
      if (wParam == TRUE) return 0;
      break;

    case WM_NCHITTEST: {
      if (animState_ != AnimState::None) return HTCLIENT;
      POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      int hit = HitTestBorder(pt);
      if (hit != HTCLIENT) return hit;
      return HTCLIENT;
    }

    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
      mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(360.0f * currentDpiScale_));
      mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(340.0f * currentDpiScale_));
      return 0;
    }

    case WM_ENTERSIZEMOVE:
      userModifyingGeometry_ = true;
      return 0;

    case WM_EXITSIZEMOVE:
      userModifyingGeometry_ = false;
      CommitCurrentGeometry();
      return 0;

    case WM_SIZE:
      ResizeWebView();
      return 0;

    case WM_ERASEBKGND: {
      if (acrylicBackdrop_) {
        return 1;
      }
      HDC hdc = reinterpret_cast<HDC>(wParam);
      if (hdc && solidBgBrush_) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        FillRect(hdc, &rc, solidBgBrush_);
      }
      return 1;
    }

    case WM_DPICHANGED: {
      const UINT newDpi = HIWORD(wParam);
      if (newDpi >= 72) {
        currentDpiScale_ = static_cast<float>(newDpi) / 96.0f;
      }
      if (!userModifyingGeometry_ && animState_ == AnimState::None) {
        auto* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
          SetWindowPos(
              hwnd_, nullptr,
              suggested->left, suggested->top,
              suggested->right - suggested->left, suggested->bottom - suggested->top,
              SWP_NOZORDER | SWP_NOACTIVATE);
          ResizeWebView();
        }
      }
      return 0;
    }

    case WM_ACTIVATE:
      if (LOWORD(wParam) == WA_INACTIVE && !userModifyingGeometry_ && !captureInProgress_ &&
          !uiOverlayOpen_ && animState_ == AnimState::None) {
        // Ignore activation transfers to sibling Agy Island panels or capsules so multiple
        // independent chat windows stay open side-by-side when clicking between them.
        HWND nextWin = reinterpret_cast<HWND>(lParam);
        if (!nextWin) nextWin = GetForegroundWindow();
        DWORD nextPid = 0;
        if (nextWin) GetWindowThreadProcessId(nextWin, &nextPid);
        if (nextPid != GetCurrentProcessId()) {
          if (cb_.onCollapseRequested) cb_.onCollapseRequested(CollapseReason::FocusLost);
        }
      }
      return 0;

    case WM_KEYDOWN:
      if (wParam == VK_ESCAPE) {
        if (uiOverlayOpen_) {
          if (webview_) {
            webview_->PostWebMessageAsJson(L"{\"type\":\"close_overlay\"}");
          }
        } else if (cb_.onCollapseRequested) {
          cb_.onCollapseRequested(CollapseReason::Escape);
        }
        return 0;
      }
      break;

    case WM_SETTINGCHANGE:
      if (theme_ == ThemeId::Auto) {
        ApplyDwmBackdropAndTheme();
      }
      return 0;

    case WM_APP_ANIM_TICK:
      FrameConductor::Instance().NotifyTickConsumed(hwnd_, WM_APP_ANIM_TICK);
      StepAnimation();
      return 0;

    case WM_TIMER:
      if (wParam == kSuspendTimerId) {
        KillTimer(hwnd_, kSuspendTimerId);
        SuspendWebViewIfIdle();
        return 0;
      }
      break;
  }
  return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace agy
