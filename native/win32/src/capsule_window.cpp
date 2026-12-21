#include "capsule_window.h"

#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

#include "dwrite_utils.h"

namespace agy {
namespace {

constexpr wchar_t kCapsuleClass[] = L"AgyIslandCapsuleWindow";
constexpr UINT_PTR kPeekCollapseTimerId = 102;
constexpr UINT_PTR kTaskbarZFixTimerId = 104;
constexpr UINT_PTR kLocDebounceTimerId = 105;
constexpr UINT WM_APP_FULLSCREEN_SYNC = WM_APP + 41;
constexpr UINT WM_APP_APPBAR_NOTIFY = WM_APP + 42;
constexpr UINT WM_APP_CAPSULE_TICK = WM_APP + 43;
constexpr UINT WM_APP_LOC_DEBOUNCE = WM_APP + 44;
constexpr float kPhaseColorTransitionMs = 220.0f;
constexpr UINT kPeekCollapseDelayMs = 320;  // hysteresis debounce before collapsing back to slim bar / orb
constexpr float kTaskbarInlineMinFreeDip = 360.0f;

float SmoothStep(float edge0, float edge1, float x) {
  if (edge1 <= edge0) return (x >= edge1) ? 1.0f : 0.0f;
  const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
constexpr int kMenuExpand = 1001;
constexpr int kMenuFocusHost = 1002;
constexpr int kMenuSettings = 1003;
constexpr int kMenuDockTop = 1004;
constexpr int kMenuDockLeft = 1007;
constexpr int kMenuDockRight = 1008;
constexpr int kMenuDockTaskbarLeft = 1009;
constexpr int kMenuDockTaskbarRight = 1010;
constexpr int kMenuTogglePeek = 1006;
constexpr int kMenuQuit = 1005;
constexpr int kMenuTogglePinSat = 1011;
constexpr int kMenuCloseSat = 1012;
constexpr int kMenuResetQueue = 1013;
constexpr int kMenuNewCapsule = 1014;

// Side vertical indicator / capsule shared geometry so expanded vertical capsule strictly covers indicator.
constexpr float kSideStripWidthDip = 22.0f;
constexpr float kSideIndicatorHeightDip = 136.0f;
constexpr float kSideCapsuleWidthDip = 38.0f;
constexpr float kSideCapsuleHeightDip = 156.0f;
constexpr float kTopBridgeDip = 6.0f;
constexpr float kSideBridgeDip = 6.0f;
constexpr float kTaskbarOrbDip = 36.0f;
constexpr float kPi = 3.14159265358979323846f;

CapsuleWindow* gActiveCapsule = nullptr;

std::wstring VerticalBadgeChars(const std::wstring& phase, const std::wstring& fallbackLabel) {
  if (phase == L"thinking") return L"思考中";
  if (phase == L"running_tool") return L"执行中";
  if (phase == L"waiting_approval") return L"待确认";
  if (phase == L"replied") return L"已回复";
  if (phase == L"idle") return L"空闲";
  return fallbackLabel.size() > 3 ? fallbackLabel.substr(0, 3) : fallbackLabel;
}

std::wstring BuildDisplaySignature(
    const CapsuleDisplayState& d,
    DockEdge edge,
    TaskbarDock tbDock,
    ThemeId effTheme,
    bool indicator,
    bool inlineSummary,
    bool hovered,
    float dpiScale,
    int winW,
    int winH) {
  std::wstring sig;
  sig.reserve(220);
  sig += d.phase;
  sig.push_back(L'|');
  sig += d.phaseLabel;
  sig.push_back(L'|');
  sig += inlineSummary ? d.card.summary : d.convTitle;
  sig.push_back(L'|');
  sig += std::to_wstring(d.stepDone);
  sig.push_back(L'/');
  sig += std::to_wstring(d.stepTotal);
  sig.push_back(L'|');
  sig += std::to_wstring(static_cast<int>(edge));
  sig.push_back(L':');
  sig += std::to_wstring(static_cast<int>(tbDock));
  sig.push_back(L':');
  sig += std::to_wstring(static_cast<int>(effTheme));
  sig.push_back(L'|');
  sig += indicator ? L"I1" : L"I0";
  sig += inlineSummary ? L"S1" : L"S0";
  sig += hovered ? L"H1" : L"H0";
  sig.push_back(L'|');
  sig += std::to_wstring(winW) + L"x" + std::to_wstring(winH);
  sig.push_back(L'|');
  sig += std::to_wstring(static_cast<int>(std::lround(dpiScale * 100.0f)));
  return sig;
}

}  // namespace

CapsuleWindow::CapsuleWindow(IslandStateMachine& sm, Callbacks cb, bool isPrimary)
    : sm_(sm), cb_(std::move(cb)), isPrimary_(isPrimary) {}

CapsuleWindow::~CapsuleWindow() {
  if (gActiveCapsule == this) gActiveCapsule = nullptr;
  if (showHideEventHook_) {
    UnhookWinEvent(showHideEventHook_);
    showHideEventHook_ = nullptr;
  }
  if (locEventHook_) {
    UnhookWinEvent(locEventHook_);
    locEventHook_ = nullptr;
  }
  if (fgEventHook_) {
    UnhookWinEvent(fgEventHook_);
    fgEventHook_ = nullptr;
  }
  if (isPrimary_) {
    UnregisterAppBarNotification();
  }
  if (hwnd_ && conductorSubscribed_) {
    FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_CAPSULE_TICK);
    conductorSubscribed_ = false;
  }
  cardPopup_.reset();
  if (hwnd_) {
    KillTimer(hwnd_, kPeekCollapseTimerId);
    KillTimer(hwnd_, kTaskbarZFixTimerId);
    KillTimer(hwnd_, kLocDebounceTimerId);
    StopMorphAnimation();
    if (IsWindow(hwnd_)) {
      DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
  }
  ReleaseDibBuffer();
  ReleaseBrushes();
  if (stepArcGeo_) stepArcGeo_->Release();
  if (spinArcGeo_) spinArcGeo_->Release();
  if (arcStrokeStyle_) arcStrokeStyle_->Release();
  if (fmtBadge_) fmtBadge_->Release();
  if (fmtTitle_) fmtTitle_->Release();
  if (dwriteFactory_) dwriteFactory_->Release();
  if (dcTarget_) dcTarget_->Release();
  if (d2dFactory_) d2dFactory_->Release();
}

void CALLBACK CapsuleWindow::WinEventProc(
    HWINEVENTHOOK,
    DWORD event,
    HWND hwnd,
    LONG idObject,
    LONG idChild,
    DWORD,
    DWORD) {
  CapsuleWindow* self = gActiveCapsule;
  if (!self || !self->hwnd_) return;

  if (event != EVENT_SYSTEM_FOREGROUND) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) {
      return;
    }
    const HWND tbHwnd = self->lastTaskbarSlot_.taskbarHwnd;
    if (hwnd != tbHwnd && hwnd != GetForegroundWindow()) {
      return;
    }
  }

  if (event == EVENT_OBJECT_LOCATIONCHANGE) {
    if (!self->locDebouncePosted_) {
      self->locDebouncePosted_ = true;
      PostMessageW(self->hwnd_, WM_APP_LOC_DEBOUNCE, 0, 0);
    }
    return;
  }

  if (!self->syncPosted_) {
    self->syncPosted_ = true;
    PostMessageW(self->hwnd_, WM_APP_FULLSCREEN_SYNC, (event == EVENT_SYSTEM_FOREGROUND) ? 1 : 0, 0);
  }
}

void CapsuleWindow::RegisterAppBarNotification() {
  if (!hwnd_) return;
  if (appBarRegistered_) {
    UnregisterAppBarNotification();
  }
  // Register only for ABN_FULLSCREENAPP notifications; never call ABM_SETPOS so 0px desktop space is reserved.
  APPBARDATA abd{};
  abd.cbSize = sizeof(abd);
  abd.hWnd = hwnd_;
  abd.uCallbackMessage = WM_APP_APPBAR_NOTIFY;
  appBarRegistered_ = (SHAppBarMessage(ABM_NEW, &abd) != FALSE);
}

void CapsuleWindow::UnregisterAppBarNotification() {
  if (!appBarRegistered_ || !hwnd_) return;
  APPBARDATA abd{};
  abd.cbSize = sizeof(abd);
  abd.hWnd = hwnd_;
  SHAppBarMessage(ABM_REMOVE, &abd);
  appBarRegistered_ = false;
}

bool CapsuleWindow::Create(HINSTANCE hInst) {
  hInst_ = hInst;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = CapsuleWindow::WndProc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kCapsuleClass;
  RegisterClassExW(&wc);

  taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

  // Critical rule: WS_EX_NOACTIVATE keeps focus in user's foreground app during status updates & card clicks.
  hwnd_ = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
      kCapsuleClass,
      L"Agy Island",
      WS_POPUP,
      0, 0, 240, 36,
      nullptr,
      nullptr,
      hInst,
      this);
  if (!hwnd_) return false;

  EnsureD2D();
  if (isPrimary_) {
    gActiveCapsule = this;
    RegisterAppBarNotification();

    fgEventHook_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        CapsuleWindow::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    locEventHook_ = SetWinEventHook(
        EVENT_OBJECT_LOCATIONCHANGE,
        EVENT_OBJECT_LOCATIONCHANGE,
        nullptr,
        CapsuleWindow::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    showHideEventHook_ = SetWinEventHook(
        EVENT_OBJECT_SHOW,
        EVENT_OBJECT_HIDE,
        nullptr,
        CapsuleWindow::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  }

  Reposition(followActiveMonitor_);
  hiddenByFullscreen_ = ComputeFullscreenHidden();
  const bool initialShow = !hiddenByPanel_ && !hiddenByFullscreen_ && !hiddenByTaskbar_;
  ShowWindow(hwnd_, initialShow ? SW_SHOWNOACTIVATE : SW_HIDE);
  lastShown_ = initialShow;
  if (initialShow) {
    RenderLayered();
    EnsureAboveTaskbar();
  }
  return true;
}

void CapsuleWindow::ReleaseBrushes() {
  if (dynamicBrush_) { dynamicBrush_->Release(); dynamicBrush_ = nullptr; }
  if (bgBrush_) { bgBrush_->Release(); bgBrush_ = nullptr; }
}

void CapsuleWindow::ReleaseDibBuffer() {
  if (memDc_) {
    if (oldBmp_) {
      SelectObject(memDc_, oldBmp_);
      oldBmp_ = nullptr;
    }
    DeleteDC(memDc_);
    memDc_ = nullptr;
  }
  if (dib_) {
    DeleteObject(dib_);
    dib_ = nullptr;
  }
  dibW_ = 0;
  dibH_ = 0;
}

void CapsuleWindow::SetVisualStyle(
    ThemeId theme,
    MotionTier motionTier,
    int animFps,
    const ThemeOverrides& overrides) {
  const bool themeChanged = (theme_ != theme || themeOverrides_ != overrides);
  theme_ = theme;
  themeOverrides_ = overrides;
  motionTier_ = motionTier;
  animFps_ = std::clamp(animFps, 30, 120);
  if (cardPopup_) {
    cardPopup_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
  }
  if (themeChanged) {
    const OpticalThemePalette pal =
        GetOpticalPalette(ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme()), themeOverrides_);
    phaseClrFrom_ = TargetPhaseColor(pal);
    phaseClrTarget_ = phaseClrFrom_;
    phaseClrInit_ = true;
    phaseClrAnim_ = false;
    lastRenderSig_.clear();
    if (hwnd_ && lastShown_) {
      RenderLayered();
    }
    SyncCardPopup();
  }
  SyncAnimPacer();
}

void CapsuleWindow::EnsureDibBuffer(int w, int h) {
  // Grow-only capacity buffer eliminates per-frame CreateDIBSection reallocations during morphs.
  if (memDc_ && dib_ && dibW_ >= w && dibH_ >= h) return;
  const int capW = std::max(w, std::max(dibW_, static_cast<int>(std::lround(460.0f * dpiScale_))));
  const int capH = std::max(h, std::max(dibH_, static_cast<int>(std::lround(170.0f * dpiScale_))));
  ReleaseDibBuffer();

  HDC screenDc = GetDC(nullptr);
  if (!screenDc) return;
  memDc_ = CreateCompatibleDC(screenDc);
  if (memDc_) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = capW;
    bmi.bmiHeader.biHeight = -capH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    dib_ = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib_) {
      oldBmp_ = SelectObject(memDc_, dib_);
      dibW_ = capW;
      dibH_ = capH;
    } else {
      DeleteDC(memDc_);
      memDc_ = nullptr;
    }
  }
  ReleaseDC(nullptr, screenDc);
}

void CapsuleWindow::EnsureD2D() {
  if (!d2dFactory_) {
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_);
  }
  if (d2dFactory_ && !arcStrokeStyle_) {
    D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND);
    d2dFactory_->CreateStrokeStyle(&strokeProps, nullptr, 0, &arcStrokeStyle_);
  }
  if (!dcTarget_ && d2dFactory_) {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (SUCCEEDED(d2dFactory_->CreateDCRenderTarget(&props, &dcTarget_)) && dcTarget_) {
      dcTarget_->CreateSolidColorBrush(D2D1::ColorF(0x0B0D10, 0.99f), &bgBrush_);
      dcTarget_->CreateSolidColorBrush(D2D1::ColorF(0x38BDF8, 1.0f), &dynamicBrush_);
    }
  }
  if (!dwriteFactory_) {
    DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&dwriteFactory_));
  }
  if (dwriteFactory_ && !fmtTitle_) {
    CreateUiTextFormat(dwriteFactory_, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, &fmtTitle_);
    if (fmtTitle_) {
      fmtTitle_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      fmtTitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      IDWriteInlineObject* ellipsis = nullptr;
      if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fmtTitle_, &ellipsis))) {
        fmtTitle_->SetTrimming(&trim, ellipsis);
        ellipsis->Release();
      }
    }

    CreateUiTextFormat(dwriteFactory_, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtBadge_);
    if (fmtBadge_) {
      fmtBadge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      fmtBadge_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
  }
}

bool CapsuleWindow::IsTopDocked() const {
  return !sm_.isTaskbarDocked() && sm_.dockEdge() == DockEdge::Top;
}

bool CapsuleWindow::IsSideDocked() const {
  if (sm_.isTaskbarDocked()) return false;
  const DockEdge edge = sm_.dockEdge();
  return edge == DockEdge::Left || edge == DockEdge::Right;
}

bool CapsuleWindow::IsTaskbarDocked() const {
  return sm_.isTaskbarDocked();
}

float CapsuleWindow::CurrentTaskbarFreeWidthDip() const {
  if (!lastTaskbarSlot_.valid || dpiScale_ <= 0.0f) return 0.0f;
  return static_cast<float>(lastTaskbarSlot_.freeRect.right - lastTaskbarSlot_.freeRect.left) / dpiScale_;
}

bool CapsuleWindow::IsTurnCompleteSuppressed() const {
  return display_.card.active &&
         display_.card.type == L"turn_complete" &&
         !suppressedCardId_.empty() &&
         suppressedCardId_ == display_.card.cardId;
}

bool CapsuleWindow::IsInlineSummaryActive() const {
  return IsTaskbarDocked() &&
         display_.card.active &&
         display_.card.type == L"turn_complete" &&
         !IsTurnCompleteSuppressed() &&
         !display_.card.summary.empty() &&
         lastTaskbarSlot_.valid &&
         CurrentTaskbarFreeWidthDip() >= kTaskbarInlineMinFreeDip;
}

bool CapsuleWindow::ShouldShowCardPopup() const {
  if (!display_.card.active) return false;
  if (IsTurnCompleteSuppressed()) return false;
  if (IsInlineSummaryActive()) return false;
  return true;
}

bool CapsuleWindow::IsIndicatorMode() const {
  if (IsInlineSummaryActive() || draggingActive_) {
    return false;
  }
  if (IsTaskbarDocked()) {
    // Taskbar defaults to full horizontal capsule; switches to breathing orb when Peek is on or space is tight.
    // Note: Win32 TrackPopupMenu internally calls SetCapture(hwnd_), so we MUST check draggingActive_
    // (not raw GetCapture() == hwnd_) and preserve orb mode during inContextMenu_ and multi-orb hover.
    const bool wantOrb = autoPeek_ || taskbarSpaceTight_;
    if (queuePeerCount_ > 1 || inContextMenu_) {
      return wantOrb;
    }
    return !hoveredCapsule_ && wantOrb;
  }
  if (inContextMenu_ || hoveredCapsule_) {
    return false;
  }
  if (autoPeek_ && (IsTopDocked() || IsSideDocked())) {
    return true;
  }
  return false;
}

void CapsuleWindow::EnsureMouseTracking() {
  if (!hwnd_) return;
  TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
  if (TrackMouseEvent(&tme)) {
    trackingMouseLeave_ = true;
  }
}

D2D1_COLOR_F CapsuleWindow::TargetPhaseColor(const OpticalThemePalette& pal) const {
  if (IsInlineSummaryActive() || display_.phase == L"replied") return D2D1::ColorF(pal.okRgb, 1.0f);
  if (display_.phase == L"thinking") return D2D1::ColorF(pal.thinkingRgb, 1.0f);
  if (display_.phase == L"running_tool") return D2D1::ColorF(pal.toolRgb, 1.0f);
  if (display_.phase == L"waiting_approval") return D2D1::ColorF(pal.warnRgb, 1.0f);
  return D2D1::ColorF(pal.idleRgb, 1.0f);
}

D2D1_COLOR_F CapsuleWindow::CurrentPhaseColor(const OpticalThemePalette& pal) const {
  const D2D1_COLOR_F target = TargetPhaseColor(pal);
  if (!phaseClrInit_ || !phaseClrAnim_ || motionTier_ == MotionTier::Off) {
    return target;
  }
  const float elapsed = static_cast<float>(AnimPacer::ElapsedMsSince(phaseClrStartQpc_));
  const float t = std::clamp(elapsed / kPhaseColorTransitionMs, 0.0f, 1.0f);
  const float ease = 1.0f - (1.0f - t) * (1.0f - t);
  return LerpColorF(phaseClrFrom_, phaseClrTarget_, ease);
}

void CapsuleWindow::UpdatePhaseColorTransition(const OpticalThemePalette& pal) {
  const D2D1_COLOR_F next = TargetPhaseColor(pal);
  if (!phaseClrInit_) {
    phaseClrInit_ = true;
    phaseClrFrom_ = next;
    phaseClrTarget_ = next;
    phaseClrAnim_ = false;
    return;
  }
  const bool diff =
      std::fabs(next.r - phaseClrTarget_.r) > 0.01f ||
      std::fabs(next.g - phaseClrTarget_.g) > 0.01f ||
      std::fabs(next.b - phaseClrTarget_.b) > 0.01f;
  if (diff) {
    phaseClrFrom_ = CurrentPhaseColor(pal);
    phaseClrTarget_ = next;
    if (motionTier_ == MotionTier::Off) {
      phaseClrFrom_ = next;
      phaseClrAnim_ = false;
    } else {
      phaseClrStartQpc_ = AnimPacer::NowQpc();
      phaseClrAnim_ = true;
    }
  }
}

bool CapsuleWindow::NeedsPulseAnimation() const {
  if (hiddenByPanel_ || hiddenByFullscreen_ || hiddenByTaskbar_ || !lastShown_) return false;
  if (motionTier_ == MotionTier::Off) return false;
  return display_.phase == L"thinking" || display_.phase == L"running_tool";
}

void CapsuleWindow::SyncAnimPacer() {
  if (!hwnd_) return;
  const bool pulsing = NeedsPulseAnimation();
  const float targetStepRatio = (display_.stepTotal > 0)
      ? std::clamp((static_cast<float>(display_.stepDone) + 0.35f) / static_cast<float>(display_.stepTotal), 0.14f, 0.999f)
      : 0.0f;
  const bool stepSmoothing = pulsing && display_.stepTotal > 0 && std::fabs(targetStepRatio - smoothStepRatio_) > 0.002f;
  const bool orbSpinning = pulsing && IsTaskbarDocked() && IsIndicatorMode();
  const bool needHighFps = (morphActive_ || phaseClrAnim_ || stepSmoothing || orbSpinning) && lastShown_ && !hiddenByPanel_;

  if (needHighFps) {
    if (!conductorSubscribed_) lastTickQpc_ = AnimPacer::NowQpc();
    FrameConductor::Instance().Subscribe(hwnd_, WM_APP_CAPSULE_TICK, animFps_, FrameRateMode::HighFps);
    conductorSubscribed_ = true;
  } else if (pulsing) {
    if (!conductorSubscribed_) lastTickQpc_ = AnimPacer::NowQpc();
    FrameConductor::Instance().Subscribe(hwnd_, WM_APP_CAPSULE_TICK, std::min(animFps_, 30), FrameRateMode::Pulse30Fps);
    conductorSubscribed_ = true;
  } else if (conductorSubscribed_) {
    FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_CAPSULE_TICK);
    conductorSubscribed_ = false;
  }
}

void CapsuleWindow::SetSatelliteMeta(bool isPinned, bool hasCustomDock, int orbitCount) {
  const int safeOrbit = std::clamp(orbitCount, 0, 4);
  const bool visualChanged = (isPinnedSatellite_ != isPinned) || (orbitCount_ != safeOrbit);
  isPinnedSatellite_ = isPinned;
  hasCustomDock_ = hasCustomDock;
  orbitCount_ = safeOrbit;
  if (visualChanged && hwnd_ && lastShown_) {
    lastRenderSig_.clear();
    RenderLayered();
  }
}

void CapsuleWindow::SetQueueLayout(int offsetX, int offsetY, int peerCount) {
  if (IsDragging()) {
    return;
  }
  const int safePeers = std::max(1, peerCount);
  if (queueOffsetX_ == offsetX && queueOffsetY_ == offsetY && queuePeerCount_ == safePeers) {
    return;
  }
  const bool peerChanged = (queuePeerCount_ != safePeers);
  queueOffsetX_ = offsetX;
  queueOffsetY_ = offsetY;
  queuePeerCount_ = safePeers;
  if (hwnd_) {
    Reposition(followActiveMonitor_);
    if (peerChanged && lastShown_ && !morphActive_) {
      lastRenderSig_.clear();
      RenderLayered();
    }
  }
}

void CapsuleWindow::SetExternalFullscreenHidden(bool hidden) {
  externalFullscreenHidden_ = hidden;
  if (!isPrimary_ && hwnd_) {
    SyncFullscreenAndTaskbarFast(false);
  }
}

void CapsuleWindow::SetActiveExpanded(bool active) {
  if (activeExpanded_ == active) return;
  activeExpanded_ = active;
  if (hwnd_ && lastShown_ && !morphActive_) {
    lastRenderSig_.clear();
    RenderLayered();
  }
}

void CapsuleWindow::EnsureTaskbarZOrderNow() {
  if (IsTaskbarDocked() && hwnd_ && lastShown_ && !hiddenByPanel_ && !hiddenByFullscreen_ && !hiddenByTaskbar_) {
    EnsureAboveTaskbar();
  }
}

void CapsuleWindow::GetDesiredSizePx(int& outW, int& outH, int peerCountOverride) const {
  ComputeWindowSize(outW, outH, peerCountOverride);
}

bool CapsuleWindow::IsDragging() const {
  return draggingActive_ || (hwnd_ != nullptr && GetCapture() == hwnd_ && sm_.isDragging());
}

void CapsuleWindow::LockDockLocally(uint64_t durationMs) {
  dockLockUntilMs_ = GetTickCount64() + durationMs;
}

bool CapsuleWindow::IsDockLockedLocally() const {
  if (IsDragging() || (!inContextMenu_ && hwnd_ != nullptr && GetCapture() == hwnd_)) {
    return true;
  }
  return dockLockUntilMs_ != 0 && GetTickCount64() < dockLockUntilMs_;
}

bool CapsuleWindow::ComputeFullscreenHidden() const {
  const bool isUrgent = display_.card.active &&
      (display_.card.type == L"tool_approval" || display_.card.type == L"host_attention");
  if (!fullscreenAutoHide_ || isUrgent) {
    return false;
  }
  if (!isPrimary_) return externalFullscreenHidden_;

  HMONITOR targetMon = nullptr;
  if (IsTaskbarDocked() && lastTaskbarSlot_.taskbarHwnd && IsWindow(lastTaskbarSlot_.taskbarHwnd)) {
    targetMon = MonitorFromWindow(lastTaskbarSlot_.taskbarHwnd, MONITOR_DEFAULTTONEAREST);
  } else if (hwnd_ && IsWindow(hwnd_)) {
    targetMon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  }

  if (IsFullscreenOnMonitor(targetMon, hwnd_, peerPanelHwnd_)) {
    return true;
  }
  if (shellFullscreenHint_) {
    if (GetSystemMetrics(SM_CMONITORS) <= 1 || !targetMon) {
      return true;
    }
    HWND fg = GetForegroundWindow();
    if (!fg || MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST) == targetMon) {
      return true;
    }
  }
  return false;
}

void CapsuleWindow::SyncFullscreenAndTaskbarFast(bool allowZFix) {
  if (!hwnd_) return;

  const bool isUrgent = display_.card.active &&
      (display_.card.type == L"tool_approval" || display_.card.type == L"host_attention");
  const bool prevFs = hiddenByFullscreen_;
  hiddenByFullscreen_ = ComputeFullscreenHidden();
  if (isPrimary_ && prevFs != hiddenByFullscreen_ && cb_.onFullscreenStateChanged) {
    cb_.onFullscreenStateChanged(hiddenByFullscreen_);
  }

  bool needReposition = false;
  if (IsTaskbarDocked() && lastTaskbarSlot_.taskbarHwnd) {
    const bool tbNowVisible = IsTaskbarCurrentlyVisibleOnScreen(lastTaskbarSlot_.taskbarHwnd);
    if (!tbNowVisible) {
      hiddenByTaskbar_ = true;
    } else if (hiddenByTaskbar_) {
      // Taskbar just slid back into view (e.g. auto-hide taskbar or fullscreen exit).
      needReposition = true;
    }
  }

  bool shouldShow = !hiddenByPanel_ && !hiddenByFullscreen_ && (!hiddenByTaskbar_ || isUrgent);
  if (shouldShow && (needReposition || !hasRenderedOnce_)) {
    Reposition(followActiveMonitor_);
    shouldShow = !hiddenByPanel_ && !hiddenByFullscreen_ && (!hiddenByTaskbar_ || isUrgent);
  }

  if (shouldShow != lastShown_) {
    ShowWindow(hwnd_, shouldShow ? SW_SHOWNOACTIVATE : SW_HIDE);
    lastShown_ = shouldShow;
    if (shouldShow) {
      RenderLayered();
      EnsureAboveTaskbar();
    } else {
      KillTimer(hwnd_, kTaskbarZFixTimerId);
      StopMorphAnimation();
    }
    SyncCardPopup();
    SyncAnimPacer();
    return;
  }

  if (shouldShow && allowZFix && IsTaskbarDocked()) {
    EnsureAboveTaskbar();
  }
  SyncCardPopup();
  SyncAnimPacer();
}

void CapsuleWindow::SyncCardPopup() {
  const bool isUrgent = display_.card.active &&
      (display_.card.type == L"tool_approval" || display_.card.type == L"host_attention");
  if (hiddenByPanel_ || (hiddenByFullscreen_ && !isUrgent) || (!lastShown_ && !isUrgent)) {
    if (cardPopup_) cardPopup_->HideImmediate();
    return;
  }

  if (!ShouldShowCardPopup()) {
    if (cardPopup_) cardPopup_->HideAnimated();
    return;
  }

  // Lazy-instantiate CardPopupWindow on demand for both primary and satellite capsules.
  if (!cardPopup_) {
    if (!hInst_) return;
    cardPopup_ = std::make_unique<CardPopupWindow>(CardPopupWindow::Callbacks{
        .onCardAction = [this](const std::wstring& cardId, const std::wstring& actionId) {
          if (cb_.onCardAction) cb_.onCardAction(cardId, actionId);
        },
        .onBodyClick = [this](const std::wstring& cardId) {
          if (display_.card.type == L"turn_complete") {
            suppressedCardId_ = cardId;
            if (cb_.onCardAction) cb_.onCardAction(cardId, L"dismiss");
            if (cb_.onExpandRequested) cb_.onExpandRequested();
            return;
          }
          if (cb_.onCardAction) cb_.onCardAction(cardId, L"open_panel");
        },
    });
    if (!cardPopup_->Create(hInst_)) {
      cardPopup_.reset();
      return;
    }
    cardPopup_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
  }

  const RECT anchor = morphActive_ ? morphSpring_.TargetRect() : lastWinRect_;
  RECT workArea{};
  HMONITOR mon = nullptr;
  if (IsTaskbarDocked() && lastTaskbarSlot_.taskbarHwnd && IsWindow(lastTaskbarSlot_.taskbarHwnd)) {
    mon = MonitorFromWindow(lastTaskbarSlot_.taskbarHwnd, MONITOR_DEFAULTTONEAREST);
  } else if (hwnd_) {
    mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  }
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (mon && GetMonitorInfoW(mon, &mi)) {
    workArea = mi.rcWork;
  } else {
    workArea = GetTargetMonitor(followActiveMonitor_).workArea;
  }

  cardPopup_->ShowOrUpdate(
      display_.card,
      anchor,
      workArea,
      sm_.dockEdge(),
      sm_.taskbarDock(),
      lastTaskbarSlot_.taskbarHwnd,
      dpiScale_);
}

void CapsuleWindow::StopMorphAnimation() {
  morphActive_ = false;
  morphSpring_.Snap(lastWinRect_);
  SyncAnimPacer();
}

void CapsuleWindow::StartOrSnapRect(const RECT& nextRect, bool allowMorph) {
  const RECT curTarget = morphSpring_.TargetRect();
  if (morphActive_ && EqualRect(&nextRect, &curTarget)) {
    return;
  }
  if (!morphActive_ && hasRenderedOnce_ && EqualRect(&nextRect, &lastWinRect_)) {
    return;
  }

  const int curW = lastWinRect_.right - lastWinRect_.left;
  const int curH = lastWinRect_.bottom - lastWinRect_.top;
  const int nextW = nextRect.right - nextRect.left;
  const int nextH = nextRect.bottom - nextRect.top;
  const bool sameZone =
      hasRenderedOnce_ && lastShown_ &&
      std::abs((lastWinRect_.left + lastWinRect_.right) / 2 - (nextRect.left + nextRect.right) / 2) < 420 &&
      std::abs((lastWinRect_.top + lastWinRect_.bottom) / 2 - (nextRect.top + nextRect.bottom) / 2) < 220;
  const bool rectChanged =
      (curW != nextW || curH != nextH || lastWinRect_.left != nextRect.left || lastWinRect_.top != nextRect.top);

  if (allowMorph && motionTier_ != MotionTier::Off && sameZone && rectChanged && !IsDragging() && !inContextMenu_) {
    if (!morphActive_) {
      morphSpring_.Snap(lastWinRect_);
    }
    morphSpring_.Retarget(nextRect, motionTier_);
    if (morphSpring_.IsActive()) {
      morphActive_ = true;
      lastTickQpc_ = AnimPacer::NowQpc();
      // Pre-size grow-only DIB up front to cover overshoot peak -> 0 GDI allocations during morph!
      const int peakW = std::max(curW, nextW) + 16;
      const int peakH = std::max(curH, nextH) + 8;
      EnsureDibBuffer(peakW, peakH);
      SyncAnimPacer();
      TickFrame();
      return;
    }
  }

  morphActive_ = false;
  lastWinRect_ = nextRect;
  morphSpring_.Snap(nextRect);
  if (IsTaskbarDocked()) {
    SetWindowPos(
        hwnd_, nullptr, nextRect.left, nextRect.top, nextW, nextH,
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    EnsureAboveTaskbar();
  } else {
    SetWindowPos(
        hwnd_, HWND_TOPMOST, nextRect.left, nextRect.top, nextW, nextH,
        SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  }
  SyncAnimPacer();
}

void CapsuleWindow::TickFrame() {
  if (!hwnd_ || !lastShown_ || hiddenByPanel_) {
    morphActive_ = false;
    phaseClrAnim_ = false;
    if (hwnd_ && conductorSubscribed_) {
      FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_CAPSULE_TICK);
      conductorSubscribed_ = false;
    }
    return;
  }

  const uint64_t nowQpc = AnimPacer::NowQpc();
  const float dtSec = (lastTickQpc_ > 0 && nowQpc >= lastTickQpc_)
      ? std::clamp(static_cast<float>(AnimPacer::ElapsedMsSince(lastTickQpc_)) * 0.001f, 0.001f, 0.05f)
      : (1.0f / static_cast<float>(std::max(30, animFps_)));
  lastTickQpc_ = nowQpc;
  const float dtMs = dtSec * 1000.0f;

  const int prevW = lastWinRect_.right - lastWinRect_.left;
  const int prevH = lastWinRect_.bottom - lastWinRect_.top;
  bool morphFinished = false;
  if (morphActive_) {
    const SpringParams sp = GetSpringPreset("snappy");
    const bool stillMoving = morphSpring_.Step(dtSec, sp, motionTier_);
    if (!stillMoving) {
      lastWinRect_ = morphSpring_.TargetRect();
      morphActive_ = false;
      morphFinished = true;
    } else {
      RECT cur = morphSpring_.CurrentRect();
      // Guard minimum positive dimensions and taskbar bounds during slight spring overshoot.
      if (cur.right <= cur.left + 8) cur.right = cur.left + 8;
      if (cur.bottom <= cur.top + 8) cur.bottom = cur.top + 8;
      if (IsTaskbarDocked() && lastTaskbarSlot_.valid) {
        const RECT& tb = lastTaskbarSlot_.taskbarRect;
        cur.left = std::max(cur.left, tb.left + 2);
        cur.right = std::min(cur.right, tb.right - 2);
      }
      lastWinRect_ = cur;
    }
  }

  if (phaseClrAnim_) {
    const float elapsed = static_cast<float>(AnimPacer::ElapsedMsSince(phaseClrStartQpc_));
    if (elapsed >= kPhaseColorTransitionMs) {
      phaseClrFrom_ = phaseClrTarget_;
      phaseClrAnim_ = false;
    }
  }

  // Smooth exponential catch-up for step progress ring & bars.
  bool stepAnimating = false;
  if (display_.stepTotal > 0) {
    const float targetRatio = std::clamp(
        (static_cast<float>(display_.stepDone) + 0.35f) / static_cast<float>(display_.stepTotal),
        0.14f, 0.999f);
    if (motionTier_ == MotionTier::Off) {
      smoothStepRatio_ = targetRatio;
    } else {
      smoothStepRatio_ += (targetRatio - smoothStepRatio_) * std::min(1.0f, dtMs / 65.0f);
      if (std::fabs(targetRatio - smoothStepRatio_) <= 0.002f) {
        smoothStepRatio_ = targetRatio;
      } else {
        stepAnimating = true;
      }
    }
  } else {
    smoothStepRatio_ = 0.0f;
  }

  const int newW = lastWinRect_.right - lastWinRect_.left;
  const int newH = lastWinRect_.bottom - lastWinRect_.top;
  const bool sizeChanged = (newW != prevW || newH != prevH);

  // Pure-translation fast path: skip Direct2D redraw when size & visual state are unchanged.
  if (hasRenderedOnce_ && !sizeChanged && !phaseClrAnim_ && !NeedsPulseAnimation() && !stepAnimating && !morphFinished) {
    POINT dstPt{lastWinRect_.left, lastWinRect_.top};
    UpdateLayeredWindow(hwnd_, nullptr, &dstPt, nullptr, nullptr, nullptr, 0, nullptr, 0);
  } else {
    RenderLayered();
  }

  if (IsTaskbarDocked()) {
    EnsureAboveTaskbar();
  }
  if (morphFinished) {
    SyncCardPopup();
  }
  SyncAnimPacer();
}

void CapsuleWindow::EnsureAboveTaskbar() {
  if (!hwnd_ || !IsTaskbarDocked() || !lastShown_ || hiddenByPanel_ || hiddenByFullscreen_ || hiddenByTaskbar_) {
    return;
  }
  if (lastTaskbarSlot_.taskbarHwnd) {
    PinWindowJustAboveTaskbar(lastTaskbarSlot_.taskbarHwnd, hwnd_);
    if (cardPopup_ && cardPopup_->isVisible()) {
      cardPopup_->EnsureZOrder(lastTaskbarSlot_.taskbarHwnd);
    }
  }
}

void CapsuleWindow::ComputeWindowSize(int& outW, int& outH, int peerCountOverride) const {
  const int effPeers = (peerCountOverride > 0) ? peerCountOverride : std::max(1, queuePeerCount_);
  if (IsTaskbarDocked()) {
    const float freeWDip = lastTaskbarSlot_.valid
        ? static_cast<float>(lastTaskbarSlot_.freeRect.right - lastTaskbarSlot_.freeRect.left) / dpiScale_
        : 240.0f;
    const float tbHDip = lastTaskbarSlot_.valid
        ? static_cast<float>(lastTaskbarSlot_.taskbarRect.bottom - lastTaskbarSlot_.taskbarRect.top) / dpiScale_
        : 48.0f;
    const float hDip = std::clamp(tbHDip - 10.0f, 28.0f, 36.0f);

    if (IsInlineSummaryActive()) {
      // Expand inline inside the taskbar blank zone without jumping out or covering app content.
      const float summaryWDip = std::clamp(freeWDip - 6.0f, 340.0f, 440.0f);
      outW = static_cast<int>(std::lround(summaryWDip * dpiScale_));
      outH = static_cast<int>(std::lround(hDip * dpiScale_));
    } else if (IsIndicatorMode()) {
      const float orbDip = std::min(kTaskbarOrbDip, std::max(28.0f, tbHDip - 8.0f));
      outW = static_cast<int>(std::lround(orbDip * dpiScale_));
      outH = static_cast<int>(std::lround(orbDip * dpiScale_));
    } else if (effPeers > 1) {
      // Divide taskbar blank zone cleanly among queued capsules with fixed hover width
      // so moving across sibling taskbar capsules never shifts neighbors out from under the cursor.
      const float gapTotal = 6.0f * static_cast<float>(effPeers - 1);
      const float perSlotDip = std::max(96.0f, (freeWDip - gapTotal) / static_cast<float>(effPeers));
      const float capWDip = std::clamp(perSlotDip, 104.0f, 188.0f);
      outW = static_cast<int>(std::lround(capWDip * dpiScale_));
      outH = static_cast<int>(std::lround(hDip * dpiScale_));
    } else {
      const float capWDip = std::clamp(freeWDip, 128.0f, 260.0f);
      outW = static_cast<int>(std::lround(capWDip * dpiScale_));
      outH = static_cast<int>(std::lround(hDip * dpiScale_));
    }
    return;
  }

  const DockEdge edge = sm_.dockEdge();
  const bool indicator = IsIndicatorMode();

  // Edge bars & capsules remain strictly intact; cards slide out independently via CardPopupWindow.
  if (edge == DockEdge::Left || edge == DockEdge::Right) {
    if (indicator) {
      outW = static_cast<int>(std::lround(kSideStripWidthDip * dpiScale_));
      const float indHDip = (effPeers > 1) ? 84.0f : kSideIndicatorHeightDip;
      outH = static_cast<int>(std::lround(indHDip * dpiScale_));
    } else {
      outW = static_cast<int>(std::lround((kSideCapsuleWidthDip + kSideBridgeDip) * dpiScale_));
      outH = static_cast<int>(std::lround(kSideCapsuleHeightDip * dpiScale_));
    }
    return;
  }

  const float bridgeTop = (edge == DockEdge::Top && !indicator) ? kTopBridgeDip : 0.0f;
  if (indicator) {
    const float indWDip = (effPeers > 1) ? 92.0f : 240.0f;
    outW = static_cast<int>(std::lround(indWDip * dpiScale_));
    outH = static_cast<int>(std::lround(22.0f * dpiScale_));
  } else {
    const float capWDip = (effPeers > 1 && !hoveredCapsule_) ? 196.0f : 300.0f;
    outW = static_cast<int>(std::lround(capWDip * dpiScale_));
    outH = static_cast<int>(std::lround((36.0f + bridgeTop) * dpiScale_));
  }
}

void CapsuleWindow::Reposition(bool followActiveMonitor) {
  followActiveMonitor_ = followActiveMonitor;
  if (!hwnd_) return;

  if (IsTaskbarDocked()) {
    const bool preferRight = (sm_.taskbarDock() == TaskbarDock::Right);
    lastTaskbarSlot_ = QueryTaskbarSlot(preferRight, followActiveMonitor_, hwnd_, peerPanelHwnd_);
    hiddenByTaskbar_ = !(lastTaskbarSlot_.valid && lastTaskbarSlot_.visible);
    if (hiddenByTaskbar_) {
      return;
    }

    dpiScale_ = lastTaskbarSlot_.dpiScale;
    const float freeWDip = static_cast<float>(lastTaskbarSlot_.freeRect.right - lastTaskbarSlot_.freeRect.left) / dpiScale_;
    taskbarSpaceTight_ = (freeWDip < 128.0f);

    int w = 0;
    int h = 0;
    ComputeWindowSize(w, h);

    const RECT& tb = lastTaskbarSlot_.taskbarRect;
    const RECT& freeR = lastTaskbarSlot_.freeRect;
    int x = (preferRight ? (freeR.right - w) : freeR.left) + queueOffsetX_;
    x = std::clamp(x, static_cast<int>(tb.left + 4), std::max(static_cast<int>(tb.left + 4), static_cast<int>(tb.right - w - 4)));
    const int y = tb.top + ((tb.bottom - tb.top) - h) / 2 + queueOffsetY_;

    RECT nextRect{x, y, x + w, y + h};
    StartOrSnapRect(nextRect, true);
    if (!morphActive_) {
      EnsureAboveTaskbar();
    }
    return;
  }

  hiddenByTaskbar_ = false;
  taskbarSpaceTight_ = false;

  MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor_);
  dpiScale_ = mon.dpiScale;

  int w = 0;
  int h = 0;
  ComputeWindowSize(w, h);

  const int monLeft = mon.monitorArea.left;
  const int monTop = mon.monitorArea.top;
  const int monWidth = mon.monitorArea.right - mon.monitorArea.left;
  const int monHeight = mon.monitorArea.bottom - mon.monitorArea.top;
  const DockEdge edge = sm_.dockEdge();

  const bool draggingNow = IsDragging();
  const int effOffX = draggingNow ? 0 : queueOffsetX_;
  const int effOffY = draggingNow ? 0 : queueOffsetY_;

  int x = 0;
  int y = 0;
  if (edge == DockEdge::Left) {
    x = monLeft;
    y = monTop + static_cast<int>(std::lround(monHeight * sm_.anchorYRatio())) - h / 2 + effOffY;
    y = std::max(static_cast<int>(mon.monitorArea.top + 16), std::min(static_cast<int>(mon.workArea.bottom - h - 16), y));
  } else if (edge == DockEdge::Right) {
    x = mon.monitorArea.right - w;
    y = monTop + static_cast<int>(std::lround(monHeight * sm_.anchorYRatio())) - h / 2 + effOffY;
    y = std::max(static_cast<int>(mon.monitorArea.top + 16), std::min(static_cast<int>(mon.workArea.bottom - h - 16), y));
  } else {
    x = monLeft + static_cast<int>(std::lround(monWidth * sm_.anchorXRatio())) - w / 2 + effOffX;
    x = std::max(static_cast<int>(mon.monitorArea.left + 8), std::min(static_cast<int>(mon.monitorArea.right - w - 8), x));
    const float topOffsetDip = (edge == DockEdge::Top) ? 0.0f : 6.0f;
    y = monTop + static_cast<int>(std::lround(topOffsetDip * dpiScale_)) +
        static_cast<int>(std::lround(monHeight * sm_.anchorYRatio()));
    const int minTop = (edge == DockEdge::Top) ? static_cast<int>(mon.monitorArea.top) : static_cast<int>(mon.monitorArea.top + 4);
    y = std::max(minTop, std::min(static_cast<int>(mon.workArea.bottom - h - 8), y));
  }

  RECT nextRect{x, y, x + w, y + h};
  StartOrSnapRect(nextRect, !draggingNow);
}

RECT CapsuleWindow::GetCurrentRect() const {
  RECT rc{};
  if (hwnd_ && IsWindow(hwnd_)) {
    GetWindowRect(hwnd_, &rc);
  }
  return rc;
}

void CapsuleWindow::SetHiddenForExpandedOrFullscreen(bool hidden) {
  hiddenByPanel_ = hidden;
  if (!hwnd_) return;
  if (hiddenByPanel_) {
    KillTimer(hwnd_, kPeekCollapseTimerId);
    StopMorphAnimation();
    hoveredCapsule_ = false;
    trackingMouseLeave_ = false;
    if (cardPopup_) cardPopup_->HideImmediate();
  } else {
    Reposition(followActiveMonitor_);
    lastPeek_ = IsIndicatorMode();
  }
  const bool shouldShow = !hiddenByPanel_ && !hiddenByTaskbar_ &&
      (!hiddenByFullscreen_ || display_.card.type == L"tool_approval" || display_.card.type == L"host_attention");
  if (shouldShow != lastShown_) {
    ShowWindow(hwnd_, shouldShow ? SW_SHOWNOACTIVATE : SW_HIDE);
    lastShown_ = shouldShow;
  }
  if (shouldShow) {
    RenderLayered();
    EnsureAboveTaskbar();
  }
  SyncCardPopup();
  SyncAnimPacer();
}

void CapsuleWindow::UpdateDisplay(
    const CapsuleDisplayState& state,
    bool followActiveMonitor,
    bool fullscreenAutoHide,
    bool autoPeek) {
  display_ = state;
  followActiveMonitor_ = followActiveMonitor;
  fullscreenAutoHide_ = fullscreenAutoHide;
  autoPeek_ = autoPeek;
  sm_.SetHasMicroCard(display_.card.active);

  // Suppress redundant turn_complete popups/tickers when user is already looking at Antigravity.
  if (display_.card.active) {
    if (display_.card.cardId != lastSeenCardId_) {
      lastSeenCardId_ = display_.card.cardId;
      if (display_.card.type == L"turn_complete" && IsAntigravityForegroundWindow()) {
        suppressedCardId_ = display_.card.cardId;
      } else {
        suppressedCardId_.clear();
      }
    }
  } else {
    lastSeenCardId_.clear();
    suppressedCardId_.clear();
  }

  const bool isUrgent = display_.card.active &&
      (display_.card.type == L"tool_approval" || display_.card.type == L"host_attention");
  hiddenByFullscreen_ = ComputeFullscreenHidden();

  const RECT prevRect = lastWinRect_;
  Reposition(followActiveMonitor_);

  const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
  const OpticalThemePalette pal = GetOpticalPalette(effTheme, themeOverrides_);
  UpdatePhaseColorTransition(pal);

  const bool shouldShow = !hiddenByPanel_ && !hiddenByFullscreen_ && (!hiddenByTaskbar_ || isUrgent);
  const bool showChanged = (shouldShow != lastShown_);
  if (showChanged) {
    ShowWindow(hwnd_, shouldShow ? SW_SHOWNOACTIVATE : SW_HIDE);
    lastShown_ = shouldShow;
    if (!shouldShow) {
      StopMorphAnimation();
    }
  }

  const bool indicatorNow = IsIndicatorMode();
  const bool inlineNow = IsInlineSummaryActive();
  const int winW = lastWinRect_.right - lastWinRect_.left;
  const int winH = lastWinRect_.bottom - lastWinRect_.top;
  const std::wstring sig = BuildDisplaySignature(
      display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, indicatorNow, inlineNow, hoveredCapsule_, dpiScale_, winW, winH);
  const bool rectChanged = !EqualRect(&prevRect, &lastWinRect_);

  if (shouldShow && !morphActive_ && (!hasRenderedOnce_ || showChanged || rectChanged || indicatorNow != lastPeek_ || sig != lastRenderSig_)) {
    lastPeek_ = indicatorNow;
    lastRenderSig_ = sig;
    RenderLayered();
    EnsureAboveTaskbar();
  }
  SyncCardPopup();
  SyncAnimPacer();
}

void CapsuleWindow::RenderLayered() {
  if (!hwnd_ || !dcTarget_ || !d2dFactory_ || !bgBrush_ || !dynamicBrush_) return;
  int w = lastWinRect_.right - lastWinRect_.left;
  int h = lastWinRect_.bottom - lastWinRect_.top;
  if (w <= 0 || h <= 0) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
  }
  if (w <= 0 || h <= 0) return;

  EnsureDibBuffer(w, h);
  if (!memDc_ || !dib_) return;

  const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
  const OpticalThemePalette pal = GetOpticalPalette(effTheme, themeOverrides_);

  RECT bindRect{0, 0, w, h};
  if (SUCCEEDED(dcTarget_->BindDC(memDc_, &bindRect))) {
    dcTarget_->SetDpi(96.0f * dpiScale_, 96.0f * dpiScale_);
    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0, 0.0f));

    const float dipW = static_cast<float>(w) / dpiScale_;
    const float dipH = static_cast<float>(h) / dpiScale_;
    const bool taskbarMode = IsTaskbarDocked();
    const DockEdge edge = sm_.dockEdge();
    const bool inlineSummary = IsInlineSummaryActive();
    const float orbToCapsuleT = taskbarMode ? std::clamp((dipW - 38.0f) / 48.0f, 0.0f, 1.0f) : 1.0f;
    const bool indicator = taskbarMode ? (!inlineSummary && orbToCapsuleT <= 0.01f) : IsIndicatorMode();

    const D2D1_COLOR_F phaseClr = CurrentPhaseColor(pal);
    const bool pulsing = (display_.phase == L"thinking" || display_.phase == L"running_tool");
    const bool replied = (display_.phase == L"replied" || inlineSummary);
    const float effStepRatio = (display_.stepTotal > 0)
        ? ((smoothStepRatio_ > 0.001f)
               ? smoothStepRatio_
               : std::clamp((static_cast<float>(display_.stepDone) + 0.35f) / static_cast<float>(display_.stepTotal), 0.14f, 0.999f))
        : 0.0f;
    double tSec = 0.0;
    float pulseWave = 0.0f;
    if (pulsing && motionTier_ != MotionTier::Off) {
      static const uint64_t kBootQpc = AnimPacer::NowQpc();
      tSec = AnimPacer::ElapsedMsSince(kBootQpc) * 0.001;
      pulseWave = static_cast<float>(0.5 + 0.5 * std::sin(tSec * 4.0));
    }

    auto drawOrbArc = [&](float cx, float cy, float ringR, float alphaMul) {
      if (!pulsing || alphaMul <= 0.02f) return;
      const bool hasSteps = (display_.stepTotal > 0);
      D2D1_COLOR_F arcClr = phaseClr;
      arcClr.a = 0.95f * alphaMul;
      dynamicBrush_->SetColor(arcClr);

      if (hasSteps) {
        const float ratio = std::clamp(effStepRatio, 0.14f, 0.999f);
        if (!stepArcGeo_ || std::fabs(ringR - cachedStepR_) > 0.1f || std::fabs(ratio - cachedStepRatio_) > 0.002f) {
          if (stepArcGeo_) { stepArcGeo_->Release(); stepArcGeo_ = nullptr; }
          if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&stepArcGeo_)) && stepArcGeo_) {
            ID2D1GeometrySink* sink = nullptr;
            if (SUCCEEDED(stepArcGeo_->Open(&sink)) && sink) {
              const float startRad = -kPi * 0.5f;
              const float endRad = startRad + ratio * 2.0f * kPi;
              sink->BeginFigure(D2D1::Point2F(ringR * std::cos(startRad), ringR * std::sin(startRad)), D2D1_FIGURE_BEGIN_HOLLOW);
              sink->AddArc(D2D1::ArcSegment(
                  D2D1::Point2F(ringR * std::cos(endRad), ringR * std::sin(endRad)),
                  D2D1::SizeF(ringR, ringR), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                  (ratio > 0.5f) ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
              sink->EndFigure(D2D1_FIGURE_END_OPEN);
              sink->Close();
              sink->Release();
              cachedStepR_ = ringR;
              cachedStepRatio_ = ratio;
            }
          }
        }
        if (stepArcGeo_) {
          dcTarget_->SetTransform(D2D1::Matrix3x2F::Translation(cx, cy));
          dcTarget_->DrawGeometry(stepArcGeo_, dynamicBrush_, 2.0f, arcStrokeStyle_);
          dcTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
      } else {
        if (!spinArcGeo_ || std::fabs(ringR - cachedSpinR_) > 0.1f) {
          if (spinArcGeo_) { spinArcGeo_->Release(); spinArcGeo_ = nullptr; }
          if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&spinArcGeo_)) && spinArcGeo_) {
            ID2D1GeometrySink* sink = nullptr;
            if (SUCCEEDED(spinArcGeo_->Open(&sink)) && sink) {
              const float startRad = -kPi * 0.5f;
              const float endRad = startRad + 0.34f * 2.0f * kPi;
              sink->BeginFigure(D2D1::Point2F(ringR * std::cos(startRad), ringR * std::sin(startRad)), D2D1_FIGURE_BEGIN_HOLLOW);
              sink->AddArc(D2D1::ArcSegment(
                  D2D1::Point2F(ringR * std::cos(endRad), ringR * std::sin(endRad)),
                  D2D1::SizeF(ringR, ringR), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
              sink->EndFigure(D2D1_FIGURE_END_OPEN);
              sink->Close();
              sink->Release();
              cachedSpinR_ = ringR;
            }
          }
        }
        if (spinArcGeo_) {
          const float angleDeg = static_cast<float>(tSec * 2.6 * (180.0 / kPi));
          dcTarget_->SetTransform(
              D2D1::Matrix3x2F::Rotation(angleDeg, D2D1::Point2F(0.0f, 0.0f)) *
              D2D1::Matrix3x2F::Translation(cx, cy));
          dcTarget_->DrawGeometry(spinArcGeo_, dynamicBrush_, 2.0f, arcStrokeStyle_);
          dcTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
      }
    };

    if (indicator && taskbarMode) {
      // Taskbar Breathing Orb with 4-theme optical glass surface & rotating prism arc.
      const float cx = dipW * 0.5f;
      const float cy = dipH * 0.5f;
      const float baseR = std::min(dipW, dipH) * 0.5f - 4.0f;

      dynamicBrush_->SetColor(D2D1::ColorF(pal.surfaceRgb, 2.0f / 255.0f));
      dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), dipW * 0.5f, dipH * 0.5f), dynamicBrush_);

      if (pulsing || replied || hoveredCapsule_ || activeExpanded_) {
        D2D1_COLOR_F auraClr = (pulsing || replied) ? phaseClr : D2D1::ColorF(pal.primaryRgb, 1.0f);
        auraClr.a = pulsing
            ? (0.12f + pulseWave * 0.24f)
            : (replied ? 0.24f : (activeExpanded_ ? 0.28f : 0.16f));
        dynamicBrush_->SetColor(auraClr);
        const float auraR = baseR + (pulsing ? (1.8f + pulseWave * 2.2f) : (activeExpanded_ ? 2.4f : 1.8f));
        dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), auraR, auraR), dynamicBrush_);
      }

      // Optical orb body + subtle top rim sheen + crisp border.
      dynamicBrush_->SetColor(D2D1::ColorF(pal.taskbarSurfaceRgb, pal.taskbarSurfaceAlpha));
      dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), baseR, baseR), dynamicBrush_);

      D2D1_COLOR_F rimClr = activeExpanded_
          ? D2D1::ColorF(pal.primaryRgb, 0.92f)
          : ((pulsing || replied)
                 ? phaseClr
                 : (hoveredCapsule_ ? D2D1::ColorF(pal.primaryRgb, 0.72f)
                                    : D2D1::ColorF(pal.borderRgb, pal.borderHoverAlpha)));
      if (!activeExpanded_ && pulsing) rimClr.a = 0.34f + pulseWave * 0.36f;
      else if (!activeExpanded_ && replied) rimClr.a = 0.68f;
      const float rimStroke = activeExpanded_ ? 1.8f : (hoveredCapsule_ ? 1.5f : 1.1f);
      dynamicBrush_->SetColor(rimClr);
      dcTarget_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), baseR, baseR), dynamicBrush_, rimStroke);

      // Progress ring (when steps active) OR rotating optical prism arc (zero per-frame COM alloc).
      drawOrbArc(cx, cy, baseR, 1.0f);

      // Glowing inner core dot + orbital micro-satellites (0 for primary, 1..4 for satellites).
      // Satellites orbit ONLY while actively executing a task (thinking/running_tool); static otherwise.
      D2D1_COLOR_F coreClr = (display_.phase == L"idle")
          ? D2D1::ColorF(pal.primaryRgb, (hoveredCapsule_ || activeExpanded_) ? 0.96f : 0.80f)
          : phaseClr;
      const float hoverBoost = (hoveredCapsule_ || activeExpanded_) ? 0.65f : 0.0f;
      const float baseCoreR = (orbitCount_ > 0)
          ? (pulsing ? (3.5f + pulseWave * 0.9f) : (replied ? 4.2f : 3.4f))
          : (pulsing ? (4.5f + pulseWave * 1.4f) : (replied ? 5.4f : 4.3f));
      const float coreR = baseCoreR + hoverBoost;
      dynamicBrush_->SetColor(coreClr);
      dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), coreR, coreR), dynamicBrush_);

      if (orbitCount_ > 0) {
        const float orbitR = std::clamp(baseR * 0.65f, coreR + 3.2f, baseR - 2.6f);
        D2D1_COLOR_F trackClr = (pulsing || replied) ? phaseClr : D2D1::ColorF(pal.borderRgb, 1.0f);
        trackClr.a = pulsing ? 0.36f : ((hoveredCapsule_ || activeExpanded_) ? 0.32f : 0.20f);
        dynamicBrush_->SetColor(trackClr);
        dcTarget_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), orbitR, orbitR), dynamicBrush_, 0.75f);

        float baseAngle = -kPi * 0.25f;
        if (orbitCount_ == 3) baseAngle = -kPi * 0.5f;
        const float spinSpeed = (display_.phase == L"running_tool") ? 2.15f : 1.45f;
        const float spinOffset = (pulsing && motionTier_ != MotionTier::Off)
            ? static_cast<float>(tSec * spinSpeed)
            : 0.0f;
        const float stepRad = (2.0f * kPi) / static_cast<float>(orbitCount_);
        const float moonR = (orbitCount_ >= 4) ? 1.65f : 1.90f;

        D2D1_COLOR_F moonHaloClr = coreClr;
        moonHaloClr.a = pulsing ? 0.34f : 0.22f;
        D2D1_COLOR_F moonFillClr = coreClr;
        moonFillClr.a = 0.96f;

        for (int i = 0; i < orbitCount_; ++i) {
          const float ang = baseAngle + spinOffset + stepRad * static_cast<float>(i);
          const float mx = cx + orbitR * std::cos(ang);
          const float my = cy + orbitR * std::sin(ang);
          dynamicBrush_->SetColor(moonHaloClr);
          dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx, my), moonR + 1.25f, moonR + 1.25f), dynamicBrush_);
          dynamicBrush_->SetColor(moonFillClr);
          dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx, my), moonR, moonR), dynamicBrush_);
        }
      }
    } else if (indicator) {
      // Fill entire trigger strip with alpha=2/255 so Win32 never clicks through the hit plate.
      D2D1_ROUNDED_RECT hitPlate = D2D1::RoundedRect(
          D2D1::RectF(0.0f, 0.0f, dipW, dipH), 10.0f, 10.0f);
      dynamicBrush_->SetColor(D2D1::ColorF(pal.trackRgb, 2.0f / 255.0f));
      dcTarget_->FillRoundedRectangle(hitPlate, dynamicBrush_);

      if (edge == DockEdge::Left || edge == DockEdge::Right) {
        const float barW = 5.5f;
        const float barH = 88.0f;
        const float barX = (edge == DockEdge::Left) ? 2.0f : (dipW - 2.0f - barW);
        const float barY = (dipH - barH) * 0.5f;

        if (pulsing || replied) {
          D2D1_COLOR_F glowClr = phaseClr;
          glowClr.a = pulsing ? (0.14f + pulseWave * 0.28f) : 0.26f;
          dynamicBrush_->SetColor(glowClr);
          const float pad = pulsing ? (2.2f + pulseWave * 1.4f) : 2.2f;
          D2D1_ROUNDED_RECT glow = D2D1::RoundedRect(
              D2D1::RectF(barX - pad, barY - pad, barX + barW + pad, barY + barH + pad),
              (barW + pad * 2.0f) * 0.5f, (barW + pad * 2.0f) * 0.5f);
          dcTarget_->FillRoundedRectangle(glow, dynamicBrush_);
        }

        D2D1_ROUNDED_RECT track = D2D1::RoundedRect(
            D2D1::RectF(barX, barY, barX + barW, barY + barH), barW * 0.5f, barW * 0.5f);
        dynamicBrush_->SetColor(D2D1::ColorF(pal.trackRgb, 0.90f));
        dcTarget_->FillRoundedRectangle(track, dynamicBrush_);
        dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, (pulsing || replied) ? 0.34f : 0.42f));
        dcTarget_->DrawRoundedRectangle(track, dynamicBrush_, 0.9f);

        const float innerX1 = barX + 1.4f;
        const float innerX2 = barX + barW - 1.4f;
        const float innerPad = 3.0f;
        const float usableH = barH - innerPad * 2.0f;

        D2D1_COLOR_F lightClr = (display_.phase == L"idle") ? D2D1::ColorF(pal.primaryRgb, 0.70f) : phaseClr;
        if (pulsing) lightClr.a = 0.65f + pulseWave * 0.35f;
        else if (replied) lightClr.a = 0.95f;
        dynamicBrush_->SetColor(lightClr);

        if (pulsing && display_.stepTotal > 0) {
          const float ratio = std::clamp(effStepRatio, 0.18f, 1.0f);
          const float segH = usableH * ratio;
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(innerX1, barY + innerPad, innerX2, barY + innerPad + segH), 1.4f, 1.4f),
              dynamicBrush_);
        } else {
          const float segRatio = replied ? 0.88f : (pulsing ? (0.36f + pulseWave * 0.44f) : 0.34f);
          const float segH = usableH * segRatio;
          const float segTop = barY + (barH - segH) * 0.5f;
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(innerX1, segTop, innerX2, segTop + segH), 1.4f, 1.4f),
              dynamicBrush_);
        }
      } else {
        const float barW = 144.0f;
        const float barH = 5.5f;
        const float barX = (dipW - barW) * 0.5f;
        const float barY = 2.0f;

        if (pulsing || replied) {
          D2D1_COLOR_F glowClr = phaseClr;
          glowClr.a = pulsing ? (0.14f + pulseWave * 0.28f) : 0.26f;
          dynamicBrush_->SetColor(glowClr);
          const float pad = pulsing ? (2.2f + pulseWave * 1.4f) : 2.2f;
          D2D1_ROUNDED_RECT glow = D2D1::RoundedRect(
              D2D1::RectF(barX - pad, barY - pad, barX + barW + pad, barY + barH + pad),
              (barH + pad * 2.0f) * 0.5f, (barH + pad * 2.0f) * 0.5f);
          dcTarget_->FillRoundedRectangle(glow, dynamicBrush_);
        }

        D2D1_ROUNDED_RECT track = D2D1::RoundedRect(
            D2D1::RectF(barX, barY, barX + barW, barY + barH), barH * 0.5f, barH * 0.5f);
        dynamicBrush_->SetColor(D2D1::ColorF(pal.trackRgb, 0.90f));
        dcTarget_->FillRoundedRectangle(track, dynamicBrush_);
        dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, (pulsing || replied) ? 0.34f : 0.42f));
        dcTarget_->DrawRoundedRectangle(track, dynamicBrush_, 0.9f);

        const float innerY1 = barY + 1.4f;
        const float innerY2 = barY + barH - 1.4f;
        const float innerPad = 3.5f;
        const float usableW = barW - innerPad * 2.0f;

        D2D1_COLOR_F lightClr = (display_.phase == L"idle") ? D2D1::ColorF(pal.primaryRgb, 0.70f) : phaseClr;
        if (pulsing) lightClr.a = 0.65f + pulseWave * 0.35f;
        else if (replied) lightClr.a = 0.95f;
        dynamicBrush_->SetColor(lightClr);

        if (pulsing && display_.stepTotal > 0) {
          const float ratio = std::clamp(effStepRatio, 0.16f, 1.0f);
          const float segW = usableW * ratio;
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(barX + innerPad, innerY1, barX + innerPad + segW, innerY2), 1.4f, 1.4f),
              dynamicBrush_);
        } else {
          const float segRatio = replied ? 0.88f : (pulsing ? (0.34f + pulseWave * 0.46f) : 0.32f);
          const float segW = usableW * segRatio;
          const float segLeft = barX + (barW - segW) * 0.5f;
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(segLeft, innerY1, segLeft + segW, innerY2), 1.4f, 1.4f),
              dynamicBrush_);
        }
      }
    } else {
      D2D1_RECT_F body{};
      const bool verticalCapsule = (!taskbarMode && (edge == DockEdge::Left || edge == DockEdge::Right));

      if (taskbarMode) {
        body = D2D1::RectF(0.0f, 0.0f, dipW, dipH);
      } else if (edge == DockEdge::Left) {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.trackRgb, 2.0f / 255.0f));
        dcTarget_->FillRectangle(D2D1::RectF(0.0f, 0.0f, kSideStripWidthDip, dipH), dynamicBrush_);
        body = D2D1::RectF(kSideBridgeDip, 0.0f, dipW, dipH);
      } else if (edge == DockEdge::Right) {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.trackRgb, 2.0f / 255.0f));
        dcTarget_->FillRectangle(D2D1::RectF(dipW - kSideStripWidthDip, 0.0f, dipW, dipH), dynamicBrush_);
        body = D2D1::RectF(0.0f, 0.0f, dipW - kSideBridgeDip, dipH);
      } else if (edge == DockEdge::Top) {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.trackRgb, 2.0f / 255.0f));
        dcTarget_->FillRectangle(D2D1::RectF(0.0f, 0.0f, dipW, kTopBridgeDip + 6.0f), dynamicBrush_);
        body = D2D1::RectF(0.0f, kTopBridgeDip, dipW, dipH);
      } else {
        body = D2D1::RectF(0.0f, 0.0f, dipW, dipH);
      }

      const float bodyW = body.right - body.left;
      const float bodyH = body.bottom - body.top;
      float corner = 14.0f;
      if (taskbarMode) {
        const float morphT = std::clamp((bodyW - 36.0f) / 60.0f, 0.0f, 1.0f);
        corner = (bodyH * 0.5f) * (1.0f - morphT) + 9.0f * morphT;
      } else if (verticalCapsule) {
        corner = (bodyW - 2.0f) * 0.5f;
      } else {
        corner = (bodyH - 2.0f) * 0.5f;
      }

      D2D1_ROUNDED_RECT bgRect = D2D1::RoundedRect(
          D2D1::RectF(body.left + 1.0f, body.top + 1.0f, body.right - 1.0f, body.bottom - 1.0f),
          corner, corner);

      const uint32_t fillRgb = inlineSummary
          ? pal.inlineSurfaceRgb
          : (taskbarMode ? pal.taskbarSurfaceRgb : pal.surfaceRgb);
      const float fillA = taskbarMode ? pal.taskbarSurfaceAlpha : pal.surfaceAlpha;
      dynamicBrush_->SetColor(D2D1::ColorF(fillRgb, fillA));
      dcTarget_->FillRoundedRectangle(bgRect, dynamicBrush_);

      // Top 1px specular bevel highlight (Obsidian Prism directional top light).
      if (bodyW > corner * 2.0f + 8.0f) {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.specularRgb, pal.specularAlpha));
        dcTarget_->DrawLine(
            D2D1::Point2F(body.left + corner + 2.0f, body.top + 1.7f),
            D2D1::Point2F(body.right - corner - 2.0f, body.top + 1.7f),
            dynamicBrush_, 1.0f);
      }

      if (inlineSummary) {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.okRgb, hoveredCapsule_ ? 0.72f : 0.48f));
        dcTarget_->DrawRoundedRectangle(bgRect, dynamicBrush_, 1.0f);
      } else if (activeExpanded_ && taskbarMode) {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.primaryRgb, 0.82f));
        dcTarget_->DrawRoundedRectangle(bgRect, dynamicBrush_, 1.35f);
      } else {
        dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, hoveredCapsule_ ? pal.borderHoverAlpha : pal.borderAlpha));
        dcTarget_->DrawRoundedRectangle(bgRect, dynamicBrush_, 1.0f);
      }

      if (verticalCapsule) {
        const float cx = (body.left + body.right) * 0.5f;
        const D2D1_POINT_2F dotCenter = D2D1::Point2F(cx, body.top + 20.0f);
        if (pulsing) {
          const float haloR = 5.4f + pulseWave * 3.4f;
          D2D1_COLOR_F haloClr = phaseClr;
          haloClr.a = 0.14f + (1.0f - pulseWave) * 0.24f;
          dynamicBrush_->SetColor(haloClr);
          dcTarget_->FillEllipse(D2D1::Ellipse(dotCenter, haloR, haloR), dynamicBrush_);
        }
        const float dotR = pulsing ? (3.8f + pulseWave * 0.7f) : 4.2f;
        dynamicBrush_->SetColor(phaseClr);
        dcTarget_->FillEllipse(D2D1::Ellipse(dotCenter, dotR, dotR), dynamicBrush_);

        dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, pal.borderAlpha));
        dcTarget_->DrawLine(
            D2D1::Point2F(cx - 8.0f, body.top + 33.0f),
            D2D1::Point2F(cx + 8.0f, body.top + 33.0f),
            dynamicBrush_, 1.0f);

        const std::wstring chars = VerticalBadgeChars(display_.phase, display_.phaseLabel);
        const float charStep = 17.0f;
        const float totalTextH = static_cast<float>(chars.size()) * charStep;
        const float textRegionTop = body.top + 39.0f;
        const float textRegionBottom = body.bottom - 38.0f;
        const float startY = textRegionTop + std::max(0.0f, (textRegionBottom - textRegionTop - totalTextH) * 0.5f);

        const float sideContentAlpha = SmoothStep(26.0f, 36.0f, bodyW);
        if (sideContentAlpha > 0.05f) {
          fmtBadge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
          D2D1_COLOR_F sideTextClr = display_.phase == L"idle"
              ? D2D1::ColorF(pal.textPrimaryRgb, 0.85f * sideContentAlpha)
              : D2D1::ColorF(phaseClr.r, phaseClr.g, phaseClr.b, sideContentAlpha);
          dynamicBrush_->SetColor(sideTextClr);
          for (size_t i = 0; i < chars.size(); ++i) {
            wchar_t ch[2] = {chars[i], L'\0'};
            const float y0 = startY + static_cast<float>(i) * charStep;
            dcTarget_->DrawText(
                ch, 1, fmtBadge_,
                D2D1::RectF(body.left + 2.0f, y0, body.right - 2.0f, y0 + charStep),
                dynamicBrush_);
          }
        }

        if (pulsing && display_.stepTotal > 0) {
          std::wstring prog = std::to_wstring(std::min(display_.stepDone + 1, display_.stepTotal)) +
              L"/" + std::to_wstring(display_.stepTotal);
          dynamicBrush_->SetColor(D2D1::ColorF(pal.textMutedRgb, sideContentAlpha));
          dcTarget_->DrawText(
              prog.c_str(), static_cast<UINT32>(prog.size()), fmtBadge_,
              D2D1::RectF(body.left + 2.0f, body.bottom - 34.0f, body.right - 2.0f, body.bottom - 14.0f),
              dynamicBrush_);

          const float railX = (edge == DockEdge::Left) ? (body.right - 3.2f) : (body.left + 1.2f);
          const float railTop = body.top + 22.0f;
          const float railBottom = body.bottom - 22.0f;
          const float railH = std::max(10.0f, railBottom - railTop);
          dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, 0.14f));
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(railX, railTop, railX + 2.0f, railBottom), 1.0f, 1.0f),
              dynamicBrush_);
          const float ratio = std::clamp(effStepRatio, 0.12f, 1.0f);
          D2D1_COLOR_F fillClr = phaseClr;
          fillClr.a = 0.88f;
          dynamicBrush_->SetColor(fillClr);
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(railX, railTop, railX + 2.0f, railTop + railH * ratio), 1.0f, 1.0f),
              dynamicBrush_);
        } else {
          const wchar_t* arrow = (edge == DockEdge::Left) ? L"›" : L"‹";
          fmtTitle_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
          dynamicBrush_->SetColor(D2D1::ColorF(pal.textMutedRgb, 1.0f));
          dcTarget_->DrawText(
              arrow, 1, fmtTitle_,
              D2D1::RectF(body.left + 2.0f, body.bottom - 30.0f, body.right - 2.0f, body.bottom - 10.0f),
              dynamicBrush_);
          fmtTitle_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        fmtBadge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
      } else {
        const float dotX = taskbarMode
            ? ((dipW * 0.5f) * (1.0f - orbToCapsuleT) + (body.left + 18.0f) * orbToCapsuleT)
            : (body.left + 16.0f);
        const D2D1_POINT_2F dotCenter = D2D1::Point2F(dotX, body.top + bodyH * 0.5f);
        if (taskbarMode && orbToCapsuleT < 0.98f) {
          const float orbFade = 1.0f - orbToCapsuleT;
          const float ringR = std::min(bodyW, bodyH) * 0.5f - 4.0f;
          drawOrbArc(dotCenter.x, dotCenter.y, ringR, orbFade);
        }
        if (pulsing || inlineSummary) {
          const float haloR = pulsing ? (5.2f + pulseWave * 3.2f) : 6.8f;
          D2D1_COLOR_F haloClr = phaseClr;
          haloClr.a = pulsing ? (0.14f + (1.0f - pulseWave) * 0.24f) : 0.24f;
          dynamicBrush_->SetColor(haloClr);
          dcTarget_->FillEllipse(D2D1::Ellipse(dotCenter, haloR, haloR), dynamicBrush_);
        }

        const float dotR = pulsing ? (3.8f + pulseWave * 0.7f) : (inlineSummary ? 4.6f : 4.2f);
        dynamicBrush_->SetColor(phaseClr);
        dcTarget_->FillEllipse(D2D1::Ellipse(dotCenter, dotR, dotR), dynamicBrush_);

        const float badgeAlpha = taskbarMode
            ? SmoothStep(0.35f, 1.0f, orbToCapsuleT)
            : (SmoothStep(24.0f, 32.0f, bodyH) * SmoothStep(76.0f, 128.0f, bodyW));
        const float contentAlpha = taskbarMode
            ? SmoothStep(0.35f, 1.0f, orbToCapsuleT) * SmoothStep(115.0f, 165.0f, bodyW)
            : (SmoothStep(26.0f, 35.0f, bodyH) * SmoothStep(115.0f, 165.0f, bodyW));
        if (badgeAlpha > 0.04f) {
          const float badgeLeft = dotX + 10.0f;
          const float badgeRight = std::min(body.right - 10.0f, badgeLeft + 54.0f);
          const std::wstring badge = inlineSummary ? L"已回复" : display_.phaseLabel;
          D2D1_COLOR_F badgeClr = (display_.phase == L"idle" && !inlineSummary)
              ? D2D1::ColorF(pal.textMutedRgb, badgeAlpha)
              : D2D1::ColorF(phaseClr.r, phaseClr.g, phaseClr.b, badgeAlpha);
          dynamicBrush_->SetColor(badgeClr);
          dcTarget_->DrawText(
              badge.c_str(), static_cast<UINT32>(badge.size()), fmtBadge_,
              D2D1::RectF(badgeLeft, body.top, badgeRight, body.bottom), dynamicBrush_);

          if (contentAlpha > 0.04f) {
            const float sepX = badgeLeft + 56.0f;
            dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, pal.borderAlpha * contentAlpha));
            dcTarget_->DrawLine(
                D2D1::Point2F(sepX, body.top + 9.0f),
                D2D1::Point2F(sepX, body.bottom - 9.0f),
                dynamicBrush_, 1.0f);

            const std::wstring& lineText = inlineSummary ? display_.card.summary : display_.convTitle;
            dynamicBrush_->SetColor(D2D1::ColorF(pal.textPrimaryRgb, contentAlpha));
            dcTarget_->DrawText(
                lineText.c_str(), static_cast<UINT32>(lineText.size()), fmtTitle_,
                D2D1::RectF(sepX + 9.0f, body.top, body.right - 12.0f, body.bottom), dynamicBrush_);
          }
        }

        if (inlineSummary) {
          dynamicBrush_->SetColor(D2D1::ColorF(pal.okRgb, 0.60f));
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(body.left + 12.0f, body.bottom - 2.6f, body.right - 12.0f, body.bottom - 1.0f), 0.8f, 0.8f),
              dynamicBrush_);
        } else if (pulsing && display_.stepTotal > 0 && bodyW >= 120.0f) {
          const float trackLeft = body.left + 14.0f;
          const float trackRight = body.right - 14.0f;
          const float trackW = std::max(10.0f, trackRight - trackLeft);
          const float barTop = body.bottom - 3.0f;
          const float barBottom = body.bottom - 1.1f;

          dynamicBrush_->SetColor(D2D1::ColorF(pal.borderRgb, 0.14f));
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(trackLeft, barTop, trackRight, barBottom), 1.0f, 1.0f),
              dynamicBrush_);

          const float ratio = std::clamp(effStepRatio, 0.12f, 1.0f);
          D2D1_COLOR_F fillClr = phaseClr;
          fillClr.a = 0.88f;
          dynamicBrush_->SetColor(fillClr);
          dcTarget_->FillRoundedRectangle(
              D2D1::RoundedRect(D2D1::RectF(trackLeft, barTop, trackLeft + trackW * ratio, barBottom), 1.0f, 1.0f),
              dynamicBrush_);
        }
        if (isPinnedSatellite_) {
          // Subtle amber optical pin beacon on manually pinned satellite capsules.
          const float pinX = body.right - 8.0f;
          const float pinY = body.top + 8.0f;
          dynamicBrush_->SetColor(D2D1::ColorF(pal.warnRgb, 0.92f));
          dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pinX, pinY), 2.4f, 2.4f), dynamicBrush_);
        }
      }
    }

    HRESULT endHr = dcTarget_->EndDraw();
    if (endHr == D2DERR_RECREATE_TARGET) {
      ReleaseBrushes();
      if (stepArcGeo_) { stepArcGeo_->Release(); stepArcGeo_ = nullptr; }
      if (spinArcGeo_) { spinArcGeo_->Release(); spinArcGeo_ = nullptr; }
      if (dcTarget_) {
        dcTarget_->Release();
        dcTarget_ = nullptr;
      }
      EnsureD2D();
    }
  }

  HDC screenDc = GetDC(nullptr);
  if (screenDc) {
    POINT srcPt{0, 0};
    POINT dstPt{lastWinRect_.left, lastWinRect_.top};
    SIZE wndSize{w, h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(hwnd_, screenDc, &dstPt, &wndSize, memDc_, &srcPt, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDc);
  }
  hasRenderedOnce_ = true;
}

void CapsuleWindow::ShowContextMenu(int screenX, int screenY) {
  const bool tbDocked = IsTaskbarDocked();
  const TaskbarDock tbSide = sm_.taskbarDock();
  const DockEdge edge = sm_.dockEdge();

  if (cb_.onHoverChanged) cb_.onHoverChanged(false);

  HMENU menu = CreatePopupMenu();
  std::wstring headerTitle = display_.convTitle.empty() ? L"Agy Island" : display_.convTitle;
  if (headerTitle.size() > 26) {
    headerTitle = headerTitle.substr(0, 25) + L"…";
  }
  const std::wstring headerLabel = (isPinnedSatellite_ ? L"[常驻] " : (isPrimary_ ? L"[主岛] " : L"[自动] ")) +
      headerTitle + L" (" + display_.phaseLabel + L")";
  AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, headerLabel.c_str());
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

  AppendMenuW(menu, MF_STRING, kMenuExpand, isPrimary_ ? L"展开面板" : L"展开此对话");
  AppendMenuW(menu, MF_STRING, kMenuNewCapsule, L"新建常驻子岛");
  if (!isPrimary_) {
    AppendMenuW(
        menu,
        MF_STRING | (isPinnedSatellite_ ? MF_CHECKED : MF_UNCHECKED),
        kMenuTogglePinSat,
        isPinnedSatellite_ ? L"转为自动回收" : L"固定为常驻子岛");
    if (hasCustomDock_) {
      AppendMenuW(menu, MF_STRING, kMenuResetQueue, L"归入主岛队列");
    }
    AppendMenuW(menu, MF_STRING, kMenuCloseSat, L"关闭此子岛");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  }
  AppendMenuW(menu, MF_STRING, kMenuFocusHost, L"切回 Antigravity 主窗口");
  AppendMenuW(menu, MF_STRING, kMenuSettings, L"偏好设置…");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (tbSide == TaskbarDock::Left ? MF_CHECKED : MF_UNCHECKED), kMenuDockTaskbarLeft, L"停靠任务栏 · 靠左");
  AppendMenuW(menu, MF_STRING | (tbSide == TaskbarDock::Right ? MF_CHECKED : MF_UNCHECKED), kMenuDockTaskbarRight, L"停靠任务栏 · 靠右");
  AppendMenuW(menu, MF_STRING | (!tbDocked && edge == DockEdge::Top ? MF_CHECKED : MF_UNCHECKED), kMenuDockTop, L"停靠顶边 · 居中");
  AppendMenuW(menu, MF_STRING | (!tbDocked && edge == DockEdge::Left ? MF_CHECKED : MF_UNCHECKED), kMenuDockLeft, L"停靠左侧 · 竖向");
  AppendMenuW(menu, MF_STRING | (!tbDocked && edge == DockEdge::Right ? MF_CHECKED : MF_UNCHECKED), kMenuDockRight, L"停靠右侧 · 竖向");
  AppendMenuW(
      menu,
      MF_STRING | (autoPeek_ ? MF_CHECKED : MF_UNCHECKED),
      kMenuTogglePeek,
      L"全局静默指示模式");
  if (isPrimary_) {
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"退出 Agy Island");
  }

  KillTimer(hwnd_, kPeekCollapseTimerId);
  inContextMenu_ = true;
  if (hwnd_ && conductorSubscribed_) {
    FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_CAPSULE_TICK);
    conductorSubscribed_ = false;
  }
  SetForegroundWindow(hwnd_);
  int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, hwnd_, nullptr);
  DestroyMenu(menu);
  inContextMenu_ = false;
  SyncAnimPacer();
  if (cb_.onContextMenuClosed) cb_.onContextMenuClosed();

  auto applyEdgeDock = [this](double rx, double ry) {
    LockDockLocally(900);
    sm_.SetTaskbarDock(TaskbarDock::None);
    sm_.SetAnchorXRatio(rx);
    sm_.SetAnchorYRatio(ry);
    hoveredCapsule_ = false;
    StopMorphAnimation();
    Reposition(followActiveMonitor_);
    lastPeek_ = IsIndicatorMode();
    const int winW = lastWinRect_.right - lastWinRect_.left;
    const int winH = lastWinRect_.bottom - lastWinRect_.top;
    const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
    lastRenderSig_ = BuildDisplaySignature(
        display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, lastPeek_, IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
    RenderLayered();
    SyncCardPopup();
    SyncAnimPacer();
      if (cb_.onAnchorChanged) cb_.onAnchorChanged(rx, ry);
  };

  auto applyTaskbarDock = [this](TaskbarDock side, const std::wstring& modeStr) {
    LockDockLocally(900);
    sm_.SetTaskbarDock(side);
    hoveredCapsule_ = false;
    StopMorphAnimation();
    Reposition(followActiveMonitor_);
    lastPeek_ = IsIndicatorMode();
    const bool shouldShow = !hiddenByPanel_ && !hiddenByFullscreen_ && !hiddenByTaskbar_;
    if (shouldShow != lastShown_) {
      ShowWindow(hwnd_, shouldShow ? SW_SHOWNOACTIVATE : SW_HIDE);
      lastShown_ = shouldShow;
    }
    const int winW = lastWinRect_.right - lastWinRect_.left;
    const int winH = lastWinRect_.bottom - lastWinRect_.top;
    const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
    lastRenderSig_ = BuildDisplaySignature(
        display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, lastPeek_, IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
    if (shouldShow) {
      RenderLayered();
      EnsureAboveTaskbar();
    }
    SyncCardPopup();
    SyncAnimPacer();
      if (cb_.onDockModeChanged) cb_.onDockModeChanged(modeStr);
  };

  if (cmd == kMenuExpand && cb_.onExpandRequested) cb_.onExpandRequested();
  else if (cmd == kMenuNewCapsule && cb_.onCreateDraftCapsule) cb_.onCreateDraftCapsule();
  else if (cmd == kMenuTogglePinSat && cb_.onTogglePinSatellite) cb_.onTogglePinSatellite(!isPinnedSatellite_);
  else if (cmd == kMenuCloseSat && cb_.onCloseSatellite) cb_.onCloseSatellite();
  else if (cmd == kMenuResetQueue && cb_.onResetToQueue) {
    LockDockLocally(900);
    cb_.onResetToQueue();
  }
  else if (cmd == kMenuFocusHost && cb_.onFocusHost) cb_.onFocusHost();
  else if (cmd == kMenuSettings && cb_.onOpenSettings) cb_.onOpenSettings();
  else if (cmd == kMenuTogglePeek) {
    autoPeek_ = !autoPeek_;
    hoveredCapsule_ = false;
    Reposition(followActiveMonitor_);
    lastPeek_ = IsIndicatorMode();
    const int winW = lastWinRect_.right - lastWinRect_.left;
    const int winH = lastWinRect_.bottom - lastWinRect_.top;
    const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
    lastRenderSig_ = BuildDisplaySignature(
        display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, lastPeek_, IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
    if (!morphActive_) RenderLayered();
    SyncCardPopup();
    SyncAnimPacer();
    if (cb_.onToggleAutoPeek) cb_.onToggleAutoPeek(autoPeek_);
  } else if (cmd == kMenuDockTaskbarLeft) {
    applyTaskbarDock(TaskbarDock::Left, L"taskbar_left");
  } else if (cmd == kMenuDockTaskbarRight) {
    applyTaskbarDock(TaskbarDock::Right, L"taskbar_right");
  } else if (cmd == kMenuDockTop) {
    applyEdgeDock(0.5, 0.0);
  } else if (cmd == kMenuDockLeft) {
    applyEdgeDock(0.0, 0.36);
  } else if (cmd == kMenuDockRight) {
    applyEdgeDock(1.0, 0.36);
  } else if (cmd == kMenuQuit && cb_.onQuit) {
    cb_.onQuit();
  } else if (autoPeek_ || taskbarSpaceTight_) {
    SetTimer(hwnd_, kPeekCollapseTimerId, kPeekCollapseDelayMs, nullptr);
  }
}

LRESULT CALLBACK CapsuleWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  CapsuleWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    self = static_cast<CapsuleWindow*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<CapsuleWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) {
    return self->HandleMessage(msg, wParam, lParam);
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CapsuleWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
  if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
    RegisterAppBarNotification();
    if (IsTaskbarDocked()) {
      RequestTaskbarSlotRefreshNow();
      Reposition(followActiveMonitor_);
    }
    SyncFullscreenAndTaskbarFast(true);
    return 0;
  }

  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;

    case WM_APP_APPBAR_NOTIFY:
      if (wParam == ABN_FULLSCREENAPP) {
        shellFullscreenHint_ = (lParam != 0);
        SyncFullscreenAndTaskbarFast(true);
      }
      return 0;

    case WM_APP_FULLSCREEN_SYNC:
      syncPosted_ = false;
      SyncFullscreenAndTaskbarFast(true);
      if (IsTaskbarDocked()) {
        RequestTaskbarSlotRefreshNow();
      }
      if (wParam != 0 && IsTaskbarDocked() && lastShown_) {
        // Delayed follow-up handles Win11 taskbar click Z-promotion ~40ms after foreground shift.
        SetTimer(hwnd_, kTaskbarZFixTimerId, 60, nullptr);
      }
      return 0;

    case WM_APP_LOC_DEBOUNCE:
      locDebouncePosted_ = false;
      if (!locDebounceArmed_) {
        locDebounceArmed_ = true;
        SetTimer(hwnd_, kLocDebounceTimerId, 80, nullptr);
      }
      return 0;

    case WM_SETTINGCHANGE:
      if (theme_ == ThemeId::Auto) {
        lastRenderSig_.clear();
        if (lastShown_) RenderLayered();
        if (cardPopup_) cardPopup_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
      }
      return 0;

    case WM_APP_CAPSULE_TICK:
      FrameConductor::Instance().NotifyTickConsumed(hwnd_, WM_APP_CAPSULE_TICK);
      TickFrame();
      return 0;

    case WM_TIMER:
      if (wParam == kLocDebounceTimerId) {
        KillTimer(hwnd_, kLocDebounceTimerId);
        locDebounceArmed_ = false;
        SyncFullscreenAndTaskbarFast(true);
        if (IsTaskbarDocked()) {
          RequestTaskbarSlotRefreshNow();
        }
        return 0;
      }
      if (wParam == kTaskbarZFixTimerId) {
        KillTimer(hwnd_, kTaskbarZFixTimerId);
        SyncFullscreenAndTaskbarFast(true);
        return 0;
      }
      if (wParam == kPeekCollapseTimerId) {
        KillTimer(hwnd_, kPeekCollapseTimerId);
        if (GetCapture() == hwnd_ || inContextMenu_) {
          return 0;
        }
        POINT pt{};
        RECT rc{};
        if (GetCursorPos(&pt) && GetWindowRect(hwnd_, &rc)) {
          InflateRect(&rc, 8, 8);
          if (PtInRect(&rc, pt)) {
            hoveredCapsule_ = true;
            EnsureMouseTracking();
            return 0;
          }
        }
        const bool wasInd = IsIndicatorMode();
        hoveredCapsule_ = false;
        if (wasInd != IsIndicatorMode()) {
          lastPeek_ = IsIndicatorMode();
          Reposition(followActiveMonitor_);
          const int winW = lastWinRect_.right - lastWinRect_.left;
          const int winH = lastWinRect_.bottom - lastWinRect_.top;
          const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
          lastRenderSig_ = BuildDisplaySignature(
              display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, lastPeek_, IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
          if (!morphActive_) RenderLayered();
          SyncAnimPacer();
          if (cb_.onLayoutMetricsChanged) cb_.onLayoutMetricsChanged();
        }
        return 0;
      }
      break;

    case WM_MBUTTONUP: {
      if (!isPrimary_ && cb_.onCloseSatellite) {
        cb_.onCloseSatellite();
      }
      return 0;
    }

    case WM_CAPTURECHANGED: {
      if (draggingActive_ || detachedFromTaskbarDuringDrag_) {
        draggingActive_ = false;
        detachedFromTaskbarDuringDrag_ = false;
        sm_.CancelPointer();
        if (cb_.onLayoutMetricsChanged) cb_.onLayoutMetricsChanged();
      }
      return 0;
    }

    case WM_LBUTTONDOWN: {
      KillTimer(hwnd_, kPeekCollapseTimerId);
      if (cb_.onHoverChanged) cb_.onHoverChanged(false);
      POINT pt{};
      GetCursorPos(&pt);
      SetCapture(hwnd_);
      draggingActive_ = false;
      detachedFromTaskbarDuringDrag_ = false;

      // Seed drag origin from actual visual window center so queued capsules
      // with non-zero queueOffset never jump on the first drag pixel.
      double startRx = sm_.anchorXRatio();
      double startRy = sm_.anchorYRatio();
      if (!IsTaskbarDocked()) {
        MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor_);
        const int monW = std::max(1L, mon.monitorArea.right - mon.monitorArea.left);
        const int monH = std::max(1L, mon.monitorArea.bottom - mon.monitorArea.top);
        RECT rc{};
        if (GetWindowRect(hwnd_, &rc)) {
          const DockEdge edge = sm_.dockEdge();
          const int centerX = (rc.left + rc.right) / 2;
          const int centerY = (rc.top + rc.bottom) / 2;
          if (edge == DockEdge::Left || edge == DockEdge::Right) {
            startRy = std::clamp(
                static_cast<double>(centerY - mon.monitorArea.top) / static_cast<double>(monH),
                0.0, 0.90);
          } else {
            startRx = std::clamp(
                static_cast<double>(centerX - mon.monitorArea.left) / static_cast<double>(monW),
                0.0, 1.0);
            if (edge == DockEdge::Floating) {
              const float topOffsetPx = 6.0f * dpiScale_;
              startRy = std::clamp(
                  static_cast<double>(rc.top - mon.monitorArea.top - topOffsetPx) / static_cast<double>(monH),
                  0.0, 0.90);
            }
          }
        }
      }
      sm_.OnPointerDown(pt.x, pt.y, startRx, startRy);
      return 0;
    }

    case WM_MOUSEMOVE: {
      KillTimer(hwnd_, kPeekCollapseTimerId);
      if (!trackingMouseLeave_) {
        EnsureMouseTracking();
      }
      const bool captured = (!inContextMenu_ && GetCapture() == hwnd_);
      const bool wasInd = IsIndicatorMode();
      const bool wasHovered = hoveredCapsule_;
      hoveredCapsule_ = true;
      if (!captured && (wasInd != IsIndicatorMode() || (IsTaskbarDocked() && !wasHovered))) {
        const bool indicatorChanged = (wasInd != IsIndicatorMode());
        lastPeek_ = IsIndicatorMode();
        if (indicatorChanged) {
          Reposition(followActiveMonitor_);
        }
        const int winW = lastWinRect_.right - lastWinRect_.left;
        const int winH = lastWinRect_.bottom - lastWinRect_.top;
        const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
        lastRenderSig_ = BuildDisplaySignature(
            display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, lastPeek_, IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
        if (!morphActive_) RenderLayered();
        SyncAnimPacer();
        EnsureMouseTracking();
        if (indicatorChanged && cb_.onLayoutMetricsChanged) cb_.onLayoutMetricsChanged();
      }
      if (!captured && !wasHovered && cb_.onHoverChanged) {
        cb_.onHoverChanged(true);
      }

      if (captured) {
        POINT pt{};
        GetCursorPos(&pt);
        // When docked in taskbar, dragging upward out of the taskbar cleanly detaches into edge/floating dock
        // locally (without triggering a mid-drag HTTP/SSE bounce); final dock persists on WM_LBUTTONUP.
        if (IsTaskbarDocked()) {
          if (lastTaskbarSlot_.valid && pt.y < lastTaskbarSlot_.taskbarRect.top - 36) {
            StopMorphAnimation();
            draggingActive_ = true;
            detachedFromTaskbarDuringDrag_ = true;
            queueOffsetX_ = 0;
            queueOffsetY_ = 0;
            queuePeerCount_ = 1;
            sm_.SetTaskbarDock(TaskbarDock::None);
            MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor_);
            const int monW = std::max(1L, mon.monitorArea.right - mon.monitorArea.left);
            const int monH = std::max(1L, mon.monitorArea.bottom - mon.monitorArea.top);
            const double rx = std::clamp(static_cast<double>(pt.x - mon.monitorArea.left) / static_cast<double>(monW), 0.0, 1.0);
            const double ry = std::clamp(static_cast<double>(pt.y - mon.monitorArea.top) / static_cast<double>(monH), 0.0, 0.85);
            sm_.SetAnchorXRatio(rx);
            sm_.SetAnchorYRatio(ry);
            sm_.OnPointerDown(pt.x, pt.y, rx, ry);
                      Reposition(followActiveMonitor_);
            const int winW = lastWinRect_.right - lastWinRect_.left;
            const int winH = lastWinRect_.bottom - lastWinRect_.top;
            const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
            lastRenderSig_ = BuildDisplaySignature(
                display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, IsIndicatorMode(), IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
            RenderLayered();
            if (cb_.onLayoutMetricsChanged) cb_.onLayoutMetricsChanged();
          }
          return 0;
        }
        MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor_);
        const DockEdge prevEdge = sm_.dockEdge();
        const int prevW = lastWinRect_.right - lastWinRect_.left;
        const int prevH = lastWinRect_.bottom - lastWinRect_.top;
        double nextX = sm_.anchorXRatio();
        double nextY = sm_.anchorYRatio();
        if (sm_.OnPointerMove(
                pt.x, pt.y,
                mon.monitorArea.left, mon.monitorArea.top,
                mon.monitorArea.right - mon.monitorArea.left,
                mon.monitorArea.bottom - mon.monitorArea.top,
                nextX, nextY)) {
          if (!draggingActive_) {
            draggingActive_ = true;
            StopMorphAnimation();
            queueOffsetX_ = 0;
            queueOffsetY_ = 0;
            queuePeerCount_ = 1;
            if (cb_.onLayoutMetricsChanged) cb_.onLayoutMetricsChanged();
          }
          Reposition(followActiveMonitor_);
          const int winW = lastWinRect_.right - lastWinRect_.left;
          const int winH = lastWinRect_.bottom - lastWinRect_.top;
          if (sm_.dockEdge() != prevEdge || winW != prevW || winH != prevH) {
            const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
            lastRenderSig_ = BuildDisplaySignature(
                display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, IsIndicatorMode(), IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
            RenderLayered();
          }
          SyncCardPopup();
        }
      }
      return 0;
    }

    case WM_MOUSELEAVE: {
      trackingMouseLeave_ = false;
      const bool multiTaskbar = (IsTaskbarDocked() && queuePeerCount_ > 1);
      if (!multiTaskbar && (autoPeek_ || taskbarSpaceTight_) && (IsTopDocked() || IsSideDocked() || IsTaskbarDocked()) &&
          hoveredCapsule_ && GetCapture() != hwnd_ && !inContextMenu_) {
        SetTimer(hwnd_, kPeekCollapseTimerId, kPeekCollapseDelayMs, nullptr);
      } else {
        hoveredCapsule_ = false;
        if (IsTaskbarDocked() && !morphActive_) RenderLayered();
      }
      if (cb_.onHoverChanged) cb_.onHoverChanged(false);
      return 0;
    }

    case WM_LBUTTONUP: {
      if (!inContextMenu_ && GetCapture() == hwnd_) {
        const bool wasDragging = draggingActive_ || sm_.isDragging() || detachedFromTaskbarDuringDrag_;
        const bool wasDetachedFromTb = detachedFromTaskbarDuringDrag_;
        draggingActive_ = false;
        detachedFromTaskbarDuringDrag_ = false;
        ReleaseCapture();

        if (IsTaskbarDocked()) {
          sm_.CancelPointer();
          if (IsInlineSummaryActive() && cb_.onCardAction) {
            suppressedCardId_ = display_.card.cardId;
            cb_.onCardAction(display_.card.cardId, L"dismiss");
          }
          if (cb_.onExpandRequested) cb_.onExpandRequested();
          return 0;
        }

        POINT pt{};
        GetCursorPos(&pt);

        // Allow dropping any dragged capsule back onto the Windows taskbar to re-dock seamlessly.
        if (wasDragging) {
          TaskbarSlot tbProbe = QueryTaskbarSlot(false, followActiveMonitor_, hwnd_, peerPanelHwnd_);
          if (tbProbe.valid && tbProbe.visible && pt.y >= tbProbe.taskbarRect.top - 10) {
            const int tbMidX = (tbProbe.taskbarRect.left + tbProbe.taskbarRect.right) / 2;
            const bool dropRight = (pt.x >= tbMidX);
            sm_.CancelPointer();
            LockDockLocally(900);
            sm_.SetTaskbarDock(dropRight ? TaskbarDock::Right : TaskbarDock::Left);
            hoveredCapsule_ = false;
            StopMorphAnimation();
                      Reposition(followActiveMonitor_);
            const int winW = lastWinRect_.right - lastWinRect_.left;
            const int winH = lastWinRect_.bottom - lastWinRect_.top;
            const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
            lastRenderSig_ = BuildDisplaySignature(
                display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, IsIndicatorMode(), IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
            RenderLayered();
            EnsureAboveTaskbar();
            SyncCardPopup();
            if (cb_.onDockModeChanged) {
              cb_.onDockModeChanged(dropRight ? L"taskbar_right" : L"taskbar_left");
            }
            return 0;
          }
        }

        MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor_);
        PointerUpOutcome up = sm_.OnPointerUp(
            pt.x, pt.y,
            mon.monitorArea.left, mon.monitorArea.top,
            mon.monitorArea.right - mon.monitorArea.left,
            mon.monitorArea.bottom - mon.monitorArea.top);
        if (wasDetachedFromTb) {
          up.wasDrag = true;
          up.shouldExpand = false;
        }
        if (up.wasDrag) {
          LockDockLocally(900);
          Reposition(followActiveMonitor_);
          const int winW = lastWinRect_.right - lastWinRect_.left;
          const int winH = lastWinRect_.bottom - lastWinRect_.top;
          const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
          lastRenderSig_ = BuildDisplaySignature(
              display_, sm_.dockEdge(), sm_.taskbarDock(), effTheme, IsIndicatorMode(), IsInlineSummaryActive(), hoveredCapsule_, dpiScale_, winW, winH);
          if (!morphActive_) RenderLayered();
          SyncCardPopup();
          if (cb_.onAnchorChanged) cb_.onAnchorChanged(up.anchorXRatio, up.anchorYRatio);
          if (autoPeek_ && (IsTopDocked() || IsSideDocked())) {
            SetTimer(hwnd_, kPeekCollapseTimerId, kPeekCollapseDelayMs, nullptr);
          }
        } else if (up.shouldExpand) {
          if (cb_.onExpandRequested) cb_.onExpandRequested();
        }
      }
      return 0;
    }

    case WM_DPICHANGED: {
      const UINT newDpi = HIWORD(wParam);
      if (newDpi >= 72) {
        dpiScale_ = static_cast<float>(newDpi) / 96.0f;
        lastRenderSig_.clear();
        Reposition(followActiveMonitor_);
        if (lastShown_ && !morphActive_) RenderLayered();
      }
      return 0;
    }

    case WM_RBUTTONUP: {
      POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      ClientToScreen(hwnd_, &pt);
      ShowContextMenu(pt.x, pt.y);
      return 0;
    }
  }
  return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace agy
