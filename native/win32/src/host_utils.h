#pragma once

#include <windows.h>
#include <string>

namespace agy {

struct MonitorInfoBox {
  RECT workArea{};
  RECT monitorArea{};
  float dpiScale = 1.0f;
};

struct WindowContextInfo {
  std::wstring title;
  std::wstring processName;
};

std::wstring Utf8ToWide(const std::string& str);
std::string WideToUtf8(const std::wstring& wstr);
std::wstring EscapeJsonWide(const std::wstring& s);
std::string EscapeJsonUtf8(const std::string& s);
std::string UrlEncodePathSegment(const std::string& s);

float GetMonitorDpiScale(HMONITOR hMon);
MonitorInfoBox GetTargetMonitor(bool followActiveMonitor);
bool IsFullscreenAppActive();
bool IsRectCoveringMonitor(
    const RECT& winRect,
    const RECT& monRect,
    const RECT& workRect,
    bool hasCaptionFrame);
bool IsFullscreenOnMonitor(HMONITOR targetMonitor, HWND selfCapsule, HWND selfPanel);
bool IsAntigravityForegroundWindow();
bool IsTrackablePrevWindow(HWND hwnd, HWND selfCapsule, HWND selfPanel);
WindowContextInfo CaptureWindowContext(HWND hwnd);
bool FocusAntigravityMainWindow();
bool OpenLocalFileOrReveal(const std::wstring& path, bool revealInExplorer);
void StartParentProcessWatcher(DWORD parentPid, HWND notifyHwnd, UINT quitMsg);

}  // namespace agy
