#pragma once

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace agy {

enum class CaptureMode {
  ActiveWindow = 0,
  CurrentScreen = 1,
  Region = 2,
};

struct RawCaptureBuffer {
  int width = 0;
  int height = 0;
  CaptureMode mode = CaptureMode::ActiveWindow;
  bool fellBackToScreen = false;
  std::wstring targetProcess;
  std::wstring targetTitle;
  std::wstring fileName;
  std::wstring label;
  std::vector<uint8_t> bgra;
};

struct CaptureResult {
  bool ok = false;
  bool fellBackToScreen = false;
  int width = 0;
  int height = 0;
  std::wstring name;
  std::wstring label;
  std::wstring error;
  std::string base64Png;
};

std::string EncodeBase64(const uint8_t* data, size_t len);
void ComputeScaledDimensions(int srcW, int srcH, int maxEdge, int& outW, int& outH);
bool ClampRectToBounds(const RECT& target, const RECT& bounds, RECT& outRect);

bool EncodeBgraToPngBase64(
    const uint8_t* bgraPixels,
    int width,
    int height,
    int maxEdge,
    std::string& outBase64,
    int& outEncodedW,
    int& outEncodedH,
    std::wstring& outError);

bool CaptureRawScreenPixels(
    CaptureMode mode,
    HWND preferredWindow,
    HWND selfCapsule,
    HWND selfPanel,
    RawCaptureBuffer& outBuf,
    std::wstring& outError,
    const std::vector<HWND>& extraExcludeHwnds = {});

bool CaptureVirtualDesktopPixels(
    HWND selfCapsule,
    HWND selfPanel,
    RECT& outVirtualBounds,
    RawCaptureBuffer& outBuf,
    std::wstring& outError,
    const std::vector<HWND>& extraExcludeHwnds = {});

bool CropRawCaptureBuffer(
    const RawCaptureBuffer& src,
    const RECT& localRect,
    RawCaptureBuffer& outCropped,
    std::wstring& outError);

CaptureResult FinalizeCaptureToPng(const RawCaptureBuffer& raw, int maxEdge = 2048);

}  // namespace agy
