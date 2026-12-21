#include "region_selector.h"

#include <windowsx.h>
#include <algorithm>
#include <cstring>

namespace agy {
namespace {

constexpr wchar_t kRegionOverlayClass[] = L"AgyIslandRegionSelectorOverlay";
constexpr int kMinRegionPx = 12;

struct OverlayState {
  HWND hwnd = nullptr;
  RECT virtualBounds{};
  int width = 0;
  int height = 0;

  HDC origDc = nullptr;
  HBITMAP origBmp = nullptr;
  HGDIOBJ origOld = nullptr;

  HDC dimDc = nullptr;
  HBITMAP dimBmp = nullptr;
  HGDIOBJ dimOld = nullptr;

  HDC backDc = nullptr;
  HBITMAP backBmp = nullptr;
  HGDIOBJ backOld = nullptr;

  HFONT font = nullptr;

  bool dragging = false;
  bool finished = false;
  bool confirmed = false;
  POINT startPt{};
  POINT curPt{};
  RECT selectedLocal{};
};

void CreateDibFromBgra(HDC refDc, int w, int h, const uint8_t* bgra, bool dimmed, HDC& outDc, HBITMAP& outBmp, HGDIOBJ& outOld) {
  outDc = CreateCompatibleDC(refDc);
  if (!outDc) return;

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  outBmp = CreateDIBSection(refDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!outBmp || !bits) {
    if (outBmp) DeleteObject(outBmp);
    DeleteDC(outDc);
    outDc = nullptr;
    outBmp = nullptr;
    return;
  }

  const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
  auto* dst = static_cast<uint8_t*>(bits);
  if (!dimmed) {
    std::memcpy(dst, bgra, total);
  } else {
    // Pre-darken frozen backdrop to ~52% brightness so drag redraws need zero per-frame alpha blending.
    for (size_t i = 0; i < total; i += 4) {
      dst[i + 0] = static_cast<uint8_t>((bgra[i + 0] * 133u) >> 8);
      dst[i + 1] = static_cast<uint8_t>((bgra[i + 1] * 133u) >> 8);
      dst[i + 2] = static_cast<uint8_t>((bgra[i + 2] * 133u) >> 8);
      dst[i + 3] = 255;
    }
  }
  outOld = SelectObject(outDc, outBmp);
}

void PaintOverlay(OverlayState& st, HDC targetDc) {
  if (!st.backDc || !st.dimDc || !st.origDc) return;

  // 1. Fill back buffer with dimmed desktop snapshot.
  BitBlt(st.backDc, 0, 0, st.width, st.height, st.dimDc, 0, 0, SRCCOPY);

  RECT sel{
      std::min(st.startPt.x, st.curPt.x),
      std::min(st.startPt.y, st.curPt.y),
      std::max(st.startPt.x, st.curPt.x),
      std::max(st.startPt.y, st.curPt.y),
  };
  const int selW = sel.right - sel.left;
  const int selH = sel.bottom - sel.top;

  // 2. Reveal bright original pixels inside the selection rectangle.
  if (st.dragging && selW > 1 && selH > 1) {
    BitBlt(st.backDc, sel.left, sel.top, selW, selH, st.origDc, sel.left, sel.top, SRCCOPY);

    HPEN borderPen = CreatePen(PS_SOLID, 2, RGB(56, 189, 248));
    HGDIOBJ oldPen = SelectObject(st.backDc, borderPen);
    HGDIOBJ oldBrush = SelectObject(st.backDc, GetStockObject(NULL_BRUSH));
    Rectangle(st.backDc, sel.left, sel.top, sel.right, sel.bottom);
    SelectObject(st.backDc, oldBrush);
    SelectObject(st.backDc, oldPen);
    DeleteObject(borderPen);

    // Corner handles for crisp visual anchoring.
    HBRUSH handleBrush = CreateSolidBrush(RGB(236, 239, 244));
    const int hs = 3;
    RECT corners[4] = {
        {sel.left - hs, sel.top - hs, sel.left + hs, sel.top + hs},
        {sel.right - hs, sel.top - hs, sel.right + hs, sel.top + hs},
        {sel.left - hs, sel.bottom - hs, sel.left + hs, sel.bottom + hs},
        {sel.right - hs, sel.bottom - hs, sel.right + hs, sel.bottom + hs},
    };
    for (const RECT& cr : corners) {
      FillRect(st.backDc, &cr, handleBrush);
    }
    DeleteObject(handleBrush);

    // Live dimension badge above or inside selection box.
    std::wstring dimText = std::to_wstring(selW) + L" × " + std::to_wstring(selH);
    HGDIOBJ oldFont = st.font ? SelectObject(st.backDc, st.font) : nullptr;
    SIZE txtSz{};
    GetTextExtentPoint32W(st.backDc, dimText.c_str(), static_cast<int>(dimText.size()), &txtSz);
    const int badgeW = txtSz.cx + 16;
    const int badgeH = txtSz.cy + 8;
    int bx = sel.left;
    int by = (sel.top >= badgeH + 8) ? (sel.top - badgeH - 6) : (sel.top + 6);
    bx = std::clamp(bx, 8, std::max(8, st.width - badgeW - 8));
    by = std::clamp(by, 8, std::max(8, st.height - badgeH - 8));

    RECT badgeRc{bx, by, bx + badgeW, by + badgeH};
    HBRUSH badgeBg = CreateSolidBrush(RGB(11, 13, 16));
    HPEN badgePen = CreatePen(PS_SOLID, 1, RGB(56, 189, 248));
    HGDIOBJ oldBp = SelectObject(st.backDc, badgePen);
    HGDIOBJ oldBb = SelectObject(st.backDc, badgeBg);
    RoundRect(st.backDc, badgeRc.left, badgeRc.top, badgeRc.right, badgeRc.bottom, 6, 6);
    SelectObject(st.backDc, oldBb);
    SelectObject(st.backDc, oldBp);
    DeleteObject(badgeBg);
    DeleteObject(badgePen);

    SetBkMode(st.backDc, TRANSPARENT);
    SetTextColor(st.backDc, RGB(236, 239, 244));
    DrawTextW(st.backDc, dimText.c_str(), static_cast<int>(dimText.size()), &badgeRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (oldFont) SelectObject(st.backDc, oldFont);
  }

  // 3. Minimal top-center hint pill on primary monitor area.
  const std::wstring hint = L"拖动框选区域 · 松开确认 · Esc / 右键取消";
  HGDIOBJ oldFont = st.font ? SelectObject(st.backDc, st.font) : nullptr;
  SIZE hSz{};
  GetTextExtentPoint32W(st.backDc, hint.c_str(), static_cast<int>(hint.size()), &hSz);
  const int pillW = hSz.cx + 28;
  const int pillH = hSz.cy + 12;
  const int primaryCenterX = -st.virtualBounds.left + GetSystemMetrics(SM_CXSCREEN) / 2;
  const int primaryTopY = -st.virtualBounds.top + 18;
  const int px = std::clamp(primaryCenterX - pillW / 2, 12, std::max(12, st.width - pillW - 12));
  const int py = std::clamp(primaryTopY, 12, std::max(12, st.height - pillH - 12));
  RECT pillRc{px, py, px + pillW, py + pillH};

  HBRUSH pillBg = CreateSolidBrush(RGB(11, 13, 16));
  HPEN pillPen = CreatePen(PS_SOLID, 1, RGB(71, 85, 105));
  HGDIOBJ oldPp = SelectObject(st.backDc, pillPen);
  HGDIOBJ oldPb = SelectObject(st.backDc, pillBg);
  RoundRect(st.backDc, pillRc.left, pillRc.top, pillRc.right, pillRc.bottom, 10, 10);
  SelectObject(st.backDc, oldPb);
  SelectObject(st.backDc, oldPp);
  DeleteObject(pillBg);
  DeleteObject(pillPen);

  SetBkMode(st.backDc, TRANSPARENT);
  SetTextColor(st.backDc, RGB(226, 232, 240));
  DrawTextW(st.backDc, hint.c_str(), static_cast<int>(hint.size()), &pillRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  if (oldFont) SelectObject(st.backDc, oldFont);

  BitBlt(targetDc, 0, 0, st.width, st.height, st.backDc, 0, 0, SRCCOPY);
}

LRESULT CALLBACK RegionOverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  OverlayState* st = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    st = static_cast<OverlayState*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
    st->hwnd = hwnd;
    return TRUE;
  }
  st = reinterpret_cast<OverlayState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

  switch (msg) {
    case WM_ERASEBKGND:
      return 1;

    case WM_SETCURSOR:
      SetCursor(LoadCursorW(nullptr, IDC_CROSS));
      return TRUE;

    case WM_PAINT: {
      PAINTSTRUCT ps{};
      HDC dc = BeginPaint(hwnd, &ps);
      PaintOverlay(*st, dc);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_LBUTTONDOWN:
      st->dragging = true;
      st->startPt = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      st->curPt = st->startPt;
      SetCapture(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;

    case WM_MOUSEMOVE:
      if (st->dragging) {
        st->curPt = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;

    case WM_LBUTTONUP:
      if (st->dragging) {
        st->dragging = false;
        ReleaseCapture();
        st->curPt = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        RECT sel{
            std::min(st->startPt.x, st->curPt.x),
            std::min(st->startPt.y, st->curPt.y),
            std::max(st->startPt.x, st->curPt.x),
            std::max(st->startPt.y, st->curPt.y),
        };
        if ((sel.right - sel.left) >= kMinRegionPx && (sel.bottom - sel.top) >= kMinRegionPx) {
          st->selectedLocal = sel;
          st->confirmed = true;
          st->finished = true;
        } else {
          // Tiny accidental click resets selection so user can try again or press Esc.
          InvalidateRect(hwnd, nullptr, FALSE);
        }
      }
      return 0;

    case WM_RBUTTONUP:
      if (st->dragging) ReleaseCapture();
      st->dragging = false;
      st->confirmed = false;
      st->finished = true;
      return 0;

    case WM_KEYDOWN:
      if (wParam == VK_ESCAPE) {
        if (st->dragging) ReleaseCapture();
        st->dragging = false;
        st->confirmed = false;
        st->finished = true;
        return 0;
      }
      break;

    case WM_KILLFOCUS:
      if (st->dragging) ReleaseCapture();
      st->dragging = false;
      st->confirmed = false;
      st->finished = true;
      return 0;

    case WM_CAPTURECHANGED:
      if (st->dragging && reinterpret_cast<HWND>(lParam) != hwnd) {
        st->dragging = false;
        st->confirmed = false;
        st->finished = true;
        return 0;
      }
      break;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

bool RunInteractiveRegionCapture(
    HINSTANCE hInst,
    HWND selfCapsule,
    HWND selfPanel,
    RawCaptureBuffer& outCropped,
    bool& outCancelled,
    std::wstring& outError,
    const std::vector<HWND>& extraExcludeHwnds) {
  outCropped = RawCaptureBuffer{};
  outCancelled = false;
  outError.clear();

  RECT virtBounds{};
  RawCaptureBuffer desktopBuf;
  if (!CaptureVirtualDesktopPixels(selfCapsule, selfPanel, virtBounds, desktopBuf, outError, extraExcludeHwnds)) {
    return false;
  }

  static bool classRegistered = false;
  if (!classRegistered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = RegionOverlayWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kRegionOverlayClass;
    RegisterClassExW(&wc);
    classRegistered = true;
  }

  OverlayState st{};
  st.virtualBounds = virtBounds;
  st.width = desktopBuf.width;
  st.height = desktopBuf.height;

  HDC screenDc = GetDC(nullptr);
  if (!screenDc) {
    outError = L"无法初始化框选画布";
    return false;
  }
  CreateDibFromBgra(screenDc, st.width, st.height, desktopBuf.bgra.data(), false, st.origDc, st.origBmp, st.origOld);
  CreateDibFromBgra(screenDc, st.width, st.height, desktopBuf.bgra.data(), true, st.dimDc, st.dimBmp, st.dimOld);
  st.backDc = CreateCompatibleDC(screenDc);
  if (st.backDc) {
    st.backBmp = CreateCompatibleBitmap(screenDc, st.width, st.height);
    if (st.backBmp) st.backOld = SelectObject(st.backDc, st.backBmp);
  }
  ReleaseDC(nullptr, screenDc);

  if (!st.origBmp || !st.dimBmp || !st.backBmp) {
    if (st.backDc) { if (st.backOld) SelectObject(st.backDc, st.backOld); DeleteDC(st.backDc); }
    if (st.backBmp) DeleteObject(st.backBmp);
    if (st.dimDc) { if (st.dimOld) SelectObject(st.dimDc, st.dimOld); DeleteDC(st.dimDc); }
    if (st.dimBmp) DeleteObject(st.dimBmp);
    if (st.origDc) { if (st.origOld) SelectObject(st.origDc, st.origOld); DeleteDC(st.origDc); }
    if (st.origBmp) DeleteObject(st.origBmp);
    outError = L"无法初始化框选画布";
    return false;
  }

  st.font = CreateFontW(
      -15, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

  HWND overlay = CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
      kRegionOverlayClass,
      L"",
      WS_POPUP,
      virtBounds.left,
      virtBounds.top,
      st.width,
      st.height,
      nullptr,
      nullptr,
      hInst,
      &st);

  if (overlay) {
    ShowWindow(overlay, SW_SHOW);
    SetForegroundWindow(overlay);
    SetFocus(overlay);
    UpdateWindow(overlay);

    MSG msg{};
    while (!st.finished) {
      const BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
      if (gm <= 0) {
        if (gm == 0) PostQuitMessage(static_cast<int>(msg.wParam));
        break;
      }
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    DestroyWindow(overlay);
  }

  if (st.font) DeleteObject(st.font);
  if (st.backDc) {
    if (st.backOld) SelectObject(st.backDc, st.backOld);
    DeleteDC(st.backDc);
  }
  if (st.backBmp) DeleteObject(st.backBmp);
  if (st.dimDc) {
    if (st.dimOld) SelectObject(st.dimDc, st.dimOld);
    DeleteDC(st.dimDc);
  }
  if (st.dimBmp) DeleteObject(st.dimBmp);
  if (st.origDc) {
    if (st.origOld) SelectObject(st.origDc, st.origOld);
    DeleteDC(st.origDc);
  }
  if (st.origBmp) DeleteObject(st.origBmp);

  if (!st.confirmed) {
    outCancelled = true;
    outError = L"已取消框选截图";
    return false;
  }

  return CropRawCaptureBuffer(desktopBuf, st.selectedLocal, outCropped, outError);
}

}  // namespace agy
