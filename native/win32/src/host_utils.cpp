#include "host_utils.h"

#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <thread>

namespace agy {
namespace {

std::wstring ToLower(std::wstring s) {
  for (wchar_t& ch : s) {
    if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
  }
  return s;
}

std::wstring GetProcessBaseName(DWORD pid) {
  if (pid == 0) return L"";
  HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!hProc) return L"";
  wchar_t pathBuf[MAX_PATH]{};
  DWORD size = MAX_PATH;
  std::wstring name;
  if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &size)) {
    std::wstring full(pathBuf, size);
    size_t pos = full.find_last_of(L"\\/");
    name = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
  }
  CloseHandle(hProc);
  return name;
}

struct FindHostCtx {
  HWND bestHwnd = nullptr;
};

BOOL CALLBACK EnumHostWindowProc(HWND hwnd, LPARAM lParam) {
  if (!IsWindowVisible(hwnd)) return TRUE;
  if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  const std::wstring procName = ToLower(GetProcessBaseName(pid));
  if (procName == L"antigravity.exe") {
    wchar_t title[256]{};
    GetWindowTextW(hwnd, title, 256);
    if (wcslen(title) > 0) {
      auto* ctx = reinterpret_cast<FindHostCtx*>(lParam);
      ctx->bestHwnd = hwnd;
      return FALSE;
    }
  }
  return TRUE;
}

}  // namespace

std::wstring Utf8ToWide(const std::string& str) {
  if (str.empty()) return L"";
  int needed = MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
  if (needed <= 0) return L"";
  std::wstring out(needed, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
  return out;
}

std::string WideToUtf8(const std::wstring& wstr) {
  if (wstr.empty()) return "";
  int needed = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return "";
  std::string out(needed, '\0');
  WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), out.data(), needed, nullptr, nullptr);
  return out;
}

float GetMonitorDpiScale(HMONITOR hMon) {
  using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  // Cache Shcore.dll lookup once per process instead of LoadLibrary/FreeLibrary per query.
  static const GetDpiForMonitorFn kGetDpiForMonitor = []() -> GetDpiForMonitorFn {
    HMODULE shcore = LoadLibraryW(L"Shcore.dll");
    if (!shcore) return nullptr;
    return reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
  }();

  if (hMon && kGetDpiForMonitor) {
    UINT dpiX = 96;
    UINT dpiY = 96;
    if (SUCCEEDED(kGetDpiForMonitor(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY))) {
      const float scale = static_cast<float>(dpiX) / 96.0f;
      if (scale >= 0.75f) return scale;
    }
  }
  return 1.0f;
}

MonitorInfoBox GetTargetMonitor(bool followActiveMonitor) {
  MonitorInfoBox box{};
  HMONITOR hMon = nullptr;
  if (followActiveMonitor) {
    HWND fg = GetForegroundWindow();
    if (fg) hMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
  }
  if (!hMon) {
    POINT origin{0, 0};
    hMon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  }

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (GetMonitorInfoW(hMon, &mi)) {
    box.monitorArea = mi.rcMonitor;
    box.workArea = mi.rcWork;
  } else {
    box.monitorArea = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    box.workArea = box.monitorArea;
  }

  box.dpiScale = GetMonitorDpiScale(hMon);
  return box;
}

bool IsFullscreenAppActive() {
  QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
  if (FAILED(SHQueryUserNotificationState(&state))) {
    return false;
  }
  return state == QUNS_BUSY ||
         state == QUNS_RUNNING_D3D_FULL_SCREEN ||
         state == QUNS_PRESENTATION_MODE;
}

bool IsRectCoveringMonitor(
    const RECT& winRect,
    const RECT& monRect,
    const RECT& workRect,
    bool hasCaptionFrame) {
  constexpr int kTol = 2;
  const bool coversAllEdges =
      winRect.left <= monRect.left + kTol &&
      winRect.top <= monRect.top + kTol &&
      winRect.right >= monRect.right - kTol &&
      winRect.bottom >= monRect.bottom - kTol;
  if (!coversAllEdges) return false;

  // If the taskbar reserves a real work-area strip (>= 12px on any edge),
  // a normal maximized window stops at workRect; covering full monRect guarantees fullscreen.
  const bool hasReservedTaskbarStrip =
      (workRect.left - monRect.left) >= 12 ||
      (workRect.top - monRect.top) >= 12 ||
      (monRect.right - workRect.right) >= 12 ||
      (monRect.bottom - workRect.bottom) >= 12;
  if (hasReservedTaskbarStrip) return true;

  // When taskbar auto-hide is enabled (workRect ~= monRect), only treat borderless/captionless windows
  // as fullscreen so normal maximized desktop windows do not falsely trigger fullscreen hide.
  return !hasCaptionFrame;
}

bool IsFullscreenOnMonitor(HMONITOR targetMonitor, HWND selfCapsule, HWND selfPanel) {
  HWND fg = GetForegroundWindow();
  if (fg && IsWindow(fg) && IsWindowVisible(fg) && !IsIconic(fg)) {
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid == GetCurrentProcessId()) return false;
    if (fg != selfCapsule && fg != selfPanel && !(selfPanel && IsChild(selfPanel, fg))) {
      wchar_t cls[128]{};
      GetClassNameW(fg, cls, 128);
      const std::wstring className(cls);
      const bool isDesktopOrShell =
          className == L"Progman" ||
          className == L"WorkerW" ||
          className == L"Shell_TrayWnd" ||
          className == L"Shell_SecondaryTrayWnd" ||
          className == L"Windows.UI.Core.CoreWindow";
      if (!isDesktopOrShell) {
        HMONITOR fgMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
        if (!targetMonitor || fgMon == targetMonitor) {
          MONITORINFO mi{};
          mi.cbSize = sizeof(mi);
          if (fgMon && GetMonitorInfoW(fgMon, &mi)) {
            RECT winRc{};
            if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &winRc, sizeof(winRc)))) {
              GetWindowRect(fg, &winRc);
            }
            const LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
            const bool hasCaptionFrame = ((style & WS_CAPTION) == WS_CAPTION) && ((style & WS_THICKFRAME) != 0);
            if (IsRectCoveringMonitor(winRc, mi.rcMonitor, mi.rcWork, hasCaptionFrame)) {
              return true;
            }
          }
        }
      }
    }
  }

  // Secondary check for exclusive Direct3D / presentation mode (scoped to targetMonitor when foreground exists).
  if (fg && targetMonitor) {
    HMONITOR fgMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    if (fgMon && fgMon != targetMonitor) {
      return false;
    }
  }
  return IsFullscreenAppActive();
}

bool IsAntigravityForegroundWindow() {
  HWND fg = GetForegroundWindow();
  if (!fg || !IsWindow(fg) || !IsWindowVisible(fg) || IsIconic(fg)) {
    return false;
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(fg, &pid);
  if (pid == 0) return false;
  return ToLower(GetProcessBaseName(pid)) == L"antigravity.exe";
}

bool IsTrackablePrevWindow(HWND hwnd, HWND selfCapsule, HWND selfPanel) {
  if (!hwnd || !IsWindow(hwnd)) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == GetCurrentProcessId()) return false;
  if (hwnd == selfCapsule || hwnd == selfPanel) return false;
  if (selfPanel && IsChild(selfPanel, hwnd)) return false;

  wchar_t cls[128]{};
  GetClassNameW(hwnd, cls, 128);
  std::wstring className(cls);
  if (className == L"Progman" ||
      className == L"WorkerW" ||
      className == L"Shell_TrayWnd" ||
      className == L"Shell_SecondaryTrayWnd") {
    return false;
  }
  return true;
}

WindowContextInfo CaptureWindowContext(HWND hwnd) {
  WindowContextInfo info;
  if (!hwnd || !IsWindow(hwnd)) return info;
  wchar_t titleBuf[256]{};
  GetWindowTextW(hwnd, titleBuf, 256);
  info.title = titleBuf;

  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  info.processName = GetProcessBaseName(pid);
  return info;
}

bool FocusAntigravityMainWindow() {
  FindHostCtx ctx{};
  EnumWindows(EnumHostWindowProc, reinterpret_cast<LPARAM>(&ctx));
  if (!ctx.bestHwnd) return false;

  if (IsIconic(ctx.bestHwnd)) {
    ShowWindow(ctx.bestHwnd, SW_RESTORE);
  }
  // Attach thread input briefly if foreground lock prevents direct SetForegroundWindow.
  HWND curFg = GetForegroundWindow();
  DWORD curTid = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
  DWORD myTid = GetCurrentThreadId();
  if (curTid && curTid != myTid) {
    AttachThreadInput(myTid, curTid, TRUE);
    SetForegroundWindow(ctx.bestHwnd);
    BringWindowToTop(ctx.bestHwnd);
    AttachThreadInput(myTid, curTid, FALSE);
  } else {
    SetForegroundWindow(ctx.bestHwnd);
    BringWindowToTop(ctx.bestHwnd);
  }
  return true;
}

std::wstring EscapeJsonWide(const std::wstring& s) {
  std::wstring out;
  out.reserve(s.size() + 8);
  for (wchar_t ch : s) {
    if (ch == L'\\') out += L"\\\\";
    else if (ch == L'"') out += L"\\\"";
    else if (ch == L'\n') out += L"\\n";
    else if (ch == L'\r') out += L"\\r";
    else if (ch == L'\t') out += L"\\t";
    else if (ch < 0x20) {
      wchar_t buf[8]{};
      swprintf_s(buf, L"\\u%04x", static_cast<unsigned int>(ch));
      out += buf;
    } else {
      out += ch;
    }
  }
  return out;
}

std::string EscapeJsonUtf8(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char ch : s) {
    if (ch == '\\') out += "\\\\";
    else if (ch == '"') out += "\\\"";
    else if (ch == '\n') out += "\\n";
    else if (ch == '\r') out += "\\r";
    else if (ch == '\t') out += "\\t";
    else if (ch < 0x20) {
      char buf[8]{};
      sprintf_s(buf, "\\u%04x", static_cast<unsigned int>(ch));
      out += buf;
    } else {
      out.push_back(static_cast<char>(ch));
    }
  }
  return out;
}

std::string UrlEncodePathSegment(const std::string& s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char ch : s) {
    const bool unreserved =
        (ch >= 'A' && ch <= 'Z') ||
        (ch >= 'a' && ch <= 'z') ||
        (ch >= '0' && ch <= '9') ||
        ch == '-' || ch == '_' || ch == '.' || ch == '~';
    if (unreserved) {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('%');
      out.push_back(kHex[(ch >> 4) & 0x0F]);
      out.push_back(kHex[ch & 0x0F]);
    }
  }
  return out;
}

bool IsExecutableOrScriptExtension(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  const size_t dot = path.find_last_of(L'.');
  if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
    return false;
  }
  const std::wstring ext = ToLower(path.substr(dot));
  static constexpr const wchar_t* kBlockedExts[] = {
      L".exe", L".msi", L".msp", L".bat", L".cmd", L".com", L".scr",
      L".ps1", L".psm1", L".vbs", L".vbe", L".js", L".jse", L".wsf",
      L".wsh", L".hta", L".lnk", L".pif", L".cpl", L".reg", L".jar",
      L".msc", L".dll", L".sys", L".ocx", L".appref-ms",
  };
  for (const wchar_t* blocked : kBlockedExts) {
    if (ext == blocked) return true;
  }
  return false;
}

bool OpenLocalFileOrReveal(const std::wstring& path, bool revealInExplorer) {
  if (path.empty() || path.size() > 32767) return false;
  if (path.find(L"://") != std::wstring::npos) return false;
  for (wchar_t ch : path) {
    if (ch < 0x20 || ch == L'"') return false;
  }

  std::wstring normalized = path;
  for (wchar_t& ch : normalized) {
    if (ch == L'/') ch = L'\\';
  }
  DWORD attrs = GetFileAttributesW(normalized.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) return false;

  const bool isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
  // Downgrade executable/script types to Explorer selection to prevent indirect prompt-injection launch.
  const bool forceReveal = !isDir && (revealInExplorer || IsExecutableOrScriptExtension(normalized));

  HINSTANCE res = nullptr;
  if (forceReveal) {
    std::wstring args = L"/select,\"" + normalized + L"\"";
    res = ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
  } else {
    res = ShellExecuteW(nullptr, L"open", normalized.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
  return reinterpret_cast<INT_PTR>(res) > 32;
}

void StartParentProcessWatcher(DWORD parentPid, HWND notifyHwnd, UINT quitMsg) {
  if (parentPid == 0) return;
  std::thread([parentPid, notifyHwnd, quitMsg]() {
    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    if (!hParent) return;
    WaitForSingleObject(hParent, INFINITE);
    CloseHandle(hParent);
    if (IsWindow(notifyHwnd)) {
      PostMessageW(notifyHwnd, quitMsg, 0, 0);
    }
  }).detach();
}

}  // namespace agy
