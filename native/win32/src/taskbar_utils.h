#pragma once

#include <windows.h>
#include <utility>
#include <vector>

namespace agy {

struct TaskbarSlot {
  bool valid = false;
  bool visible = false;
  bool fellBackToOtherSide = false;
  HWND taskbarHwnd = nullptr;
  RECT taskbarRect{};
  RECT freeRect{};
  float dpiScale = 1.0f;
};

/**
 * Pure interval-subtraction helper (unit-tested):
 * Subtracts occupied [left, right] horizontal spans from [barLeft + edgePad, barRight - edgePad],
 * and selects the preferred left-most or right-most usable blank span (falling back to widest span).
 */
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
    bool* outFellBack = nullptr);

/**
 * Queries the active (or primary) Windows taskbar for a real-time unoccupied blank slot
 * using Windows UI Automation (cached) plus visible overlapping top-level window detection.
 */
TaskbarSlot QueryTaskbarSlot(
    bool preferRight,
    bool followActiveMonitor,
    HWND selfCapsule,
    HWND selfPanel,
    bool forceRefresh = false);

/**
 * Fast O(1) visibility check for the taskbar window (no UIA): handles auto-hide slide-out and hide.
 */
bool IsTaskbarCurrentlyVisibleOnScreen(HWND taskbarHwnd);

/**
 * Returns true if taskbarHwnd is currently above myHwnd in the Win32 Z-order.
 */
bool IsTaskbarAboveWindow(HWND taskbarHwnd, HWND myHwnd);

/**
 * Tightly pins myHwnd immediately above taskbarHwnd in Z-order without blindly jumping above
 * fullscreen apps or higher-Z system flyouts.
 */
void PinWindowJustAboveTaskbar(HWND taskbarHwnd, HWND myHwnd);

/**
 * Background MTA UIAutomation sampler for taskbar blank slots so UI thread QueryTaskbarSlot()
 * is an O(1) <1us memory snapshot read with zero cross-process COM blocking.
 */
void StartTaskbarSlotMonitor(HWND notifyHwnd, UINT notifyMsg);
void SetTaskbarSlotMonitorActive(bool active, bool followActiveMonitor);
void RequestTaskbarSlotRefreshNow();
void ShutdownTaskbarSlotMonitor();

}  // namespace agy
