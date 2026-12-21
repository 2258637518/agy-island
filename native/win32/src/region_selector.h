#pragma once

#include <windows.h>
#include <string>
#include <vector>

#include "screen_capture.h"

namespace agy {

/**
 * Interactive full-virtual-screen region selection overlay.
 * Freezes the desktop (excluding Agy Island windows), dims the backdrop, lets the user
 * drag-select a rectangle, and crops directly from the frozen BGRA buffer.
 */
bool RunInteractiveRegionCapture(
    HINSTANCE hInst,
    HWND selfCapsule,
    HWND selfPanel,
    RawCaptureBuffer& outCropped,
    bool& outCancelled,
    std::wstring& outError,
    const std::vector<HWND>& extraExcludeHwnds = {});

}  // namespace agy
