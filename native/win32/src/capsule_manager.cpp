#include "capsule_manager.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace agy {
namespace {

constexpr size_t kHardMaxSatellites = 4;  // 1 primary + 4 satellites = 5 max total

enum class QueueZone {
  None = 0,
  TaskbarLeft = 1,
  TaskbarRight = 2,
  EdgeTop = 3,
  EdgeLeft = 4,
  EdgeRight = 5,
};

QueueZone ClassifyZone(const IslandStateMachine& sm) {
  if (sm.taskbarDock() == TaskbarDock::Left) return QueueZone::TaskbarLeft;
  if (sm.taskbarDock() == TaskbarDock::Right) return QueueZone::TaskbarRight;
  const DockEdge edge = sm.dockEdge();
  if (edge == DockEdge::Top) return QueueZone::EdgeTop;
  if (edge == DockEdge::Left) return QueueZone::EdgeLeft;
  if (edge == DockEdge::Right) return QueueZone::EdgeRight;
  return QueueZone::None;
}

}  // namespace

CapsuleManager::CapsuleManager(IslandStateMachine& primarySm, Callbacks cb)
    : primarySm_(primarySm), cb_(std::move(cb)) {}

CapsuleManager::~CapsuleManager() {
  hoverPill_.reset();
  satellites_.clear();
  primary_.reset();
}

bool CapsuleManager::Create(HINSTANCE hInst) {
  hInst_ = hInst;
  primary_ = std::make_unique<CapsuleWindow>(
      primarySm_,
      CapsuleWindow::Callbacks{
          .onExpandRequested = [this]() {
            if (cb_.onExpandCapsule) {
              cb_.onExpandCapsule("primary", "", GetPrimaryRect(), primarySm_.dockEdge(), primarySm_.taskbarDock());
            }
          },
          .onAnchorChanged = [this](double rx, double ry) {
            for (auto& sat : satellites_) {
              if (sat && !sat->hasCustomDock && sat->sm && sat->win && !sat->win->IsDockLockedLocally()) {
                sat->sm->SetTaskbarDock(primarySm_.taskbarDock());
                sat->sm->SetAnchorXRatio(primarySm_.anchorXRatio());
                sat->sm->SetAnchorYRatio(primarySm_.anchorYRatio());
                sat->win->Reposition(followActiveMonitor_);
              }
            }
            RelayoutQueues();
            if (cb_.onPrimaryAnchorChanged) cb_.onPrimaryAnchorChanged(rx, ry);
          },
          .onCardAction = [this](const std::wstring& cardId, const std::wstring& actionId) {
            if (cb_.onCardAction) cb_.onCardAction(cardId, actionId);
          },
          .onFocusHost = [this]() {
            if (cb_.onFocusHost) cb_.onFocusHost();
          },
          .onOpenSettings = [this]() {
            if (cb_.onOpenSettings) cb_.onOpenSettings();
          },
          .onResetCenter = [this]() {
            RelayoutQueues();
          },
          .onToggleAutoPeek = [this](bool enabled) {
            autoPeek_ = enabled;
            for (auto& sat : satellites_) {
              if (sat && sat->win) {
                sat->win->UpdateDisplay(sat->display, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
              }
            }
            RelayoutQueues();
            if (cb_.onToggleAutoPeek) cb_.onToggleAutoPeek(enabled);
          },
          .onDockModeChanged = [this](const std::wstring& mode) {
            for (auto& sat : satellites_) {
              if (sat && !sat->hasCustomDock && sat->sm && sat->win && !sat->win->IsDockLockedLocally()) {
                sat->sm->SetTaskbarDock(primarySm_.taskbarDock());
                sat->sm->SetAnchorXRatio(primarySm_.anchorXRatio());
                sat->sm->SetAnchorYRatio(primarySm_.anchorYRatio());
                sat->win->Reposition(followActiveMonitor_);
              }
            }
            RelayoutQueues();
            if (cb_.onPrimaryDockModeChanged) cb_.onPrimaryDockModeChanged(mode);
          },
          .onQuit = [this]() {
            if (cb_.onQuit) cb_.onQuit();
          },
          .onFullscreenStateChanged = [this](bool hidden) {
            BroadcastFullscreenHidden(hidden);
          },
          .onLayoutMetricsChanged = [this]() {
            RelayoutQueues();
          },
          .onHoverChanged = [this](bool hovered) {
            HandleHoverChanged("primary", hovered);
          },
          .onCreateDraftCapsule = [this]() {
            if (cb_.onCreateDraftCapsule) cb_.onCreateDraftCapsule();
          },
          .onContextMenuClosed = [this]() {
            EnsureAllTaskbarZOrder();
          },
      },
      /*isPrimary=*/true);

  if (!primary_->Create(hInst)) {
    return false;
  }
  primary_->SetPeerPanelHwnd(peerPanelHwnd_);
  primary_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
  hoverPill_ = std::make_unique<HoverPillWindow>();
  hoverPill_->Create(hInst);
  hoverPill_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
  return true;
}

void CapsuleManager::SetPeerPanelHwnd(HWND panelHwnd) {
  peerPanelHwnd_ = panelHwnd;
  if (primary_) primary_->SetPeerPanelHwnd(panelHwnd);
  for (auto& sat : satellites_) {
    if (sat && sat->win) sat->win->SetPeerPanelHwnd(panelHwnd);
  }
}

void CapsuleManager::SetVisualStyle(
    ThemeId theme,
    MotionTier motionTier,
    int animFps,
    const ThemeOverrides& overrides) {
  theme_ = theme;
  themeOverrides_ = overrides;
  motionTier_ = motionTier;
  animFps_ = animFps;
  if (primary_) primary_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
  for (auto& sat : satellites_) {
    if (sat && sat->win) sat->win->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
  }
  if (hoverPill_) hoverPill_->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
}

void CapsuleManager::SetExpandedSlots(const std::unordered_set<std::string>& slotIds) {
  expandedSlotIds_ = slotIds;
  if (!expandedSlotIds_.empty()) {
    HideHoverPill();
  }

  auto applyToWindow = [this](const std::string& id, CapsuleWindow* win) {
    if (!win) return;
    const bool isExpandedTarget = (expandedSlotIds_.count(id) > 0);
    const bool isTaskbar = win->stateMachine().isTaskbarDocked();
    // Keep all non-active capsules visible on screen; for taskbar capsules, keep even
    // expanded slots visible with an accent ring because panels float above the taskbar.
    win->SetHiddenForExpandedOrFullscreen(isExpandedTarget && !isTaskbar);
    win->SetActiveExpanded(isExpandedTarget && isTaskbar);
  };

  applyToWindow("primary", primary_.get());
  for (auto& sat : satellites_) {
    if (sat && sat->win) {
      applyToWindow(sat->slotId, sat->win.get());
    }
  }
  if (expandedSlotIds_.empty()) {
    RelayoutQueues();
  }
}

void CapsuleManager::EnsureAllTaskbarZOrder() {
  if (primary_) primary_->EnsureTaskbarZOrderNow();
  for (auto& sat : satellites_) {
    if (sat && sat->win) sat->win->EnsureTaskbarZOrderNow();
  }
}

bool CapsuleManager::HasAnyTaskbarDocked() const {
  if (primarySm_.isTaskbarDocked()) return true;
  for (const auto& sat : satellites_) {
    if (sat && sat->sm && sat->sm->isTaskbarDocked()) return true;
  }
  return false;
}

void CapsuleManager::OnTaskbarSlotChanged() {
  bool anyUpdated = false;
  if (primary_ && primarySm_.isTaskbarDocked()) {
    primary_->UpdateDisplay(primaryDisplay_, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
    anyUpdated = true;
  }
  for (auto& sat : satellites_) {
    if (sat && sat->sm && sat->win && sat->sm->isTaskbarDocked()) {
      sat->win->UpdateDisplay(sat->display, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
      anyUpdated = true;
    }
  }
  if (anyUpdated) {
    RelayoutQueues();
    EnsureAllTaskbarZOrder();
  }
}

void CapsuleManager::BroadcastFullscreenHidden(bool hidden) {
  lastFullscreenHidden_ = hidden;
  if (hidden) HideHoverPill();
  for (auto& sat : satellites_) {
    if (sat && sat->win) {
      sat->win->SetExternalFullscreenHidden(hidden);
    }
  }
}

void CapsuleManager::HideHoverPill() {
  hoverPillOwner_.clear();
  if (hoverPill_) hoverPill_->Hide();
}

void CapsuleManager::HandleHoverChanged(const std::string& slotId, bool hovered) {
  if (!hoverPill_) return;
  if (!hovered) {
    if (hoverPillOwner_ == slotId) {
      HideHoverPill();
    }
    return;
  }
  if (lastFullscreenHidden_) {
    HideHoverPill();
    return;
  }

  CapsuleWindow* win = nullptr;
  const CapsuleDisplayState* disp = nullptr;
  bool isPinned = false;
  int orbitCount = 0;

  if (slotId == "primary") {
    win = primary_.get();
    disp = &primaryDisplay_;
  } else if (SatelliteEntry* sat = FindSatellite(slotId)) {
    win = sat->win.get();
    disp = &sat->display;
    isPinned = sat->isPinned;
    orbitCount = win ? win->orbitCount() : 0;
  }

  if (!win || !disp || !win->stateMachine().isTaskbarDocked() || !win->IsInIndicatorMode()) {
    if (hoverPillOwner_ == slotId) HideHoverPill();
    return;
  }

  hoverPillOwner_ = slotId;
  hoverPill_->ShowAboveOrb(win->GetCurrentRect(), *disp, isPinned, orbitCount, win->dpiScale());
}

CapsuleManager::SatelliteEntry* CapsuleManager::FindSatellite(const std::string& slotId) {
  for (auto& sat : satellites_) {
    if (sat && sat->slotId == slotId) return sat.get();
  }
  return nullptr;
}

void CapsuleManager::ApplyDockToStateMachine(
    IslandStateMachine& sm,
    const std::string& dockMode,
    double ratioX,
    double ratioY) {
  if (dockMode == "taskbar_left") {
    sm.SetTaskbarDock(TaskbarDock::Left);
  } else if (dockMode == "taskbar_right") {
    sm.SetTaskbarDock(TaskbarDock::Right);
  } else {
    sm.SetTaskbarDock(TaskbarDock::None);
    sm.SetAnchorXRatio(ratioX);
    sm.SetAnchorYRatio(ratioY);
  }
}

void CapsuleManager::UpdatePrimaryOnly(
    const CapsuleDisplayState& display,
    bool followActiveMonitor,
    bool fullscreenAutoHide,
    bool autoPeek) {
  followActiveMonitor_ = followActiveMonitor;
  fullscreenAutoHide_ = fullscreenAutoHide;
  autoPeek_ = autoPeek;
  primaryDisplay_ = display;
  if (primary_) {
    primary_->UpdateDisplay(display, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
  }
  RelayoutQueues();
  if (hoverPillOwner_ == "primary") {
    HandleHoverChanged("primary", true);
  }
}

void CapsuleManager::SyncCapsules(
    const std::vector<CapsuleSlotSnapshot>& slots,
    bool followActiveMonitor,
    bool fullscreenAutoHide,
    bool autoPeek) {
  followActiveMonitor_ = followActiveMonitor;
  fullscreenAutoHide_ = fullscreenAutoHide;
  autoPeek_ = autoPeek;

  if (slots.empty()) return;

  // 1. Update primary capsule (index 0).
  primaryDisplay_ = slots[0].display;
  if (primary_) {
    primary_->UpdateDisplay(slots[0].display, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
  }

  // 2. Collect desired satellite slot IDs (capped at kHardMaxSatellites = 4 -> 5 total).
  std::vector<const CapsuleSlotSnapshot*> desiredSats;
  for (size_t i = 1; i < slots.size() && desiredSats.size() < kHardMaxSatellites; ++i) {
    if (slots[i].slotId.empty() || slots[i].slotId == "primary") continue;
    desiredSats.push_back(&slots[i]);
  }

  // 3. Remove satellites no longer present in state.
  satellites_.erase(
      std::remove_if(
          satellites_.begin(),
          satellites_.end(),
          [&desiredSats](const std::unique_ptr<SatelliteEntry>& sat) {
            if (!sat) return true;
            for (const auto* d : desiredSats) {
              if (d->slotId == sat->slotId) return false;
            }
            return true;
          }),
      satellites_.end());

  // 4. Create new satellites or update existing ones.
  for (const auto* spec : desiredSats) {
    SatelliteEntry* entry = FindSatellite(spec->slotId);
    const bool isPinned = (spec->kind == "pinned");
    if (!entry) {
      auto fresh = std::make_unique<SatelliteEntry>();
      fresh->slotId = spec->slotId;
      fresh->convId = spec->conversationId;
      fresh->isPinned = isPinned;
      fresh->hasCustomDock = spec->hasCustomDock;
      fresh->display = spec->display;
      fresh->sm = std::make_unique<IslandStateMachine>();

      if (spec->hasCustomDock) {
        ApplyDockToStateMachine(*fresh->sm, spec->dockMode, spec->anchorXRatio, spec->anchorYRatio);
      } else {
        // Inherit primary capsule's dock zone so new satellites join its queue neatly.
        fresh->sm->SetTaskbarDock(primarySm_.taskbarDock());
        fresh->sm->SetAnchorXRatio(primarySm_.anchorXRatio());
        fresh->sm->SetAnchorYRatio(primarySm_.anchorYRatio());
      }

      const std::string slotIdCopy = fresh->slotId;
      SatelliteEntry* rawPtr = fresh.get();
      fresh->win = std::make_unique<CapsuleWindow>(
          *fresh->sm,
          CapsuleWindow::Callbacks{
              .onExpandRequested = [this, rawPtr]() {
                if (cb_.onExpandCapsule && rawPtr && rawPtr->win && rawPtr->sm) {
                  cb_.onExpandCapsule(
                      rawPtr->slotId,
                      rawPtr->convId,
                      rawPtr->win->GetCurrentRect(),
                      rawPtr->sm->dockEdge(),
                      rawPtr->sm->taskbarDock());
                }
              },
              .onAnchorChanged = [this, slotIdCopy, rawPtr](double rx, double ry) {
                if (rawPtr) {
                  rawPtr->hasCustomDock = true;
                  if (rawPtr->win) rawPtr->win->SetSatelliteMeta(rawPtr->isPinned, true, rawPtr->win->orbitCount());
                }
                RelayoutQueues();
                if (cb_.onSatelliteDockChanged) {
                  cb_.onSatelliteDockChanged(slotIdCopy, L"edge", rx, ry, false);
                }
              },
              .onCardAction = [this](const std::wstring& cardId, const std::wstring& actionId) {
                if (cb_.onCardAction) cb_.onCardAction(cardId, actionId);
              },
              .onFocusHost = [this]() {
                if (cb_.onFocusHost) cb_.onFocusHost();
              },
              .onOpenSettings = [this]() {
                if (cb_.onOpenSettings) cb_.onOpenSettings();
              },
              .onToggleAutoPeek = [this](bool enabled) {
                if (cb_.onToggleAutoPeek) cb_.onToggleAutoPeek(enabled);
              },
              .onDockModeChanged = [this, slotIdCopy, rawPtr](const std::wstring& mode) {
                if (rawPtr) {
                  rawPtr->hasCustomDock = true;
                  if (rawPtr->win) rawPtr->win->SetSatelliteMeta(rawPtr->isPinned, true, rawPtr->win->orbitCount());
                }
                RelayoutQueues();
                if (cb_.onSatelliteDockChanged && rawPtr && rawPtr->sm) {
                  cb_.onSatelliteDockChanged(
                      slotIdCopy,
                      mode,
                      rawPtr->sm->anchorXRatio(),
                      rawPtr->sm->anchorYRatio(),
                      false);
                }
              },
              .onLayoutMetricsChanged = [this]() {
                RelayoutQueues();
              },
              .onHoverChanged = [this, slotIdCopy](bool hovered) {
                HandleHoverChanged(slotIdCopy, hovered);
              },
              .onTogglePinSatellite = [this, slotIdCopy](bool nextPinned) {
                if (cb_.onTogglePinSatellite) cb_.onTogglePinSatellite(slotIdCopy, nextPinned);
              },
              .onCloseSatellite = [this, slotIdCopy]() {
                if (hoverPillOwner_ == slotIdCopy) HideHoverPill();
                if (cb_.onCloseSatellite) cb_.onCloseSatellite(slotIdCopy);
              },
              .onResetToQueue = [this, slotIdCopy, rawPtr]() {
                if (rawPtr) {
                  rawPtr->hasCustomDock = false;
                  if (rawPtr->sm) {
                    rawPtr->sm->SetTaskbarDock(primarySm_.taskbarDock());
                    rawPtr->sm->SetAnchorXRatio(primarySm_.anchorXRatio());
                    rawPtr->sm->SetAnchorYRatio(primarySm_.anchorYRatio());
                  }
                  if (rawPtr->win) rawPtr->win->SetSatelliteMeta(rawPtr->isPinned, false, rawPtr->win->orbitCount());
                }
                RelayoutQueues();
                if (cb_.onSatelliteDockChanged) {
                  cb_.onSatelliteDockChanged(slotIdCopy, L"", 0.5, 0.0, true);
                }
              },
              .onCreateDraftCapsule = [this]() {
                if (cb_.onCreateDraftCapsule) cb_.onCreateDraftCapsule();
              },
              .onContextMenuClosed = [this]() {
                EnsureAllTaskbarZOrder();
              },
          },
          /*isPrimary=*/false);

      fresh->win->SetPeerPanelHwnd(peerPanelHwnd_);
      fresh->win->SetVisualStyle(theme_, motionTier_, animFps_, themeOverrides_);
      fresh->win->SetSatelliteMeta(isPinned, spec->hasCustomDock);
      fresh->win->SetExternalFullscreenHidden(lastFullscreenHidden_);
      if (fresh->win->Create(hInst_)) {
        const bool isExpandedTarget = (expandedSlotIds_.count(fresh->slotId) > 0);
        const bool isTaskbar = fresh->sm->isTaskbarDocked();
        fresh->win->SetHiddenForExpandedOrFullscreen(isExpandedTarget && !isTaskbar);
        fresh->win->SetActiveExpanded(isExpandedTarget && isTaskbar);
        fresh->win->UpdateDisplay(fresh->display, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
        satellites_.push_back(std::move(fresh));
      }
    } else {
      entry->convId = spec->conversationId;
      entry->isPinned = isPinned;
      entry->display = spec->display;
      const bool dockLocked = (entry->win && entry->win->IsDockLockedLocally());
      const bool primaryDragging = (primary_ && primary_->IsDragging());
      if (!dockLocked) {
        entry->hasCustomDock = spec->hasCustomDock;
        if (spec->hasCustomDock) {
          ApplyDockToStateMachine(*entry->sm, spec->dockMode, spec->anchorXRatio, spec->anchorYRatio);
        } else if (!primaryDragging) {
          entry->sm->SetTaskbarDock(primarySm_.taskbarDock());
          entry->sm->SetAnchorXRatio(primarySm_.anchorXRatio());
          entry->sm->SetAnchorYRatio(primarySm_.anchorYRatio());
        }
      }
      if (entry->win) {
        entry->win->SetSatelliteMeta(isPinned, entry->hasCustomDock, entry->win->orbitCount());
        entry->win->UpdateDisplay(entry->display, followActiveMonitor_, fullscreenAutoHide_, autoPeek_);
      }
    }
  }

  // 5. Assign 1..4 orbital micro-satellite counts strictly matching satellite order (primary = 0).
  for (size_t i = 0; i < satellites_.size(); ++i) {
    auto& sat = satellites_[i];
    if (sat && sat->win) {
      sat->win->SetSatelliteMeta(sat->isPinned, sat->hasCustomDock, static_cast<int>(i + 1));
    }
  }

  RelayoutQueues();

  if (!hoverPillOwner_.empty()) {
    if (hoverPillOwner_ == "primary" || FindSatellite(hoverPillOwner_) != nullptr) {
      HandleHoverChanged(hoverPillOwner_, true);
    } else {
      HideHoverPill();
    }
  }
}

void CapsuleManager::RelayoutQueues() {
  if (!primary_) return;

  struct QueueMember {
    CapsuleWindow* win = nullptr;
    const IslandStateMachine* sm = nullptr;
    QueueZone zone = QueueZone::None;
  };

  std::vector<QueueMember> allMembers;
  if (!primary_->IsDragging()) {
    allMembers.push_back(QueueMember{primary_.get(), &primarySm_, ClassifyZone(primarySm_)});
  }
  for (auto& sat : satellites_) {
    if (!sat || !sat->win || !sat->sm) continue;
    if (sat->win->IsDragging()) continue;
    allMembers.push_back(QueueMember{sat->win.get(), sat->sm.get(), ClassifyZone(*sat->sm)});
  }

  std::unordered_map<int, std::vector<QueueMember>> groups;
  for (const auto& m : allMembers) {
    if (m.zone == QueueZone::None) {
      m.win->SetQueueLayout(0, 0, 1);
      continue;
    }
    groups[static_cast<int>(m.zone)].push_back(m);
  }

  const MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor_);
  const int monW = std::max(1L, mon.monitorArea.right - mon.monitorArea.left);
  const int monH = std::max(1L, mon.monitorArea.bottom - mon.monitorArea.top);

  for (auto& kv : groups) {
    const QueueZone zone = static_cast<QueueZone>(kv.first);
    auto& members = kv.second;
    const int peerCount = static_cast<int>(members.size());
    if (peerCount <= 1) {
      if (peerCount == 1) members[0].win->SetQueueLayout(0, 0, 1);
      continue;
    }

    const float scale = std::max(1.0f, members[0].win->dpiScale());
    if (zone == QueueZone::TaskbarLeft || zone == QueueZone::TaskbarRight) {
      const QueueAlignMode align = (zone == QueueZone::TaskbarLeft)
          ? QueueAlignMode::StartAligned
          : QueueAlignMode::EndAligned;
      std::vector<int> sizesPx;
      sizesPx.reserve(members.size());
      for (const auto& m : members) {
        int cw = 0;
        int ch = 0;
        m.win->GetDesiredSizePx(cw, ch, peerCount);
        sizesPx.push_back(cw);
      }
      const int gapPx = std::max(4, static_cast<int>(std::lround(6.0f * scale)));
      const std::vector<int> offsets = ComputeQueueLayoutOffsets(sizesPx, gapPx, align);
      for (size_t i = 0; i < members.size(); ++i) {
        members[i].win->SetQueueLayout(offsets[i], 0, peerCount);
      }
      continue;
    }

    // EdgeTop / EdgeLeft / EdgeRight:
    // Use 1D minimum-displacement collision separation across ALL capsules on this edge
    // (including manually moved / custom-docked ones). Far-apart capsules keep offset=0;
    // overlapping or co-docked capsules separate cleanly with 8 DIP spacing.
    const bool isVertical = (zone == QueueZone::EdgeLeft || zone == QueueZone::EdgeRight);
    const int gapPx = std::max(4, static_cast<int>(std::lround(8.0f * scale)));
    const int minBound = isVertical ? static_cast<int>(mon.monitorArea.top + 16) : static_cast<int>(mon.monitorArea.left + 8);
    const int maxBound = isVertical ? static_cast<int>(mon.workArea.bottom - 16) : static_cast<int>(mon.monitorArea.right - 8);

    std::vector<int> desiredCenters;
    std::vector<int> singleSizes;
    desiredCenters.reserve(members.size());
    singleSizes.reserve(members.size());
    for (const auto& m : members) {
      int cw = 0;
      int ch = 0;
      m.win->GetDesiredSizePx(cw, ch, 1);
      singleSizes.push_back(isVertical ? ch : cw);
      if (isVertical) {
        desiredCenters.push_back(
            static_cast<int>(mon.monitorArea.top) +
            static_cast<int>(std::lround(static_cast<double>(monH) * m.sm->anchorYRatio())));
      } else {
        desiredCenters.push_back(
            static_cast<int>(mon.monitorArea.left) +
            static_cast<int>(std::lround(static_cast<double>(monW) * m.sm->anchorXRatio())));
      }
    }

    const std::vector<int> probeResolved =
        ResolveAxisCollisions(desiredCenters, singleSizes, gapPx, minBound, maxBound);

    std::vector<int> effPeers(members.size(), 1);
    std::vector<int> finalSizes(members.size(), 0);
    bool anyCollision = false;
    for (size_t i = 0; i < members.size(); ++i) {
      if (probeResolved[i] != desiredCenters[i]) {
        effPeers[i] = peerCount;
        anyCollision = true;
      }
      int cw = 0;
      int ch = 0;
      members[i].win->GetDesiredSizePx(cw, ch, effPeers[i]);
      finalSizes[i] = isVertical ? ch : cw;
    }

    const std::vector<int> resolved = anyCollision
        ? ResolveAxisCollisions(desiredCenters, finalSizes, gapPx, minBound, maxBound)
        : probeResolved;

    for (size_t i = 0; i < members.size(); ++i) {
      const int delta = resolved[i] - desiredCenters[i];
      if (isVertical) {
        members[i].win->SetQueueLayout(0, delta, effPeers[i]);
      } else {
        members[i].win->SetQueueLayout(delta, 0, effPeers[i]);
      }
    }
  }
}

bool CapsuleManager::IsPrimaryDockLocked() const {
  return primary_ && primary_->IsDockLockedLocally();
}

RECT CapsuleManager::GetPrimaryRect() const {
  return primary_ ? primary_->GetCurrentRect() : RECT{};
}

RECT CapsuleManager::GetSlotRect(const std::string& slotId) const {
  if (slotId.empty() || slotId == "primary") {
    return GetPrimaryRect();
  }
  for (const auto& sat : satellites_) {
    if (sat && sat->slotId == slotId && sat->win) {
      return sat->win->GetCurrentRect();
    }
  }
  return GetPrimaryRect();
}

bool CapsuleManager::GetSlotDockInfo(const std::string& slotId, DockEdge& outEdge, TaskbarDock& outTb) const {
  if (slotId.empty() || slotId == "primary") {
    outEdge = primarySm_.dockEdge();
    outTb = primarySm_.taskbarDock();
    return true;
  }
  for (const auto& sat : satellites_) {
    if (sat && sat->slotId == slotId && sat->sm) {
      outEdge = sat->sm->dockEdge();
      outTb = sat->sm->taskbarDock();
      return true;
    }
  }
  outEdge = primarySm_.dockEdge();
  outTb = primarySm_.taskbarDock();
  return false;
}

std::vector<HWND> CapsuleManager::CollectAllOverlayHwnds() const {
  std::vector<HWND> out;
  if (primary_) {
    if (primary_->hwnd()) out.push_back(primary_->hwnd());
    if (HWND cardHwnd = primary_->cardPopupHwnd()) out.push_back(cardHwnd);
  }
  for (const auto& sat : satellites_) {
    if (sat && sat->win) {
      if (sat->win->hwnd()) out.push_back(sat->win->hwnd());
      if (HWND cardHwnd = sat->win->cardPopupHwnd()) out.push_back(cardHwnd);
    }
  }
  if (hoverPill_ && hoverPill_->hwnd()) {
    out.push_back(hoverPill_->hwnd());
  }
  return out;
}

}  // namespace agy
