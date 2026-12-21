#include "taskbar_utils.h"

#include <objbase.h>
#include <ole2.h>
#include <shellapi.h>
#include <uiautomation.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "host_utils.h"

namespace agy {
namespace {

struct SecondaryTaskbarSearch {
  HMONITOR targetMon = nullptr;
  HWND found = nullptr;
};

BOOL CALLBACK EnumSecondaryTaskbarProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = reinterpret_cast<SecondaryTaskbarSearch*>(lParam);
  if (!IsWindowVisible(hwnd)) return TRUE;
  wchar_t cls[64]{};
  if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
    if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == ctx->targetMon) {
      ctx->found = hwnd;
      return FALSE;
    }
  }
  return TRUE;
}

HWND FindTaskbarForMonitor(HMONITOR targetMon) {
  HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
  if (primary && targetMon && MonitorFromWindow(primary, MONITOR_DEFAULTTONEAREST) == targetMon) {
    return primary;
  }
  if (targetMon) {
    SecondaryTaskbarSearch search{targetMon, nullptr};
    EnumWindows(EnumSecondaryTaskbarProc, reinterpret_cast<LPARAM>(&search));
    if (search.found) return search.found;
  }
  return primary;
}

bool IsTaskbarCenteredFromRegistry() {
  HKEY hKey = nullptr;
  DWORD val = 1;  // Windows 11 defaults to centered taskbar
  DWORD size = sizeof(val);
  if (RegOpenKeyExW(
          HKEY_CURRENT_USER,
          L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
          0,
          KEY_READ,
          &hKey) == ERROR_SUCCESS) {
    RegQueryValueExW(hKey, L"TaskbarAl", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &size);
    RegCloseKey(hKey);
  }
  return val != 0;
}

struct OverlapScanCtx {
  RECT tbRect{};
  int tbHeight = 0;
  int maxThirdPartyWidth = 0;
  HWND selfCapsule = nullptr;
  HWND selfPanel = nullptr;
  HWND taskbarHwnd = nullptr;
  std::vector<std::pair<int, int>>* occupied = nullptr;
};

BOOL CALLBACK EnumTaskbarOverlayProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = reinterpret_cast<OverlapScanCtx*>(lParam);
  if (!hwnd || hwnd == ctx->selfCapsule || hwnd == ctx->selfPanel || hwnd == ctx->taskbarHwnd) {
    return TRUE;
  }
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

  // Exclude all windows owned by our own Agy Island process (sibling capsules, cards, panel)
  // so multi-capsule taskbar slots never detect each other as third-party obstacles.
  DWORD ownerPid = 0;
  GetWindowThreadProcessId(hwnd, &ownerPid);
  if (ownerPid == GetCurrentProcessId()) {
    return TRUE;
  }

  wchar_t cls[64]{};
  if (GetClassNameW(hwnd, cls, 64) > 0) {
    if (wcscmp(cls, L"Shell_TrayWnd") == 0 ||
        wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"Progman") == 0 ||
        wcscmp(cls, L"WorkerW") == 0) {
      return TRUE;
    }
  }

  RECT rc{};
  if (!GetWindowRect(hwnd, &rc)) return TRUE;
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  if (w < 12 || h < 12) return TRUE;
  if (w > ctx->maxThirdPartyWidth || h > ctx->tbHeight + 18) return TRUE;

  const int overlapTop = std::max(rc.top, ctx->tbRect.top);
  const int overlapBottom = std::min(rc.bottom, ctx->tbRect.bottom);
  if (overlapBottom - overlapTop < std::max(10, h / 2)) return TRUE;

  const int overlapLeft = std::max(rc.left, ctx->tbRect.left);
  const int overlapRight = std::min(rc.right, ctx->tbRect.right);
  if (overlapRight > overlapLeft) {
    ctx->occupied->emplace_back(overlapLeft, overlapRight);
  }
  return TRUE;
}

IUIAutomation* GetCachedUia() {
  static IUIAutomation* sUia = nullptr;
  static bool sAttempted = false;
  if (!sAttempted) {
    sAttempted = true;
    CoCreateInstance(
        CLSID_CUIAutomation,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&sUia));
  }
  return sUia;
}

bool CollectUiaOccupiedSpansWith(IUIAutomation* uia, HWND taskbarHwnd, const RECT& tbRect, std::vector<std::pair<int, int>>& outOccupied) {
  if (!uia) return false;

  IUIAutomationElement* root = nullptr;
  if (FAILED(uia->ElementFromHandle(taskbarHwnd, &root)) || !root) {
    return false;
  }

  IUIAutomationCondition* trueCond = nullptr;
  IUIAutomationCacheRequest* cacheReq = nullptr;
  bool collectedAny = false;

  if (SUCCEEDED(uia->CreateTrueCondition(&trueCond)) && trueCond &&
      SUCCEEDED(uia->CreateCacheRequest(&cacheReq)) && cacheReq) {
    cacheReq->AddProperty(UIA_BoundingRectanglePropertyId);
    cacheReq->AddProperty(UIA_IsOffscreenPropertyId);
    cacheReq->AddProperty(UIA_ControlTypePropertyId);

    IUIAutomationElementArray* elems = nullptr;
    if (SUCCEEDED(root->FindAllBuildCache(TreeScope_Subtree, trueCond, cacheReq, &elems)) && elems) {
      int count = 0;
      elems->get_Length(&count);
      const int tbW = tbRect.right - tbRect.left;
      const int tbH = tbRect.bottom - tbRect.top;
      const int maxItemW = static_cast<int>(tbW * 0.44);

      for (int i = 0; i < count; ++i) {
        IUIAutomationElement* el = nullptr;
        if (FAILED(elems->GetElement(i, &el)) || !el) continue;

        BOOL offscreen = FALSE;
        el->get_CachedIsOffscreen(&offscreen);
        CONTROLTYPEID ctrlType = 0;
        el->get_CachedControlType(&ctrlType);

        // Ignore generic full-bar layout panes/groups; focus on interactive controls & visible icons.
        const bool isInteractiveLeaf =
            ctrlType == UIA_ButtonControlTypeId ||
            ctrlType == UIA_EditControlTypeId ||
            ctrlType == UIA_MenuItemControlTypeId ||
            ctrlType == UIA_ListItemControlTypeId ||
            ctrlType == UIA_TabItemControlTypeId ||
            ctrlType == UIA_HyperlinkControlTypeId ||
            ctrlType == UIA_TextControlTypeId ||
            ctrlType == UIA_ImageControlTypeId ||
            ctrlType == UIA_CheckBoxControlTypeId ||
            ctrlType == UIA_SplitButtonControlTypeId;

        if (!offscreen && isInteractiveLeaf) {
          RECT r{};
          if (SUCCEEDED(el->get_CachedBoundingRectangle(&r))) {
            const int w = r.right - r.left;
            const int h = r.bottom - r.top;
            if (w >= 8 && w <= maxItemW && h >= 8 && h <= tbH + 12 &&
                r.bottom > tbRect.top && r.top < tbRect.bottom &&
                r.right > tbRect.left && r.left < tbRect.right) {
              outOccupied.emplace_back(std::max(r.left, tbRect.left), std::min(r.right, tbRect.right));
              collectedAny = true;
            }
          }
        }
        el->Release();
      }
      elems->Release();
    }
  }

  if (cacheReq) cacheReq->Release();
  if (trueCond) trueCond->Release();
  root->Release();
  return collectedAny;
}

bool CollectUiaOccupiedSpans(HWND taskbarHwnd, const RECT& tbRect, std::vector<std::pair<int, int>>& outOccupied) {
  return CollectUiaOccupiedSpansWith(GetCachedUia(), taskbarHwnd, tbRect, outOccupied);
}

void CollectWin32FallbackSpans(HWND taskbarHwnd, const RECT& tbRect, std::vector<std::pair<int, int>>& outOccupied) {
  const int tbW = tbRect.right - tbRect.left;
  HWND tray = FindWindowExW(taskbarHwnd, nullptr, L"TrayNotifyWnd", nullptr);
  if (tray && IsWindowVisible(tray)) {
    RECT tr{};
    if (GetWindowRect(tray, &tr) && tr.right > tr.left) {
      outOccupied.emplace_back(tr.left, tr.right);
    }
  } else {
    outOccupied.emplace_back(tbRect.right - std::min(220, tbW / 5), tbRect.right);
  }

  if (IsTaskbarCenteredFromRegistry()) {
    const int centerReserve = std::max(260, static_cast<int>(tbW * 0.34));
    const int cx = (tbRect.left + tbRect.right) / 2;
    outOccupied.emplace_back(cx - centerReserve / 2, cx + centerReserve / 2);
  } else {
    outOccupied.emplace_back(tbRect.left, tbRect.left + static_cast<int>(tbW * 0.42));
  }
}

struct CachedQuery {
  uint64_t tickMs = 0;
  bool preferRight = false;
  HWND taskbarHwnd = nullptr;
  RECT taskbarRect{};
  TaskbarSlot slot;
};

struct MonitorSlotPair {
  TaskbarSlot left;
  TaskbarSlot right;
};

bool SlotVisuallyEqual(const TaskbarSlot& a, const TaskbarSlot& b) {
  return a.valid == b.valid &&
         a.visible == b.visible &&
         a.taskbarHwnd == b.taskbarHwnd &&
         EqualRect(&a.taskbarRect, &b.taskbarRect) &&
         EqualRect(&a.freeRect, &b.freeRect);
}

TaskbarSlot BuildSlotFromOccupied(
    HWND tbHwnd,
    const RECT& tbRect,
    float dpiScale,
    const std::vector<std::pair<int, int>>& occupied,
    bool preferRight) {
  TaskbarSlot out;
  out.taskbarHwnd = tbHwnd;
  out.taskbarRect = tbRect;
  out.dpiScale = dpiScale;
  out.valid = true;
  out.visible = true;

  const int edgePad = std::max(6, static_cast<int>(std::lround(8.0f * dpiScale)));
  const int itemPad = std::max(6, static_cast<int>(std::lround(8.0f * dpiScale)));
  const int minOrbPx = std::max(36, static_cast<int>(std::lround(40.0f * dpiScale)));

  int freeL = 0;
  int freeR = 0;
  bool fellBack = false;
  if (ComputeTaskbarFreeRect(tbRect.left, tbRect.right, occupied, preferRight, edgePad, itemPad, minOrbPx, freeL, freeR, &fellBack)) {
    out.freeRect = RECT{freeL, tbRect.top, freeR, tbRect.bottom};
    out.fellBackToOtherSide = fellBack;
  } else {
    out.valid = false;
    out.visible = false;
  }
  return out;
}

class TaskbarSlotMonitor {
 public:
  static TaskbarSlotMonitor& Instance() {
    static TaskbarSlotMonitor inst;
    return inst;
  }

  void Start(HWND notifyHwnd, UINT notifyMsg) {
    std::lock_guard<std::mutex> lock(mu_);
    notifyHwnd_ = notifyHwnd;
    notifyMsg_ = notifyMsg;
    if (started_) return;
    stop_ = false;
    started_ = true;
    worker_ = std::thread([this]() { RunLoop(); });
  }

  void SetActive(bool active, bool followActiveMonitor) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      const bool becameActive = (!active_ && active);
      active_ = active;
      followActiveMonitor_ = followActiveMonitor;
      if (becameActive) refreshRequested_ = true;
    }
    cv_.notify_one();
  }

  void RequestRefreshNow() {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!started_) return;
      refreshRequested_ = true;
    }
    cv_.notify_one();
  }

  void Shutdown() {
    std::thread toJoin;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!started_) return;
      stop_ = true;
      active_ = false;
      toJoin = std::move(worker_);
      started_ = false;
    }
    cv_.notify_all();
    if (toJoin.joinable()) {
      toJoin.join();
    }
  }

  bool IsRunning() const {
    std::lock_guard<std::mutex> lock(mu_);
    return started_;
  }

  bool TryGetCached(HWND tbHwnd, bool preferRight, TaskbarSlot& out) const {
    std::lock_guard<std::mutex> lock(snapMu_);
    auto it = snapshots_.find(reinterpret_cast<uintptr_t>(tbHwnd));
    if (it == snapshots_.end()) return false;
    out = preferRight ? it->second.right : it->second.left;
    return true;
  }

 private:
  TaskbarSlotMonitor() = default;
  ~TaskbarSlotMonitor() { Shutdown(); }

  void RunLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IUIAutomation* uia = nullptr;
    CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia));

    while (true) {
      bool follow = true;
      HWND notifyHwnd = nullptr;
      UINT notifyMsg = 0;
      {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this]() { return stop_ || active_; });
        if (stop_) break;
        if (!refreshRequested_) {
          cv_.wait_for(lock, std::chrono::milliseconds(1200), [this]() {
            return stop_ || !active_ || refreshRequested_;
          });
          if (stop_) break;
          if (!active_) continue;
        }
        refreshRequested_ = false;
        follow = followActiveMonitor_;
        notifyHwnd = notifyHwnd_;
        notifyMsg = notifyMsg_;
      }

      MonitorInfoBox mon = GetTargetMonitor(follow);
      POINT monCenter{(mon.monitorArea.left + mon.monitorArea.right) / 2,
                      (mon.monitorArea.top + mon.monitorArea.bottom) / 2};
      HMONITOR targetMon = MonitorFromPoint(monCenter, MONITOR_DEFAULTTOPRIMARY);
      HWND tbHwnd = FindTaskbarForMonitor(targetMon);
      if (!tbHwnd || !IsWindow(tbHwnd)) continue;

      RECT tbRect{};
      if (!GetWindowRect(tbHwnd, &tbRect)) continue;

      HMONITOR tbMon = MonitorFromWindow(tbHwnd, MONITOR_DEFAULTTONEAREST);
      const float dpiScale = GetMonitorDpiScale(tbMon);
      MONITORINFO mi{};
      mi.cbSize = sizeof(mi);
      if (!GetMonitorInfoW(tbMon, &mi)) continue;

      const int tbW = tbRect.right - tbRect.left;
      const int tbH = tbRect.bottom - tbRect.top;
      const bool isHorizontal = (tbW > tbH && tbH >= 24 && tbH <= 140);
      const bool onScreen =
          IsWindowVisible(tbHwnd) &&
          tbRect.top < (mi.rcMonitor.bottom - 4) &&
          tbRect.bottom > (mi.rcMonitor.top + 4);

      MonitorSlotPair pair{};
      if (!isHorizontal || !onScreen) {
        pair.left.taskbarHwnd = tbHwnd;
        pair.left.taskbarRect = tbRect;
        pair.left.dpiScale = dpiScale;
        pair.left.valid = isHorizontal;
        pair.left.visible = false;
        pair.right = pair.left;
      } else {
        std::vector<std::pair<int, int>> occupied;
        if (!CollectUiaOccupiedSpansWith(uia, tbHwnd, tbRect, occupied)) {
          CollectWin32FallbackSpans(tbHwnd, tbRect, occupied);
        }
        OverlapScanCtx scan{};
        scan.tbRect = tbRect;
        scan.tbHeight = tbH;
        scan.maxThirdPartyWidth = static_cast<int>(tbW * 0.45);
        scan.taskbarHwnd = tbHwnd;
        scan.occupied = &occupied;
        EnumWindows(EnumTaskbarOverlayProc, reinterpret_cast<LPARAM>(&scan));

        pair.left = BuildSlotFromOccupied(tbHwnd, tbRect, dpiScale, occupied, false);
        pair.right = BuildSlotFromOccupied(tbHwnd, tbRect, dpiScale, occupied, true);
      }

      bool changed = false;
      {
        std::lock_guard<std::mutex> lock(snapMu_);
        const uintptr_t key = reinterpret_cast<uintptr_t>(tbHwnd);
        auto it = snapshots_.find(key);
        if (it == snapshots_.end() ||
            !SlotVisuallyEqual(it->second.left, pair.left) ||
            !SlotVisuallyEqual(it->second.right, pair.right)) {
          snapshots_[key] = pair;
          changed = true;
        }
      }

      if (changed && notifyHwnd && notifyMsg && IsWindow(notifyHwnd)) {
        PostMessageW(notifyHwnd, notifyMsg, 0, 0);
      }
    }

    if (uia) uia->Release();
    if (SUCCEEDED(coHr)) CoUninitialize();
  }

  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool started_ = false;
  bool stop_ = false;
  bool active_ = false;
  bool followActiveMonitor_ = true;
  bool refreshRequested_ = false;
  HWND notifyHwnd_ = nullptr;
  UINT notifyMsg_ = 0;
  std::thread worker_;

  mutable std::mutex snapMu_;
  std::unordered_map<uintptr_t, MonitorSlotPair> snapshots_;
};

}  // namespace

bool ComputeTaskbarFreeRect(
    int barLeft,
    int barRight,
    const std::vector<std::pair<int, int>>& occupied,
    bool preferRight,
    int edgePadPx,
    int itemPadPx,
    int minWidthPx,
    int& outLeft,
    int& outRight,
    bool* outFellBack) {
  outLeft = 0;
  outRight = 0;
  if (outFellBack) *outFellBack = false;

  const int usableLeft = barLeft + edgePadPx;
  const int usableRight = barRight - edgePadPx;
  if (usableRight - usableLeft < minWidthPx) return false;

  std::vector<std::pair<int, int>> spans;
  spans.reserve(occupied.size());
  for (const auto& s : occupied) {
    int l = std::max(usableLeft, s.first - itemPadPx);
    int r = std::min(usableRight, s.second + itemPadPx);
    if (r > l) spans.emplace_back(l, r);
  }

  std::sort(spans.begin(), spans.end());
  std::vector<std::pair<int, int>> merged;
  for (const auto& s : spans) {
    if (merged.empty() || s.first > merged.back().second) {
      merged.push_back(s);
    } else {
      merged.back().second = std::max(merged.back().second, s.second);
    }
  }

  std::vector<std::pair<int, int>> freeSegs;
  int cursor = usableLeft;
  for (const auto& m : merged) {
    if (m.first - cursor >= minWidthPx) {
      freeSegs.emplace_back(cursor, m.first);
    }
    cursor = std::max(cursor, m.second);
  }
  if (usableRight - cursor >= minWidthPx) {
    freeSegs.emplace_back(cursor, usableRight);
  }

  if (freeSegs.empty()) return false;

  const int midX = (usableLeft + usableRight) / 2;
  if (!preferRight) {
    // Prefer the left-most usable gap in the left half of the taskbar (anchored to left vertex).
    for (const auto& seg : freeSegs) {
      if (seg.first < midX) {
        outLeft = seg.first;
        outRight = seg.second;
        return true;
      }
    }
  } else {
    // Prefer the right-most usable gap in the right half of the taskbar.
    for (auto it = freeSegs.rbegin(); it != freeSegs.rend(); ++it) {
      if (it->second > midX) {
        outLeft = it->first;
        outRight = it->second;
        return true;
      }
    }
  }

  // Fallback to widest available gap on the opposite side.
  auto best = std::max_element(
      freeSegs.begin(), freeSegs.end(),
      [](const auto& a, const auto& b) { return (a.second - a.first) < (b.second - b.first); });
  outLeft = best->first;
  outRight = best->second;
  if (outFellBack) *outFellBack = true;
  return true;
}

TaskbarSlot QueryTaskbarSlot(
    bool preferRight,
    bool followActiveMonitor,
    HWND selfCapsule,
    HWND selfPanel,
    bool forceRefresh) {
  static std::unordered_map<uint64_t, CachedQuery> sCaches;

  MonitorInfoBox mon = GetTargetMonitor(followActiveMonitor);
  POINT monCenter{(mon.monitorArea.left + mon.monitorArea.right) / 2,
                  (mon.monitorArea.top + mon.monitorArea.bottom) / 2};
  HMONITOR targetMon = MonitorFromPoint(monCenter, MONITOR_DEFAULTTOPRIMARY);
  HWND tbHwnd = FindTaskbarForMonitor(targetMon);
  if (!tbHwnd || !IsWindow(tbHwnd)) {
    return TaskbarSlot{};
  }

  RECT tbRect{};
  if (!GetWindowRect(tbHwnd, &tbRect)) {
    return TaskbarSlot{};
  }

  // Fast O(1) non-blocking memory snapshot path when background TaskbarSlotMonitor is active.
  auto& monitor = TaskbarSlotMonitor::Instance();
  if (monitor.IsRunning()) {
    if (forceRefresh) {
      monitor.RequestRefreshNow();
    }
    TaskbarSlot cached;
    if (monitor.TryGetCached(tbHwnd, preferRight, cached)) {
      return cached;
    }
    // Cold-start first frame before worker completes its first UIA scan:
    // compute fast Win32-only fallback (0 UIA blocking) and wake worker immediately.
    monitor.RequestRefreshNow();
    HMONITOR tbMon = MonitorFromWindow(tbHwnd, MONITOR_DEFAULTTONEAREST);
    const float dpiScale = GetMonitorDpiScale(tbMon);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(tbMon, &mi)) return TaskbarSlot{};
    const int tbW = tbRect.right - tbRect.left;
    const int tbH = tbRect.bottom - tbRect.top;
    const bool isHorizontal = (tbW > tbH && tbH >= 24 && tbH <= 140);
    const bool onScreen =
        IsWindowVisible(tbHwnd) &&
        tbRect.top < (mi.rcMonitor.bottom - 4) &&
        tbRect.bottom > (mi.rcMonitor.top + 4);
    if (!isHorizontal || !onScreen) {
      TaskbarSlot out;
      out.taskbarHwnd = tbHwnd;
      out.taskbarRect = tbRect;
      out.dpiScale = dpiScale;
      out.valid = isHorizontal;
      out.visible = false;
      return out;
    }
    std::vector<std::pair<int, int>> occupied;
    CollectWin32FallbackSpans(tbHwnd, tbRect, occupied);
    return BuildSlotFromOccupied(tbHwnd, tbRect, dpiScale, occupied, preferRight);
  }

  const uint64_t cacheKey = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tbHwnd)) << 1) |
      (preferRight ? 1ULL : 0ULL);
  const uint64_t nowMs = GetTickCount64();
  auto cacheIt = sCaches.find(cacheKey);
  if (!forceRefresh &&
      cacheIt != sCaches.end() &&
      cacheIt->second.slot.valid &&
      cacheIt->second.taskbarHwnd == tbHwnd &&
      EqualRect(&cacheIt->second.taskbarRect, &tbRect) &&
      (nowMs - cacheIt->second.tickMs) < 1500) {
    return cacheIt->second.slot;
  }

  TaskbarSlot out;
  out.taskbarHwnd = tbHwnd;
  out.taskbarRect = tbRect;

  HMONITOR tbMon = MonitorFromWindow(tbHwnd, MONITOR_DEFAULTTONEAREST);
  out.dpiScale = GetMonitorDpiScale(tbMon);

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(tbMon, &mi)) {
    return out;
  }

  const int tbW = tbRect.right - tbRect.left;
  const int tbH = tbRect.bottom - tbRect.top;
  const bool isHorizontal = (tbW > tbH && tbH >= 24 && tbH <= 140);
  const bool onScreen =
      IsWindowVisible(tbHwnd) &&
      tbRect.top < (mi.rcMonitor.bottom - 4) &&
      tbRect.bottom > (mi.rcMonitor.top + 4);

  out.valid = isHorizontal;
  out.visible = isHorizontal && onScreen;
  if (!out.visible) {
    sCaches[cacheKey] = CachedQuery{nowMs, preferRight, tbHwnd, tbRect, out};
    return out;
  }

  std::vector<std::pair<int, int>> occupied;
  const bool gotUia = CollectUiaOccupiedSpans(tbHwnd, tbRect, occupied);
  if (!gotUia) {
    CollectWin32FallbackSpans(tbHwnd, tbRect, occupied);
  }

  // Also avoid other visible third-party floating overlays sitting inside the taskbar strip.
  OverlapScanCtx scan{};
  scan.tbRect = tbRect;
  scan.tbHeight = tbH;
  scan.maxThirdPartyWidth = static_cast<int>(tbW * 0.45);
  scan.selfCapsule = selfCapsule;
  scan.selfPanel = selfPanel;
  scan.taskbarHwnd = tbHwnd;
  scan.occupied = &occupied;
  EnumWindows(EnumTaskbarOverlayProc, reinterpret_cast<LPARAM>(&scan));

  const int edgePad = std::max(6, static_cast<int>(std::lround(8.0f * out.dpiScale)));
  const int itemPad = std::max(6, static_cast<int>(std::lround(8.0f * out.dpiScale)));
  const int minOrbPx = std::max(36, static_cast<int>(std::lround(40.0f * out.dpiScale)));

  int freeL = 0;
  int freeR = 0;
  bool fellBack = false;
  if (ComputeTaskbarFreeRect(tbRect.left, tbRect.right, occupied, preferRight, edgePad, itemPad, minOrbPx, freeL, freeR, &fellBack)) {
    out.freeRect = RECT{freeL, tbRect.top, freeR, tbRect.bottom};
    out.fellBackToOtherSide = fellBack;
  } else {
    out.valid = false;
    out.visible = false;
  }

  sCaches[cacheKey] = CachedQuery{nowMs, preferRight, tbHwnd, tbRect, out};
  return out;
}

bool IsTaskbarCurrentlyVisibleOnScreen(HWND taskbarHwnd) {
  if (!taskbarHwnd || !IsWindow(taskbarHwnd) || !IsWindowVisible(taskbarHwnd)) {
    return false;
  }
  RECT tbRect{};
  if (!GetWindowRect(taskbarHwnd, &tbRect)) {
    return false;
  }
  HMONITOR mon = MonitorFromWindow(taskbarHwnd, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!mon || !GetMonitorInfoW(mon, &mi)) {
    return false;
  }
  return tbRect.top < (mi.rcMonitor.bottom - 4) &&
         tbRect.bottom > (mi.rcMonitor.top + 4) &&
         (tbRect.right - tbRect.left) > (tbRect.bottom - tbRect.top);
}

bool IsTaskbarAboveWindow(HWND taskbarHwnd, HWND myHwnd) {
  if (!taskbarHwnd || !myHwnd || !IsWindow(taskbarHwnd) || !IsWindow(myHwnd)) return false;
  HWND cur = GetWindow(myHwnd, GW_HWNDPREV);
  int steps = 0;
  while (cur && steps < 40) {
    if (cur == taskbarHwnd) return true;
    cur = GetWindow(cur, GW_HWNDPREV);
    ++steps;
  }
  return false;
}

void PinWindowJustAboveTaskbar(HWND taskbarHwnd, HWND myHwnd) {
  if (!taskbarHwnd || !myHwnd || !IsWindow(taskbarHwnd) || !IsWindow(myHwnd)) return;

  // Already sitting directly above Shell_TrayWnd -> zero Z-order churn.
  HWND aboveTb = GetWindow(taskbarHwnd, GW_HWNDPREV);
  if (aboveTb == myHwnd) {
    return;
  }

  // Place myHwnd strictly beneath whatever sits immediately above Shell_TrayWnd (e.g. a fullscreen
  // window or Start Menu), so fullscreen frames cover both taskbar and capsule on the exact same VSync.
  if (aboveTb && IsWindow(aboveTb)) {
    SetWindowPos(
        myHwnd, aboveTb, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!IsTaskbarAboveWindow(taskbarHwnd, myHwnd)) {
      return;
    }
  }

  // Fallback when aboveTb is null (taskbar is at Z-top) or belongs to a higher Win11 immersive Z-band.
  SetWindowPos(
      myHwnd, HWND_TOPMOST, 0, 0, 0, 0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void StartTaskbarSlotMonitor(HWND notifyHwnd, UINT notifyMsg) {
  TaskbarSlotMonitor::Instance().Start(notifyHwnd, notifyMsg);
}

void SetTaskbarSlotMonitorActive(bool active, bool followActiveMonitor) {
  TaskbarSlotMonitor::Instance().SetActive(active, followActiveMonitor);
}

void RequestTaskbarSlotRefreshNow() {
  TaskbarSlotMonitor::Instance().RequestRefreshNow();
}

void ShutdownTaskbarSlotMonitor() {
  TaskbarSlotMonitor::Instance().Shutdown();
}

}  // namespace agy
