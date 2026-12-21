#pragma once

#include <windows.h>
#include <cstdint>
#include <vector>

namespace agy {

enum class IslandMode {
  Collapsed = 0,  // State A: edge status capsule / indicator
  MicroCard = 1,  // State B: lightweight zero-focus card
  Expanded = 2,   // State C: interactive chat panel
  Pinned = 3      // State D: pinned chat panel (ignores external focus loss)
};

enum class DockEdge {
  Top = 0,
  Left = 1,
  Right = 2,
  Floating = 3,
};

enum class TaskbarDock {
  None = 0,
  Left = 1,
  Right = 2,
};

enum class CollapseReason {
  Escape = 0,
  CloseButton = 1,
  FocusLost = 2,
  HotkeyToggle = 3
};

struct CollapseOutcome {
  bool shouldCollapse = false;
  bool exitedSideDock = false;
  bool shouldRestorePrevFocus = false;
  HWND targetRestoreHwnd = nullptr;
};

struct PointerUpOutcome {
  bool wasDrag = false;
  bool shouldExpand = false;
  double anchorXRatio = 0.5;
  double anchorYRatio = 0.0;
};

/**
 * Pure state machine governing Island A/B/C/D transitions, click-vs-drag threshold (<5px),
 * and focus memory / exact focus restoration.
 */
class IslandStateMachine {
 public:
  IslandMode mode() const { return mode_; }
  bool isExpanded() const { return mode_ == IslandMode::Expanded || mode_ == IslandMode::Pinned; }
  bool isPinned() const { return mode_ == IslandMode::Pinned; }
  bool isSideDock() const { return sideDock_; }
  bool hasMicroCard() const { return hasMicroCard_; }
  double anchorXRatio() const { return anchorXRatio_; }
  double anchorYRatio() const { return anchorYRatio_; }
  DockEdge dockEdge() const;
  TaskbarDock taskbarDock() const { return taskbarDock_; }
  bool isTaskbarDocked() const { return taskbarDock_ != TaskbarDock::None; }
  bool isDragging() const { return dragging_; }
  HWND prevFocusHwnd() const { return prevFocusHwnd_; }

  void SetAnchorXRatio(double ratio);
  void SetAnchorYRatio(double ratio);
  void SetTaskbarDock(TaskbarDock dock) { taskbarDock_ = dock; }
  void SetHasMicroCard(bool active);
  void SetPinned(bool pinned);
  void SetSideDock(bool enabled);
  void CancelPointer() {
    pointerDown_ = false;
    dragging_ = false;
  }

  void BeginExpand(HWND prevHwnd, uint64_t nowMs);
  CollapseOutcome RequestCollapse(CollapseReason reason, uint64_t nowMs);

  void OnPointerDown(int screenX, int screenY, double currentAnchorXRatio, double currentAnchorYRatio = 0.0);
  bool OnPointerMove(int screenX, int screenY, int monitorLeft, int monitorTop, int monitorWidth, int monitorHeight, double& outAnchorX, double& outAnchorY);
  PointerUpOutcome OnPointerUp(int screenX, int screenY, int monitorLeft, int monitorTop, int monitorWidth, int monitorHeight);

 private:
  IslandMode mode_ = IslandMode::Collapsed;
  bool sideDock_ = false;
  bool hasMicroCard_ = false;
  double anchorXRatio_ = 0.5;
  double anchorYRatio_ = 0.0;
  TaskbarDock taskbarDock_ = TaskbarDock::None;
  HWND prevFocusHwnd_ = nullptr;
  uint64_t expandedAtMs_ = 0;

  bool pointerDown_ = false;
  bool dragging_ = false;
  int downX_ = 0;
  int downY_ = 0;
  double dragStartXRatio_ = 0.5;
  double dragStartYRatio_ = 0.0;
};

struct CardPopupPlacement {
  RECT rect{};
  int slideOffsetX = 0;  // initial entrance offset from final rect (pixels)
  int slideOffsetY = 0;
  int anchorEdge = 0;    // 0=bottom(above taskbar), 1=top(below top edge), 2=left(right of left edge), 3=right(left of right edge)
};

CardPopupPlacement ComputeCardPopupPlacement(
    const RECT& anchorRect,
    const RECT& workArea,
    DockEdge edge,
    TaskbarDock tbDock,
    int cardW,
    int cardH,
    int gapPx,
    int slidePx);

enum class QueueAlignMode {
  StartAligned = 0,  // Taskbar left: grows rightward from start edge
  EndAligned = 1,    // Taskbar right: grows leftward from end edge
  Centered = 2,      // Top/Left/Right edges: centered around shared anchor
};

/**
 * Compute per-capsule pixel offsets relative to each capsule's unqueued baseline position
 * so capsules docked in the same zone never overlap and neighbors smoothly yield on hover expansion.
 */
std::vector<int> ComputeQueueLayoutOffsets(
    const std::vector<int>& sizesPx,
    int gapPx,
    QueueAlignMode alignMode);

/**
 * Resolves 1D overlap among items on a shared edge (e.g., Top/Left/Right) using
 * minimum-displacement isotonic cluster packing:
 * - Far-apart items keep their exact desired center (offset = 0).
 * - Overlapping or touching items separate symmetrically around their mean center with gapPx spacing.
 */
std::vector<int> ResolveAxisCollisions(
    const std::vector<int>& desiredCentersPx,
    const std::vector<int>& sizesPx,
    int gapPx,
    int minBoundPx,
    int maxBoundPx);

}  // namespace agy
