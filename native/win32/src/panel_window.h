#pragma once

#include <windows.h>
#include <objbase.h>
#include <WebView2.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "anim_pacer.h"
#include "frame_conductor.h"
#include "host_utils.h"
#include "spring_solver.h"
#include "state_machine.h"
#include "theme_tokens.h"

namespace agy {

void ShutdownSharedWebViewEnvironment();

class PanelWindow {
 public:
  struct Callbacks {
    std::function<void(CollapseReason reason)> onCollapseRequested;
    std::function<void(bool pinned)> onPinnedChanged;
    std::function<void()> onFocusHost;
    std::function<void(int widthDip, int heightDip, double anchorXRatio, double anchorYRatio)> onGeometryChanged;
    std::function<void(bool requested, bool isToggle)> onSideDockToggleRequested;
    std::function<void(const std::wstring& edge, int widthDip, int heightDip)> onSideDockGeometryChanged;
    std::function<void()> onCollapseAnimationDone;
    std::function<void(const std::wstring& mode, const std::wstring& requestId)> onCaptureRequested;
  };

  PanelWindow(int port, std::string token, std::string slotId, IslandStateMachine& sm, Callbacks cb);
  ~PanelWindow();

  bool Create(HINSTANCE hInst);
  HWND hwnd() const { return hwnd_; }
  const std::string& slotId() const { return slotId_; }
  bool isUiOverlayOpen() const { return uiOverlayOpen_; }
  bool isCaptureInProgress() const { return captureInProgress_; }
  RECT GetCurrentRect() const;

  void SetConfiguredSize(int widthDip, int heightDip);
  void SetSideDockConfig(const std::wstring& edge, int widthDip, int heightDip);
  void SetAnimationFps(int fps);
  void SetVisualStyle(
      ThemeId theme,
      MotionTier motionTier,
      bool acrylicBackdrop,
      const ThemeOverrides& overrides = {});
  void ApplySideDock(bool enabled);
  bool isSideDock() const { return isSideDock_; }
  void ShowAndFocus(
      const std::wstring& expandMode,
      bool followActiveMonitor,
      float opacity,
      const WindowContextInfo& prevCtx,
      const RECT& startCapsuleRect,
      DockEdge anchorDockEdge,
      TaskbarDock anchorTaskbarDock,
      const std::vector<RECT>& avoidRects = {});
  void HideAndMaybeScheduleSuspend(const RECT& targetCapsuleRect);
  void NotifyHotkeyConflict(const std::wstring& msg);
  void OpenSettingsView();
  void ApplyOpacity(float opacity);
  void SetCaptureInProgress(bool active);
  void SendCaptureResult(
      const std::wstring& requestId,
      bool ok,
      const std::wstring& mode,
      const std::wstring& name,
      const std::wstring& label,
      const std::string& base64Png,
      const std::wstring& errorMsg);

 private:
  enum class AnimState {
    None,
    Expanding,
    Collapsing,
    SideDocking,
  };

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
  LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

  void InitWebView2();
  void ResizeWebView();
  RECT ComputeTargetRect(const std::wstring& expandMode, bool followActiveMonitor, float& outScale);
  RECT ComputeSideDockRect(float& outScale);
  void StartAnimation(AnimState mode, const RECT& fromRect, const RECT& toRect);
  void StopAnimation();
  void StepAnimation();
  void SuspendWebViewIfIdle();
  void ResumeWebViewIfNeeded();
  void SendFocusMessage();
  void SendSideDockState();
  void SendPanelMotionMessage(const wchar_t* type, const RECT& capsuleRect, const RECT& panelRect, bool useCssFade);
  void ApplyDwmBackdropAndTheme();
  void CommitCurrentGeometry();
  int HitTestBorder(POINT screenPt) const;

  int port_;
  std::string token_;
  std::string slotId_;
  IslandStateMachine& sm_;
  Callbacks cb_;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
  HWND hwnd_ = nullptr;
  bool webViewReady_ = false;
  bool webViewInitializing_ = false;
  bool isSuspended_ = false;
  bool pendingShowFocus_ = false;
  WindowContextInfo pendingPrevCtx_;
  RECT lastCapsuleRect_{};
  DockEdge anchorDockEdge_ = DockEdge::Top;
  TaskbarDock anchorTaskbarDock_ = TaskbarDock::None;
  bool keepOpaqueDuringAnim_ = false;
  bool useCssFadeDuringAnim_ = false;
  bool pendingEnterAnim_ = false;
  float pendingOriginX_ = 50.0f;
  float pendingOriginY_ = 0.0f;
  bool pendingCssFade_ = false;
  HBRUSH solidBgBrush_ = nullptr;
  uint32_t solidBgRgb_ = 0x151519;

  int configuredWidthDip_ = 560;
  int configuredHeightDip_ = 540;
  bool isSideDock_ = false;
  std::wstring sidePanelEdge_ = L"right";
  int sidePanelWidthDip_ = 560;
  int sidePanelHeightDip_ = 0;
  int animationFps_ = 120;
  ThemeId theme_ = ThemeId::Obsidian;
  ThemeOverrides themeOverrides_{};
  MotionTier motionTier_ = MotionTier::Spring;
  bool acrylicBackdrop_ = true;
  float targetOpacity_ = 1.0f;
  float currentDpiScale_ = 1.0f;
  bool currentFollowActive_ = true;
  std::wstring currentExpandMode_ = L"top_drop";
  bool userModifyingGeometry_ = false;
  bool captureInProgress_ = false;
  bool uiOverlayOpen_ = false;

  AnimState animState_ = AnimState::None;
  uint64_t animStartQpc_ = 0;
  uint64_t lastAnimQpc_ = 0;
  uint64_t qpcFreq_ = 1;
  double animDurationMs_ = 190.0;
  RECT animFromRect_{};
  RECT animToRect_{};
  SpringRect sideDockSpring_{};
  int animTargetW_ = 0;
  int animTargetH_ = 0;

  ICoreWebView2Environment* env_ = nullptr;
  ICoreWebView2Controller* controller_ = nullptr;
  ICoreWebView2* webview_ = nullptr;
};

}  // namespace agy
