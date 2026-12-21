#include "screen_capture.h"

#include <dwmapi.h>
#include <objbase.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "host_utils.h"

#ifndef WDA_NONE
#define WDA_NONE 0x00000000
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

namespace agy {
namespace {

template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ~ComPtr() { Reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  T** Put() {
    Reset();
    return &ptr_;
  }
  T* Get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

  void Reset() {
    if (ptr_) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

 private:
  T* ptr_ = nullptr;
};

struct ScopedComInit {
  bool shouldUninit = false;
  ScopedComInit() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    shouldUninit = (hr == S_OK || hr == S_FALSE);
  }
  ~ScopedComInit() {
    if (shouldUninit) CoUninitialize();
  }
};

class ScopedSelfCaptureExclusion {
 public:
  ScopedSelfCaptureExclusion(HWND selfCapsule, HWND selfPanel, const std::vector<HWND>& extraExclude = {}) {
    TryExclude(selfCapsule);
    TryExclude(selfPanel);
    for (HWND hwnd : extraExclude) {
      if (hwnd != selfCapsule && hwnd != selfPanel) {
        TryExclude(hwnd);
      }
    }
    if (!affinityWindows_.empty() || !hiddenWindows_.empty()) {
      // Wait for two DWM frames so excluded/hidden overlay windows disappear from composition.
      DwmFlush();
      DwmFlush();
    }
  }

  ~ScopedSelfCaptureExclusion() {
    for (HWND hwnd : affinityWindows_) {
      if (IsWindow(hwnd)) {
        SetWindowDisplayAffinity(hwnd, WDA_NONE);
      }
    }
    for (HWND hwnd : hiddenWindows_) {
      if (IsWindow(hwnd)) {
        ShowWindow(hwnd, SW_SHOWNA);
      }
    }
  }

 private:
  void TryExclude(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) return;
    if (SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
      affinityWindows_.push_back(hwnd);
    } else {
      ShowWindow(hwnd, SW_HIDE);
      hiddenWindows_.push_back(hwnd);
    }
  }

  std::vector<HWND> affinityWindows_;
  std::vector<HWND> hiddenWindows_;
};

bool IsWindowCloaked(HWND hwnd) {
  DWORD cloaked = 0;
  HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
  return SUCCEEDED(hr) && cloaked != 0;
}

bool GetAccurateWindowBounds(HWND hwnd, RECT& outRect) {
  if (!hwnd || !IsWindow(hwnd)) return false;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRect, sizeof(outRect)))) {
    if (outRect.right > outRect.left && outRect.bottom > outRect.top) {
      return true;
    }
  }
  return GetWindowRect(hwnd, &outRect) != FALSE &&
         outRect.right > outRect.left &&
         outRect.bottom > outRect.top;
}

bool IsUsablePreferredWindow(HWND hwnd, HWND selfCapsule, HWND selfPanel) {
  if (!IsTrackablePrevWindow(hwnd, selfCapsule, selfPanel)) return false;
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || IsWindowCloaked(hwnd)) return false;
  RECT rc{};
  if (!GetAccurateWindowBounds(hwnd, rc)) return false;
  return (rc.right - rc.left) >= 32 && (rc.bottom - rc.top) >= 32;
}

struct EnumFallbackCtx {
  HWND selfCapsule = nullptr;
  HWND selfPanel = nullptr;
  HWND found = nullptr;
};

BOOL CALLBACK EnumFallbackWindowProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = reinterpret_cast<EnumFallbackCtx*>(lParam);
  if (!IsTrackablePrevWindow(hwnd, ctx->selfCapsule, ctx->selfPanel)) return TRUE;
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || IsWindowCloaked(hwnd)) return TRUE;
  if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
  LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  if (exStyle & WS_EX_TOOLWINDOW) return TRUE;

  RECT rc{};
  if (!GetAccurateWindowBounds(hwnd, rc)) return TRUE;
  if ((rc.right - rc.left) < 80 || (rc.bottom - rc.top) < 80) return TRUE;

  ctx->found = hwnd;
  return FALSE;
}

HWND ResolveCaptureTargetWindow(HWND preferred, HWND selfCapsule, HWND selfPanel) {
  if (IsUsablePreferredWindow(preferred, selfCapsule, selfPanel)) {
    return preferred;
  }
  EnumFallbackCtx ctx{selfCapsule, selfPanel, nullptr};
  EnumWindows(EnumFallbackWindowProc, reinterpret_cast<LPARAM>(&ctx));
  return ctx.found;
}

RECT GetTargetMonitorBounds(HWND preferred, HWND selfCapsule, HWND selfPanel) {
  HMONITOR hMon = nullptr;
  if (preferred && IsWindow(preferred)) {
    hMon = MonitorFromWindow(preferred, MONITOR_DEFAULTTONEAREST);
  } else if (selfPanel && IsWindow(selfPanel) && IsWindowVisible(selfPanel)) {
    hMon = MonitorFromWindow(selfPanel, MONITOR_DEFAULTTONEAREST);
  } else if (selfCapsule && IsWindow(selfCapsule)) {
    hMon = MonitorFromWindow(selfCapsule, MONITOR_DEFAULTTONEAREST);
  } else {
    POINT pt{};
    GetCursorPos(&pt);
    hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
  }

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (hMon && GetMonitorInfoW(hMon, &mi)) {
    return mi.rcMonitor;
  }
  return RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

std::wstring SanitizeNameStem(const std::wstring& procName) {
  std::wstring stem = procName;
  if (stem.size() > 4) {
    std::wstring tail = stem.substr(stem.size() - 4);
    for (wchar_t& ch : tail) {
      if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    if (tail == L".exe") {
      stem.resize(stem.size() - 4);
    }
  }
  std::wstring clean;
  clean.reserve(stem.size());
  for (wchar_t ch : stem) {
    if ((ch >= L'a' && ch <= L'z') ||
        (ch >= L'A' && ch <= L'Z') ||
        (ch >= L'0' && ch <= L'9') ||
        ch == L'-' || ch == L'_') {
      clean.push_back(ch);
    }
  }
  if (clean.size() > 24) clean.resize(24);
  return clean;
}

}  // namespace

std::string EncodeBase64(const uint8_t* data, size_t len) {
  static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (!data || len == 0) return "";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    const uint32_t b0 = data[i];
    const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
    const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
    const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kTable[(triple >> 18) & 0x3F]);
    out.push_back(kTable[(triple >> 12) & 0x3F]);
    out.push_back((i + 1 < len) ? kTable[(triple >> 6) & 0x3F] : '=');
    out.push_back((i + 2 < len) ? kTable[triple & 0x3F] : '=');
  }
  return out;
}

void ComputeScaledDimensions(int srcW, int srcH, int maxEdge, int& outW, int& outH) {
  if (srcW <= 0 || srcH <= 0) {
    outW = 0;
    outH = 0;
    return;
  }
  if (maxEdge <= 0 || (srcW <= maxEdge && srcH <= maxEdge)) {
    outW = srcW;
    outH = srcH;
    return;
  }
  const double scale = static_cast<double>(maxEdge) / static_cast<double>(std::max(srcW, srcH));
  outW = std::max(1, static_cast<int>(std::lround(static_cast<double>(srcW) * scale)));
  outH = std::max(1, static_cast<int>(std::lround(static_cast<double>(srcH) * scale)));
}

bool ClampRectToBounds(const RECT& target, const RECT& bounds, RECT& outRect) {
  outRect.left = std::max(target.left, bounds.left);
  outRect.top = std::max(target.top, bounds.top);
  outRect.right = std::min(target.right, bounds.right);
  outRect.bottom = std::min(target.bottom, bounds.bottom);
  return outRect.right > outRect.left && outRect.bottom > outRect.top;
}

bool EncodeBgraToPngBase64(
    const uint8_t* bgraPixels,
    int width,
    int height,
    int maxEdge,
    std::string& outBase64,
    int& outEncodedW,
    int& outEncodedH,
    std::wstring& outError) {
  outBase64.clear();
  outEncodedW = 0;
  outEncodedH = 0;
  outError.clear();

  if (!bgraPixels || width <= 0 || height <= 0) {
    outError = L"截图数据无效";
    return false;
  }

  ScopedComInit comInit;

  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()));
  if (FAILED(hr) || !factory) {
    outError = L"截图编码组件初始化失败";
    return false;
  }

  const UINT stride = static_cast<UINT>(width) * 4u;
  const UINT bufSize = stride * static_cast<UINT>(height);

  // Use 32bppBGR so GDI BitBlt alpha=0 bytes are ignored and rendered opaque.
  ComPtr<IWICBitmap> sourceBmp;
  hr = factory->CreateBitmapFromMemory(
      static_cast<UINT>(width),
      static_cast<UINT>(height),
      GUID_WICPixelFormat32bppBGR,
      stride,
      bufSize,
      const_cast<BYTE*>(bgraPixels),
      sourceBmp.Put());
  if (FAILED(hr) || !sourceBmp) {
    outError = L"截图位图创建失败";
    return false;
  }

  int targetW = width;
  int targetH = height;
  ComputeScaledDimensions(width, height, maxEdge, targetW, targetH);

  IWICBitmapSource* frameSource = sourceBmp.Get();
  ComPtr<IWICBitmapScaler> scaler;
  if (targetW != width || targetH != height) {
    hr = factory->CreateBitmapScaler(scaler.Put());
    if (SUCCEEDED(hr) && scaler) {
      hr = scaler->Initialize(
          sourceBmp.Get(),
          static_cast<UINT>(targetW),
          static_cast<UINT>(targetH),
          WICBitmapInterpolationModeFant);
      if (SUCCEEDED(hr)) {
        frameSource = scaler.Get();
      } else {
        targetW = width;
        targetH = height;
      }
    } else {
      targetW = width;
      targetH = height;
    }
  }

  ComPtr<IStream> stream;
  hr = CreateStreamOnHGlobal(nullptr, TRUE, stream.Put());
  if (FAILED(hr) || !stream) {
    outError = L"截图编码失败";
    return false;
  }

  ComPtr<IWICBitmapEncoder> encoder;
  hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.Put());
  if (FAILED(hr) || !encoder) {
    outError = L"PNG 编码器不可用";
    return false;
  }

  hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  if (FAILED(hr)) {
    outError = L"PNG 编码初始化失败";
    return false;
  }

  ComPtr<IWICBitmapFrameEncode> frame;
  hr = encoder->CreateNewFrame(frame.Put(), nullptr);
  if (FAILED(hr) || !frame) {
    outError = L"PNG 编码失败";
    return false;
  }

  hr = frame->Initialize(nullptr);
  if (SUCCEEDED(hr)) hr = frame->SetSize(static_cast<UINT>(targetW), static_cast<UINT>(targetH));
  if (SUCCEEDED(hr)) {
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGR;
    hr = frame->SetPixelFormat(&pf);
  }
  if (SUCCEEDED(hr)) hr = frame->WriteSource(frameSource, nullptr);
  if (SUCCEEDED(hr)) hr = frame->Commit();
  if (SUCCEEDED(hr)) hr = encoder->Commit();
  if (FAILED(hr)) {
    outError = L"PNG 写入失败";
    return false;
  }

  HGLOBAL hGlobal = nullptr;
  hr = GetHGlobalFromStream(stream.Get(), &hGlobal);
  if (FAILED(hr) || !hGlobal) {
    outError = L"PNG 读取失败";
    return false;
  }

  STATSTG stat{};
  stream->Stat(&stat, STATFLAG_NONAME);
  const SIZE_T byteLen = static_cast<SIZE_T>(stat.cbSize.QuadPart);
  const void* locked = GlobalLock(hGlobal);
  if (!locked || byteLen == 0) {
    if (locked) GlobalUnlock(hGlobal);
    outError = L"PNG 编码结果为空";
    return false;
  }

  outBase64 = EncodeBase64(static_cast<const uint8_t*>(locked), static_cast<size_t>(byteLen));
  GlobalUnlock(hGlobal);

  outEncodedW = targetW;
  outEncodedH = targetH;
  return !outBase64.empty();
}

bool CaptureRawScreenPixels(
    CaptureMode mode,
    HWND preferredWindow,
    HWND selfCapsule,
    HWND selfPanel,
    RawCaptureBuffer& outBuf,
    std::wstring& outError,
    const std::vector<HWND>& extraExcludeHwnds) {
  outBuf = RawCaptureBuffer{};
  outBuf.mode = mode;
  outError.clear();

  RECT targetRect{};
  HWND resolvedHwnd = nullptr;
  bool fellBackToScreen = false;

  if (mode == CaptureMode::ActiveWindow) {
    resolvedHwnd = ResolveCaptureTargetWindow(preferredWindow, selfCapsule, selfPanel);
    if (resolvedHwnd && GetAccurateWindowBounds(resolvedHwnd, targetRect)) {
      WindowContextInfo ctx = CaptureWindowContext(resolvedHwnd);
      outBuf.targetProcess = ctx.processName;
      outBuf.targetTitle = ctx.title;
    } else {
      fellBackToScreen = true;
      outBuf.mode = CaptureMode::CurrentScreen;
      targetRect = GetTargetMonitorBounds(preferredWindow, selfCapsule, selfPanel);
    }
  } else {
    targetRect = GetTargetMonitorBounds(preferredWindow, selfCapsule, selfPanel);
  }

  const int virtLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int virtTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int virtW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int virtH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  const RECT virtualBounds{virtLeft, virtTop, virtLeft + virtW, virtTop + virtH};

  RECT clamped{};
  if (!ClampRectToBounds(targetRect, virtualBounds, clamped)) {
    outError = L"目标区域超出屏幕范围";
    return false;
  }

  const int w = clamped.right - clamped.left;
  const int h = clamped.bottom - clamped.top;
  if (w < 8 || h < 8) {
    outError = L"目标区域过小";
    return false;
  }

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;  // Top-down DIB
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  HDC screenDc = GetDC(nullptr);
  if (!screenDc) {
    outError = L"画面捕获失败";
    return false;
  }

  HDC memDc = CreateCompatibleDC(screenDc);
  if (!memDc) {
    ReleaseDC(nullptr, screenDc);
    outError = L"画面捕获失败";
    return false;
  }

  void* dibBits = nullptr;
  HBITMAP hBmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
  if (!hBmp || !dibBits) {
    if (hBmp) DeleteObject(hBmp);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    outError = L"截图内存分配失败";
    return false;
  }

  HGDIOBJ oldBmp = SelectObject(memDc, hBmp);
  BOOL bltOk = FALSE;
  {
    ScopedSelfCaptureExclusion exclusion(selfCapsule, selfPanel, extraExcludeHwnds);
    bltOk = BitBlt(memDc, 0, 0, w, h, screenDc, clamped.left, clamped.top, SRCCOPY | CAPTUREBLT);
    GdiFlush();
  }

  if (bltOk) {
    const size_t totalBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    outBuf.bgra.resize(totalBytes);
    std::memcpy(outBuf.bgra.data(), dibBits, totalBytes);
  }

  SelectObject(memDc, oldBmp);
  DeleteObject(hBmp);
  DeleteDC(memDc);
  ReleaseDC(nullptr, screenDc);

  if (!bltOk) {
    outError = L"画面捕获失败";
    return false;
  }

  outBuf.width = w;
  outBuf.height = h;
  outBuf.fellBackToScreen = fellBackToScreen;

  const std::wstring dims = std::to_wstring(w) + L"×" + std::to_wstring(h);
  if (outBuf.mode == CaptureMode::ActiveWindow) {
    const std::wstring stem = SanitizeNameStem(outBuf.targetProcess);
    outBuf.fileName = stem.empty() ? L"窗口截图.png" : (L"窗口截图-" + stem + L".png");
    outBuf.label = outBuf.targetProcess.empty()
                       ? (L"已截取当前窗口 (" + dims + L")")
                       : (L"已截取窗口: " + outBuf.targetProcess + L" (" + dims + L")");
  } else {
    outBuf.fileName = L"屏幕截图.png";
    outBuf.label = fellBackToScreen
                       ? (L"未检测到活跃窗口，已截取当前屏幕 (" + dims + L")")
                       : (L"已截取当前屏幕 (" + dims + L")");
  }
  return true;
}

CaptureResult FinalizeCaptureToPng(const RawCaptureBuffer& raw, int maxEdge) {
  CaptureResult res;
  res.fellBackToScreen = raw.fellBackToScreen;
  res.name = raw.fileName.empty() ? L"截图.png" : raw.fileName;
  res.label = raw.label;

  int encW = 0;
  int encH = 0;
  if (!EncodeBgraToPngBase64(
          raw.bgra.data(), raw.width, raw.height, maxEdge, res.base64Png, encW, encH, res.error)) {
    return res;
  }

  // Keep encoded image payload comfortably under server/bridge 10MB image limit.
  const size_t approxPngBytes = (res.base64Png.size() * 3) / 4;
  if (approxPngBytes > 9 * 1024 * 1024 && maxEdge > 1440) {
    std::string smallerB64;
    int smallW = 0;
    int smallH = 0;
    std::wstring retryErr;
    if (EncodeBgraToPngBase64(
            raw.bgra.data(), raw.width, raw.height, 1440, smallerB64, smallW, smallH, retryErr)) {
      res.base64Png = std::move(smallerB64);
      encW = smallW;
      encH = smallH;
    }
  }

  res.ok = true;
  res.width = encW;
  res.height = encH;
  return res;
}

bool CaptureVirtualDesktopPixels(
    HWND selfCapsule,
    HWND selfPanel,
    RECT& outVirtualBounds,
    RawCaptureBuffer& outBuf,
    std::wstring& outError,
    const std::vector<HWND>& extraExcludeHwnds) {
  outBuf = RawCaptureBuffer{};
  outBuf.mode = CaptureMode::Region;
  outError.clear();

  const int virtLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int virtTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int virtW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int virtH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (virtW < 16 || virtH < 16) {
    outError = L"屏幕尺寸异常";
    return false;
  }
  outVirtualBounds = RECT{virtLeft, virtTop, virtLeft + virtW, virtTop + virtH};

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = virtW;
  bmi.bmiHeader.biHeight = -virtH;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  HDC screenDc = GetDC(nullptr);
  if (!screenDc) {
    outError = L"画面捕获失败";
    return false;
  }
  HDC memDc = CreateCompatibleDC(screenDc);
  if (!memDc) {
    ReleaseDC(nullptr, screenDc);
    outError = L"画面捕获失败";
    return false;
  }
  void* dibBits = nullptr;
  HBITMAP hBmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
  if (!hBmp || !dibBits) {
    if (hBmp) DeleteObject(hBmp);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    outError = L"截图内存分配失败";
    return false;
  }

  HGDIOBJ oldBmp = SelectObject(memDc, hBmp);
  BOOL bltOk = FALSE;
  {
    ScopedSelfCaptureExclusion exclusion(selfCapsule, selfPanel, extraExcludeHwnds);
    bltOk = BitBlt(memDc, 0, 0, virtW, virtH, screenDc, virtLeft, virtTop, SRCCOPY | CAPTUREBLT);
    GdiFlush();
  }

  if (bltOk) {
    const size_t totalBytes = static_cast<size_t>(virtW) * static_cast<size_t>(virtH) * 4u;
    outBuf.bgra.resize(totalBytes);
    std::memcpy(outBuf.bgra.data(), dibBits, totalBytes);
  }

  SelectObject(memDc, oldBmp);
  DeleteObject(hBmp);
  DeleteDC(memDc);
  ReleaseDC(nullptr, screenDc);

  if (!bltOk) {
    outError = L"画面捕获失败";
    return false;
  }

  outBuf.width = virtW;
  outBuf.height = virtH;
  return true;
}

bool CropRawCaptureBuffer(
    const RawCaptureBuffer& src,
    const RECT& localRect,
    RawCaptureBuffer& outCropped,
    std::wstring& outError) {
  outCropped = RawCaptureBuffer{};
  outCropped.mode = CaptureMode::Region;
  outError.clear();

  if (src.width <= 0 || src.height <= 0 || src.bgra.size() < static_cast<size_t>(src.width) * static_cast<size_t>(src.height) * 4u) {
    outError = L"截图数据无效";
    return false;
  }

  RECT normalized{
      std::min(localRect.left, localRect.right),
      std::min(localRect.top, localRect.bottom),
      std::max(localRect.left, localRect.right),
      std::max(localRect.top, localRect.bottom),
  };
  RECT clamped{};
  if (!ClampRectToBounds(normalized, RECT{0, 0, src.width, src.height}, clamped)) {
    outError = L"选区超出屏幕范围";
    return false;
  }

  const int cropW = clamped.right - clamped.left;
  const int cropH = clamped.bottom - clamped.top;
  if (cropW < 8 || cropH < 8) {
    outError = L"选区过小";
    return false;
  }

  outCropped.width = cropW;
  outCropped.height = cropH;
  outCropped.bgra.resize(static_cast<size_t>(cropW) * static_cast<size_t>(cropH) * 4u);

  const size_t srcStride = static_cast<size_t>(src.width) * 4u;
  const size_t dstStride = static_cast<size_t>(cropW) * 4u;
  for (int row = 0; row < cropH; ++row) {
    const uint8_t* srcRow = src.bgra.data() + static_cast<size_t>(clamped.top + row) * srcStride + static_cast<size_t>(clamped.left) * 4u;
    uint8_t* dstRow = outCropped.bgra.data() + static_cast<size_t>(row) * dstStride;
    std::memcpy(dstRow, srcRow, dstStride);
  }

  const std::wstring dims = std::to_wstring(cropW) + L"×" + std::to_wstring(cropH);
  outCropped.fileName = L"区域截图.png";
  outCropped.label = L"已截取框选区域 (" + dims + L")";
  return true;
}

}  // namespace agy
