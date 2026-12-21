#include "state_machine.h"

#include <algorithm>
#include <cmath>

namespace agy {
namespace {

constexpr double kMinAnchorRatio = 0.0;
constexpr double kMaxAnchorRatio = 1.0;
constexpr double kMinTopXRatio = 0.08;
constexpr double kMaxTopXRatio = 0.92;
constexpr double kMinSideYRatio = 0.08;
constexpr double kMaxSideYRatio = 0.86;
constexpr double kMinAnchorYRatio = 0.0;
constexpr double kMaxAnchorYRatio = 0.88;
constexpr double kTopMagneticSnapYRatio = 0.03;
constexpr double kSideMagneticSnapXRatio = 0.04;
constexpr int kDragThresholdPx = 5;
constexpr uint64_t kFocusLossGraceMs = 150;

double ClampRatio(double r) {
  return std::max(kMinAnchorRatio, std::min(kMaxAnchorRatio, r));
}

double ClampYRatio(double r) {
  return std::max(kMinAnchorYRatio, std::min(kMaxAnchorYRatio, r));
}

}  // namespace

DockEdge IslandStateMachine::dockEdge() const {
  if (anchorYRatio_ <= 0.001) return DockEdge::Top;
  if (anchorXRatio_ <= 0.001) return DockEdge::Left;
  if (anchorXRatio_ >= 0.999) return DockEdge::Right;
  return DockEdge::Floating;
}

void IslandStateMachine::SetAnchorXRatio(double ratio) {
  anchorXRatio_ = ClampRatio(ratio);
}

void IslandStateMachine::SetAnchorYRatio(double ratio) {
  anchorYRatio_ = ClampYRatio(ratio);
}

void IslandStateMachine::SetHasMicroCard(bool active) {
  hasMicroCard_ = active;
  if (!isExpanded()) {
    mode_ = hasMicroCard_ ? IslandMode::MicroCard : IslandMode::Collapsed;
  }
}

void IslandStateMachine::SetPinned(bool pinned) {
  if (!isExpanded()) return;
  mode_ = pinned ? IslandMode::Pinned : IslandMode::Expanded;
}

void IslandStateMachine::SetSideDock(bool enabled) {
  if (!enabled) {
    sideDock_ = false;
    return;
  }
  if (!isExpanded()) return;
  sideDock_ = true;
}

void IslandStateMachine::BeginExpand(HWND prevHwnd, uint64_t nowMs) {
  if (!isExpanded()) {
    prevFocusHwnd_ = prevHwnd;
    mode_ = IslandMode::Expanded;
    sideDock_ = false;
  }
  expandedAtMs_ = nowMs;
}

CollapseOutcome IslandStateMachine::RequestCollapse(CollapseReason reason, uint64_t nowMs) {
  CollapseOutcome out;
  if (!isExpanded()) {
    return out;
  }

  if (reason == CollapseReason::FocusLost) {
    // Side dock behaves as a side companion rail: never collapse on external focus loss,
    // without overwriting the user's explicit pin preference.
    if (mode_ == IslandMode::Pinned || sideDock_) {
      return out;
    }
    if (nowMs >= expandedAtMs_ && (nowMs - expandedAtMs_) < kFocusLossGraceMs) {
      return out;
    }
    out.shouldCollapse = true;
    // Focus already moved to whichever external window the user clicked; do not steal it back.
    out.shouldRestorePrevFocus = false;
  } else if (reason == CollapseReason::Escape && sideDock_) {
    // Layered Escape: first step exits temporary side dock back to compact island panel.
    sideDock_ = false;
    out.exitedSideDock = true;
    return out;
  } else {
    out.shouldCollapse = true;
    out.shouldRestorePrevFocus = (prevFocusHwnd_ != nullptr);
    out.targetRestoreHwnd = prevFocusHwnd_;
  }

  sideDock_ = false;
  mode_ = hasMicroCard_ ? IslandMode::MicroCard : IslandMode::Collapsed;
  prevFocusHwnd_ = nullptr;
  return out;
}

void IslandStateMachine::OnPointerDown(int screenX, int screenY, double currentAnchorXRatio, double currentAnchorYRatio) {
  pointerDown_ = true;
  dragging_ = false;
  downX_ = screenX;
  downY_ = screenY;
  dragStartXRatio_ = ClampRatio(currentAnchorXRatio);
  dragStartYRatio_ = ClampYRatio(currentAnchorYRatio);
}

bool IslandStateMachine::OnPointerMove(
    int screenX, int screenY, int monitorLeft, int monitorTop, int monitorWidth, int monitorHeight, double& outAnchorX, double& outAnchorY) {
  if (!pointerDown_ || monitorWidth <= 0 || monitorHeight <= 0) return false;
  const int dx = screenX - downX_;
  const int dy = screenY - downY_;
  if (!dragging_) {
    if (std::abs(dx) < kDragThresholdPx && std::abs(dy) < kDragThresholdPx) {
      return false;
    }
    dragging_ = true;
  }
  (void)monitorLeft;
  (void)monitorTop;
  const double deltaX = static_cast<double>(dx) / static_cast<double>(monitorWidth);
  const double deltaY = static_cast<double>(dy) / static_cast<double>(monitorHeight);
  const double rawX = ClampRatio(dragStartXRatio_ + deltaX);
  const double rawY = ClampYRatio(dragStartYRatio_ + deltaY);

  if (rawY < kTopMagneticSnapYRatio) {
    // Magnetic snap to top edge; clamp X to stay clear of window close/system buttons.
    anchorYRatio_ = 0.0;
    anchorXRatio_ = std::max(kMinTopXRatio, std::min(kMaxTopXRatio, rawX));
  } else if (rawX < kSideMagneticSnapXRatio) {
    // Magnetic snap to left vertical edge.
    anchorXRatio_ = 0.0;
    anchorYRatio_ = std::max(kMinSideYRatio, std::min(kMaxSideYRatio, rawY));
  } else if (rawX > (1.0 - kSideMagneticSnapXRatio)) {
    // Magnetic snap to right vertical edge.
    anchorXRatio_ = 1.0;
    anchorYRatio_ = std::max(kMinSideYRatio, std::min(kMaxSideYRatio, rawY));
  } else {
    anchorXRatio_ = std::max(0.06, std::min(0.94, rawX));
    anchorYRatio_ = rawY;
  }
  outAnchorX = anchorXRatio_;
  outAnchorY = anchorYRatio_;
  return true;
}

PointerUpOutcome IslandStateMachine::OnPointerUp(
    int screenX, int screenY, int monitorLeft, int monitorTop, int monitorWidth, int monitorHeight) {
  PointerUpOutcome out;
  if (!pointerDown_) return out;

  double updatedX = anchorXRatio_;
  double updatedY = anchorYRatio_;
  OnPointerMove(screenX, screenY, monitorLeft, monitorTop, monitorWidth, monitorHeight, updatedX, updatedY);

  out.wasDrag = dragging_;
  out.shouldExpand = !dragging_;
  out.anchorXRatio = anchorXRatio_;
  out.anchorYRatio = anchorYRatio_;

  pointerDown_ = false;
  dragging_ = false;
  return out;
}

CardPopupPlacement ComputeCardPopupPlacement(
    const RECT& anchorRect,
    const RECT& workArea,
    DockEdge edge,
    TaskbarDock tbDock,
    int cardW,
    int cardH,
    int gapPx,
    int slidePx) {
  CardPopupPlacement out{};
  const int margin = 8;
  const int minX = static_cast<int>(workArea.left) + margin;
  const int maxX = std::max(minX, static_cast<int>(workArea.right) - cardW - margin);
  const int minY = static_cast<int>(workArea.top) + margin;
  const int maxY = std::max(minY, static_cast<int>(workArea.bottom) - cardH - margin);
  const int anchorCx = (anchorRect.left + anchorRect.right) / 2;
  const int anchorCy = (anchorRect.top + anchorRect.bottom) / 2;

  int x = minX;
  int y = minY;
  if (tbDock != TaskbarDock::None) {
    // Float cleanly above the taskbar anchor, aligned to its outer edge.
    x = (tbDock == TaskbarDock::Right) ? (anchorRect.right - cardW) : anchorRect.left;
    y = anchorRect.top - cardH - gapPx;
    out.slideOffsetX = 0;
    out.slideOffsetY = slidePx;
    out.anchorEdge = 0;
  } else if (edge == DockEdge::Left) {
    // Emerge horizontally to the right of the left vertical bar without deforming the bar.
    x = anchorRect.right + gapPx;
    y = anchorCy - cardH / 2;
    out.slideOffsetX = -slidePx;
    out.slideOffsetY = 0;
    out.anchorEdge = 2;
  } else if (edge == DockEdge::Right) {
    // Emerge horizontally to the left of the right vertical bar without deforming the bar.
    x = anchorRect.left - cardW - gapPx;
    y = anchorCy - cardH / 2;
    out.slideOffsetX = slidePx;
    out.slideOffsetY = 0;
    out.anchorEdge = 3;
  } else {
    // Top or Floating: emerge cleanly below the top capsule/bar.
    x = anchorCx - cardW / 2;
    y = anchorRect.bottom + gapPx;
    if (y > maxY && (anchorRect.top - cardH - gapPx) >= minY) {
      y = anchorRect.top - cardH - gapPx;
      out.slideOffsetY = slidePx;
      out.anchorEdge = 0;
    } else {
      out.slideOffsetY = -slidePx;
      out.anchorEdge = 1;
    }
    out.slideOffsetX = 0;
  }

  x = std::clamp(x, minX, maxX);
  y = std::clamp(y, minY, maxY);
  out.rect = RECT{x, y, x + cardW, y + cardH};
  return out;
}

std::vector<int> ComputeQueueLayoutOffsets(
    const std::vector<int>& sizesPx,
    int gapPx,
    QueueAlignMode alignMode) {
  const size_t n = sizesPx.size();
  std::vector<int> offsets(n, 0);
  if (n <= 1) return offsets;

  const int safeGap = std::max(0, gapPx);
  int total = 0;
  for (size_t i = 0; i < n; ++i) {
    total += std::max(0, sizesPx[i]);
    if (i + 1 < n) total += safeGap;
  }

  int prefix = 0;
  for (size_t i = 0; i < n; ++i) {
    const int sz = std::max(0, sizesPx[i]);
    if (alignMode == QueueAlignMode::StartAligned) {
      offsets[i] = prefix;
    } else if (alignMode == QueueAlignMode::EndAligned) {
      offsets[i] = -prefix;
    } else {
      offsets[i] = prefix + sz / 2 - total / 2;
    }
    prefix += sz + safeGap;
  }
  return offsets;
}

std::vector<int> ResolveAxisCollisions(
    const std::vector<int>& desiredCentersPx,
    const std::vector<int>& sizesPx,
    int gapPx,
    int minBoundPx,
    int maxBoundPx) {
  const size_t n = desiredCentersPx.size();
  std::vector<int> resolved = desiredCentersPx;
  if (n == 0 || sizesPx.size() != n) return resolved;

  const int safeGap = std::max(0, gapPx);
  std::vector<size_t> order(n);
  for (size_t i = 0; i < n; ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&desiredCentersPx](size_t a, size_t b) {
    return desiredCentersPx[a] < desiredCentersPx[b];
  });

  struct Cluster {
    size_t start = 0;  // index into `order`
    size_t end = 0;    // inclusive index into `order`
    double totalSize = 0.0;
    double centerSum = 0.0;
    double left = 0.0;
    double right = 0.0;
  };

  auto computeBounds = [&](Cluster& c) {
    const double count = static_cast<double>(c.end - c.start + 1);
    const double idealCenter = c.centerSum / count;
    c.left = idealCenter - c.totalSize * 0.5;
    c.right = idealCenter + c.totalSize * 0.5;
    if (maxBoundPx > minBoundPx) {
      if (c.left < static_cast<double>(minBoundPx)) {
        c.left = static_cast<double>(minBoundPx);
        c.right = c.left + c.totalSize;
      }
      if (c.right > static_cast<double>(maxBoundPx)) {
        c.right = static_cast<double>(maxBoundPx);
        c.left = c.right - c.totalSize;
      }
      if (c.left < static_cast<double>(minBoundPx)) {
        c.left = static_cast<double>(minBoundPx);
        c.right = c.left + c.totalSize;
      }
    }
  };

  std::vector<Cluster> stack;
  stack.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    const size_t idx = order[i];
    Cluster c{};
    c.start = i;
    c.end = i;
    c.totalSize = static_cast<double>(std::max(0, sizesPx[idx]));
    c.centerSum = static_cast<double>(desiredCentersPx[idx]);
    computeBounds(c);
    stack.push_back(c);

    while (stack.size() >= 2) {
      Cluster& prev = stack[stack.size() - 2];
      const Cluster& curr = stack.back();
      if (prev.right + static_cast<double>(safeGap) > curr.left) {
        prev.end = curr.end;
        prev.totalSize += static_cast<double>(safeGap) + curr.totalSize;
        prev.centerSum += curr.centerSum;
        computeBounds(prev);
        stack.pop_back();
      } else {
        break;
      }
    }
  }

  for (const Cluster& c : stack) {
    double cursor = c.left;
    for (size_t i = c.start; i <= c.end; ++i) {
      const size_t idx = order[i];
      const double sz = static_cast<double>(std::max(0, sizesPx[idx]));
      resolved[idx] = static_cast<int>(std::lround(cursor + sz * 0.5));
      cursor += sz + static_cast<double>(safeGap);
    }
  }
  return resolved;
}

}  // namespace agy
