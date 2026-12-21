#pragma once

#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "capsule_window.h"
#include "hover_pill_window.h"

namespace agy {

struct CapsuleSlotSnapshot {
  std::string slotId = "primary";
  std::string kind = "primary";  // "primary" | "auto" | "pinned"
  std::string conversationId;
  CapsuleDisplayState display;
  std::string dockMode = "edge";  // "edge" | "taskbar_left" | "taskbar_right"
  double anchorXRatio = 0.5;
  double anchorYRatio = 0.0;
  bool hasCustomDock = false;
};

/**
 * Coordinates 1 primary CapsuleWindow plus up to 4 satellite CapsuleWindows (max 5 total),
 * handles same-zone non-overlapping queue layout with live hover-yield offsets,
 * shares a single global fullscreen monitor, and routes clicks to the single shared PanelWindow.
 */
class CapsuleManager {
 public:
  struct Callbacks {
    std::function<void(
        const std::string& slotId,
        const std::string& convId,
        const RECT& anchorRect,
        DockEdge dockEdge,
        TaskbarDock tbDock)> onExpandCapsule;
    std::function<void(double ratioX, double ratioY)> onPrimaryAnchorChanged;
    std::function<void(const std::wstring& dockMode)> onPrimaryDockModeChanged;
    std::function<void(const std::wstring& cardId, const std::wstring& actionId)> onCardAction;
    std::function<void()> onFocusHost;
    std::function<void()> onOpenSettings;
    std::function<void(bool enabled)> onToggleAutoPeek;
    std::function<void()> onQuit;
    std::function<void(const std::string& slotId, bool nextPinned)> onTogglePinSatellite;
    std::function<void(const std::string& slotId)> onCloseSatellite;
    std::function<void()> onCreateDraftCapsule;
    std::function<void(const std::string& slotId, const std::wstring& dockMode, double ratioX, double ratioY, bool resetToQueue)>
        onSatelliteDockChanged;
  };

  CapsuleManager(IslandStateMachine& primarySm, Callbacks cb);
  ~CapsuleManager();

  bool Create(HINSTANCE hInst);
  void SetPeerPanelHwnd(HWND panelHwnd);
  void SetVisualStyle(ThemeId theme, MotionTier motionTier, int animFps, const ThemeOverrides& overrides = {});
  void SetExpandedSlots(const std::unordered_set<std::string>& slotIds);
  void EnsureAllTaskbarZOrder();
  bool HasAnyTaskbarDocked() const;
  void OnTaskbarSlotChanged();
  void SyncCapsules(
      const std::vector<CapsuleSlotSnapshot>& slots,
      bool followActiveMonitor,
      bool fullscreenAutoHide,
      bool autoPeek);
  void UpdatePrimaryOnly(
      const CapsuleDisplayState& display,
      bool followActiveMonitor,
      bool fullscreenAutoHide,
      bool autoPeek);
  void RelayoutQueues();
  bool IsPrimaryDockLocked() const;
  RECT GetPrimaryRect() const;
  RECT GetSlotRect(const std::string& slotId) const;
  bool GetSlotDockInfo(const std::string& slotId, DockEdge& outEdge, TaskbarDock& outTb) const;
  std::vector<HWND> CollectAllOverlayHwnds() const;
  HWND primaryHwnd() const { return primary_ ? primary_->hwnd() : nullptr; }

 private:
  struct SatelliteEntry {
    std::string slotId;
    std::string convId;
    bool isPinned = false;
    bool hasCustomDock = false;
    std::unique_ptr<IslandStateMachine> sm;
    std::unique_ptr<CapsuleWindow> win;
    CapsuleDisplayState display;
  };

  SatelliteEntry* FindSatellite(const std::string& slotId);
  void BroadcastFullscreenHidden(bool hidden);
  void HandleHoverChanged(const std::string& slotId, bool hovered);
  void HideHoverPill();
  void ApplyDockToStateMachine(
      IslandStateMachine& sm,
      const std::string& dockMode,
      double ratioX,
      double ratioY);

  IslandStateMachine& primarySm_;
  Callbacks cb_;
  HINSTANCE hInst_ = nullptr;
  HWND peerPanelHwnd_ = nullptr;

  ThemeId theme_ = ThemeId::Obsidian;
  ThemeOverrides themeOverrides_{};
  MotionTier motionTier_ = MotionTier::Spring;
  int animFps_ = 120;

  bool followActiveMonitor_ = true;
  bool fullscreenAutoHide_ = true;
  bool autoPeek_ = false;
  std::unordered_set<std::string> expandedSlotIds_;
  bool lastFullscreenHidden_ = false;

  std::unique_ptr<CapsuleWindow> primary_;
  CapsuleDisplayState primaryDisplay_;
  std::vector<std::unique_ptr<SatelliteEntry>> satellites_;
  std::unique_ptr<HoverPillWindow> hoverPill_;
  std::string hoverPillOwner_;
};

}  // namespace agy
