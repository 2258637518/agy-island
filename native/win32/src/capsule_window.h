#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "anim_pacer.h"
#include "card_popup_window.h"
#include "frame_conductor.h"
#include "host_utils.h"
#include "spring_solver.h"
#include "state_machine.h"
#include "taskbar_utils.h"
#include "theme_tokens.h"

namespace agy {

struct CapsuleDisplayState {
  std::wstring phase = L"idle";
  std::wstring phaseLabel = L"空闲";
  std::wstring convTitle = L"Agy Island";
  int stepDone = 0;
  int stepTotal = 0;
  MicroCardView card;
};

class CapsuleWindow {
 public:
  struct Callbacks {
    std::function<void()> onExpandRequested;
    std::function<void(double ratioX, double ratioY)> onAnchorChanged;
    std::function<void(const std::wstring& cardId, const std::wstring& actionId)> onCardAction;
    std::function<void()> onFocusHost;
    std::function<void()> onOpenSettings;
    std::function<void()> onResetCenter;
    std::function<void(bool enabled)> onToggleAutoPeek;
    std::function<void(const std::wstring& dockMode)> onDockModeChanged;
    std::function<void()> onQuit;
    std::function<void(bool hidden)> onFullscreenStateChanged;
    std::function<void()> onLayoutMetricsChanged;
    std::function<void(bool hovered)> onHoverChanged;
    std::function<void(bool nextPinned)> onTogglePinSatellite;
    std::function<void()> onCloseSatellite;
    std::function<void()> onResetToQueue;
    std::function<void()> onCreateDraftCapsule;
    std::function<void()> onContextMenuClosed;
  };

  explicit CapsuleWindow(IslandStateMachine& sm, Callbacks cb, bool isPrimary = true);
  ~CapsuleWindow();

  bool Create(HINSTANCE hInst);
  HWND hwnd() const { return hwnd_; }
  HWND cardPopupHwnd() const { return cardPopup_ ? cardPopup_->hwnd() : nullptr; }
  bool isPrimary() const { return isPrimary_; }
  float dpiScale() const { return dpiScale_; }
  const IslandStateMachine& stateMachine() const { return sm_; }

  void SetSatelliteMeta(bool isPinned, bool hasCustomDock, int orbitCount = 0);
  void SetQueueLayout(int offsetX, int offsetY, int peerCount);
  void SetExternalFullscreenHidden(bool hidden);
  void SetActiveExpanded(bool active);
  void EnsureTaskbarZOrderNow();
  bool IsInIndicatorMode() const { return IsIndicatorMode(); }
  int orbitCount() const { return orbitCount_; }
  void GetDesiredSizePx(int& outW, int& outH, int peerCountOverride = 0) const;
  bool IsDragging() const;
  bool IsDockLockedLocally() const;
  void LockDockLocally(uint64_t durationMs = 900);

  void UpdateDisplay(
      const CapsuleDisplayState& state,
      bool followActiveMonitor,
      bool fullscreenAutoHide,
      bool autoPeek = false);
  void Reposition(bool followActiveMonitor);
  void SetHiddenForExpandedOrFullscreen(bool hidden);
  void SetPeerPanelHwnd(HWND panelHwnd) { peerPanelHwnd_ = panelHwnd; }
  void SetVisualStyle(
      ThemeId theme,
      MotionTier motionTier,
      int animFps,
      const ThemeOverrides& overrides = {});
  RECT GetCurrentRect() const;

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
  static void CALLBACK WinEventProc(
      HWINEVENTHOOK hWinEventHook,
      DWORD event,
      HWND hwnd,
      LONG idObject,
      LONG idChild,
      DWORD dwEventThread,
      DWORD dwmsEventTime);
  LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

  void EnsureD2D();
  void ReleaseBrushes();
  void EnsureDibBuffer(int w, int h);
  void ReleaseDibBuffer();
  void RegisterAppBarNotification();
  void UnregisterAppBarNotification();
  bool IsTopDocked() const;
  bool IsSideDocked() const;
  bool IsTaskbarDocked() const;
  float CurrentTaskbarFreeWidthDip() const;
  bool IsTurnCompleteSuppressed() const;
  bool IsInlineSummaryActive() const;
  bool ShouldShowCardPopup() const;
  bool IsIndicatorMode() const;
  bool NeedsPulseAnimation() const;
  bool ComputeFullscreenHidden() const;
  D2D1_COLOR_F TargetPhaseColor(const OpticalThemePalette& pal) const;
  D2D1_COLOR_F CurrentPhaseColor(const OpticalThemePalette& pal) const;
  void UpdatePhaseColorTransition(const OpticalThemePalette& pal);
  void StartOrSnapRect(const RECT& nextRect, bool allowMorph);
  void TickFrame();
  void StopMorphAnimation();
  void SyncAnimPacer();
  void SyncFullscreenAndTaskbarFast(bool allowZFix);
  void SyncCardPopup();
  void EnsureAboveTaskbar();
  void EnsureMouseTracking();
  void RenderLayered();
  void ComputeWindowSize(int& outW, int& outH, int peerCountOverride = 0) const;
  void ShowContextMenu(int screenX, int screenY);

  IslandStateMachine& sm_;
  Callbacks cb_;
  bool isPrimary_ = true;
  bool isPinnedSatellite_ = false;
  bool hasCustomDock_ = false;
  int orbitCount_ = 0;
  int queueOffsetX_ = 0;
  int queueOffsetY_ = 0;
  int queuePeerCount_ = 1;
  bool draggingActive_ = false;
  bool detachedFromTaskbarDuringDrag_ = false;
  uint64_t dockLockUntilMs_ = 0;
  bool externalFullscreenHidden_ = false;
  HINSTANCE hInst_ = nullptr;
  HWND hwnd_ = nullptr;
  HWND peerPanelHwnd_ = nullptr;
  std::unique_ptr<CardPopupWindow> cardPopup_;
  HWINEVENTHOOK fgEventHook_ = nullptr;
  HWINEVENTHOOK locEventHook_ = nullptr;
  HWINEVENTHOOK showHideEventHook_ = nullptr;
  UINT taskbarCreatedMsg_ = 0;
  bool appBarRegistered_ = false;
  bool shellFullscreenHint_ = false;
  bool syncPosted_ = false;
  bool locDebouncePosted_ = false;
  bool locDebounceArmed_ = false;
  CapsuleDisplayState display_;
  std::wstring lastSeenCardId_;
  std::wstring suppressedCardId_;
  bool followActiveMonitor_ = true;
  bool fullscreenAutoHide_ = true;
  bool autoPeek_ = false;
  bool hiddenByPanel_ = false;
  bool activeExpanded_ = false;
  bool hiddenByFullscreen_ = false;
  bool hiddenByTaskbar_ = false;
  bool taskbarSpaceTight_ = false;
  bool hoveredCapsule_ = false;
  bool inContextMenu_ = false;
  TaskbarSlot lastTaskbarSlot_{};
  float dpiScale_ = 1.0f;
  bool trackingMouseLeave_ = false;

  ThemeId theme_ = ThemeId::Obsidian;
  ThemeOverrides themeOverrides_{};
  MotionTier motionTier_ = MotionTier::Spring;
  int animFps_ = 120;
  bool conductorSubscribed_ = false;

  // Smooth RGB phase color transition.
  bool phaseClrInit_ = false;
  bool phaseClrAnim_ = false;
  uint64_t phaseClrStartQpc_ = 0;
  D2D1_COLOR_F phaseClrFrom_{};
  D2D1_COLOR_F phaseClrTarget_{};

  // Smooth high-FPS velocity-preserving spring morphing between orb, capsule, inline summary, and edge bar.
  bool morphActive_ = false;
  SpringRect morphSpring_{};
  uint64_t lastTickQpc_ = 0;
  float smoothStepRatio_ = 0.0f;

  // Cached layout/state signature to avoid redundant redraws on periodic watch ticks.
  RECT lastWinRect_{};
  bool lastShown_ = false;
  bool lastPeek_ = false;
  bool hasRenderedOnce_ = false;
  std::wstring lastRenderSig_;

  // Reusable offscreen DIB for UpdateLayeredWindow.
  HDC memDc_ = nullptr;
  HBITMAP dib_ = nullptr;
  HGDIOBJ oldBmp_ = nullptr;
  int dibW_ = 0;
  int dibH_ = 0;

  ID2D1Factory* d2dFactory_ = nullptr;
  ID2D1DCRenderTarget* dcTarget_ = nullptr;
  ID2D1SolidColorBrush* bgBrush_ = nullptr;
  ID2D1SolidColorBrush* dynamicBrush_ = nullptr;
  ID2D1StrokeStyle* arcStrokeStyle_ = nullptr;
  ID2D1PathGeometry* spinArcGeo_ = nullptr;
  float cachedSpinR_ = 0.0f;
  ID2D1PathGeometry* stepArcGeo_ = nullptr;
  float cachedStepR_ = 0.0f;
  float cachedStepRatio_ = -1.0f;
  IDWriteFactory* dwriteFactory_ = nullptr;
  IDWriteTextFormat* fmtTitle_ = nullptr;
  IDWriteTextFormat* fmtBadge_ = nullptr;
};

}  // namespace agy
