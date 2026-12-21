#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "src/host_utils.h"
#include "src/hotkey.h"
#include "src/mini_json.h"
#include "src/screen_capture.h"
#include "src/spring_solver.h"
#include "src/state_machine.h"
#include "src/taskbar_utils.h"
#include "src/theme_tokens.h"

static void TestHotkeyParsing() {
  agy::ParsedHotkey hk;
  std::wstring err;

  assert(agy::ParseHotkey(L"Alt+Q", hk, err));
  assert(hk.vk == 'Q');
  assert((hk.modifiers & MOD_ALT) != 0);
  assert(hk.canonical == L"Alt+Q");

  assert(agy::ParseHotkey(L"shift+ctrl+space", hk, err));
  assert(hk.vk == VK_SPACE);
  assert((hk.modifiers & MOD_CONTROL) != 0);
  assert((hk.modifiers & MOD_SHIFT) != 0);
  assert(hk.canonical == L"Ctrl+Shift+Space");

  assert(agy::ParseHotkey(L"F9", hk, err));
  assert(hk.vk == VK_F9);

  // Navigation & editing keys must stay aligned with JS settings-store.mjs
  assert(agy::ParseHotkey(L"Alt+Delete", hk, err));
  assert(hk.vk == VK_DELETE && hk.canonical == L"Alt+Delete");
  assert(agy::ParseHotkey(L"Ctrl+Backspace", hk, err));
  assert(hk.vk == VK_BACK && hk.canonical == L"Ctrl+Backspace");
  assert(agy::ParseHotkey(L"Alt+Insert", hk, err));
  assert(hk.vk == VK_INSERT && hk.canonical == L"Alt+Insert");
  assert(agy::ParseHotkey(L"Ctrl+Home", hk, err));
  assert(hk.vk == VK_HOME && hk.canonical == L"Ctrl+Home");
  assert(agy::ParseHotkey(L"Ctrl+End", hk, err));
  assert(hk.vk == VK_END && hk.canonical == L"Ctrl+End");
  assert(agy::ParseHotkey(L"Alt+PageUp", hk, err));
  assert(hk.vk == VK_PRIOR && hk.canonical == L"Alt+PageUp");
  assert(agy::ParseHotkey(L"Alt+PageDown", hk, err));
  assert(hk.vk == VK_NEXT && hk.canonical == L"Alt+PageDown");

  // Esc must NEVER be allowed globally.
  assert(!agy::ParseHotkey(L"Esc", hk, err));
  assert(!agy::ParseHotkey(L"Ctrl+Escape", hk, err));
  // Bare non-function keys without modifiers must be rejected.
  assert(!agy::ParseHotkey(L"Q", hk, err));
  assert(!agy::ParseHotkey(L"", hk, err));
}

static void TestStateMachineClickVsDrag() {
  agy::IslandStateMachine sm;
  sm.SetAnchorXRatio(0.5);
  sm.SetAnchorYRatio(0.0);

  // Movement < 5px => click expand
  sm.OnPointerDown(960, 12, sm.anchorXRatio(), sm.anchorYRatio());
  double rx = 0.5;
  double ry = 0.0;
  assert(!sm.OnPointerMove(963, 14, 0, 0, 1920, 1080, rx, ry));
  auto clickOutcome = sm.OnPointerUp(963, 14, 0, 0, 1920, 1080);
  assert(!clickOutcome.wasDrag);
  assert(clickOutcome.shouldExpand);
  assert(std::fabs(clickOutcome.anchorXRatio - 0.5) < 1e-6);

  // Movement >= 5px => horizontal + vertical drag (supports arbitrary dock position)
  sm.OnPointerDown(960, 12, 0.5, 0.0);
  assert(sm.OnPointerMove(1152, 228, 0, 0, 1920, 1080, rx, ry));
  auto dragOutcome = sm.OnPointerUp(1152, 228, 0, 0, 1920, 1080);
  assert(dragOutcome.wasDrag);
  assert(!dragOutcome.shouldExpand);
  assert(std::fabs(dragOutcome.anchorXRatio - 0.6) < 1e-6);
  assert(std::fabs(dragOutcome.anchorYRatio - 0.2) < 1e-6);

  // Dragging near top edge (< 2.5% screen height) magnetically snaps back to top (0.0)
  sm.OnPointerDown(1152, 228, dragOutcome.anchorXRatio, dragOutcome.anchorYRatio);
  auto snapOutcome = sm.OnPointerUp(1152, 20, 0, 0, 1920, 1080);
  assert(snapOutcome.wasDrag);
  assert(std::fabs(snapOutcome.anchorYRatio) < 1e-6);

  // Clamp near screen edges to avoid browser close button when top-docked
  sm.OnPointerDown(960, 12, 0.5, 0.0);
  auto clamped = sm.OnPointerUp(4000, 12, 0, 0, 1920, 1080);
  assert(clamped.wasDrag);
  assert(clamped.anchorXRatio <= 0.94 + 1e-6);
  assert(sm.dockEdge() == agy::DockEdge::Top);

  // Magnetic snap to Left vertical edge
  sm.OnPointerDown(960, 400, 0.5, 0.37);
  auto leftSnap = sm.OnPointerUp(10, 400, 0, 0, 1920, 1080);
  assert(leftSnap.wasDrag);
  assert(std::fabs(leftSnap.anchorXRatio) < 1e-6);
  assert(sm.dockEdge() == agy::DockEdge::Left);

  // Magnetic snap to Right vertical edge
  sm.OnPointerDown(960, 400, 0.5, 0.37);
  auto rightSnap = sm.OnPointerUp(1910, 400, 0, 0, 1920, 1080);
  assert(rightSnap.wasDrag);
  assert(std::fabs(rightSnap.anchorXRatio - 1.0) < 1e-6);
  assert(sm.dockEdge() == agy::DockEdge::Right);
}

static void TestFocusAndPinLifecycle() {
  agy::IslandStateMachine sm;
  HWND fakeNotepad = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1234));

  sm.BeginExpand(fakeNotepad, 1000);
  assert(sm.mode() == agy::IslandMode::Expanded);
  assert(sm.prevFocusHwnd() == fakeNotepad);

  // Focus loss within 150ms grace period is ignored.
  auto grace = sm.RequestCollapse(agy::CollapseReason::FocusLost, 1080);
  assert(!grace.shouldCollapse);

  // Focus loss after grace collapses WITHOUT stealing focus back.
  auto blurOut = sm.RequestCollapse(agy::CollapseReason::FocusLost, 1500);
  assert(blurOut.shouldCollapse);
  assert(!blurOut.shouldRestorePrevFocus);
  assert(sm.mode() == agy::IslandMode::Collapsed);

  // Escape restores prevHwnd accurately.
  sm.BeginExpand(fakeNotepad, 2000);
  auto escOut = sm.RequestCollapse(agy::CollapseReason::Escape, 2200);
  assert(escOut.shouldCollapse);
  assert(escOut.shouldRestorePrevFocus);
  assert(escOut.targetRestoreHwnd == fakeNotepad);

  // Pinned state (State D) ignores FocusLost, still honors Escape.
  sm.BeginExpand(fakeNotepad, 3000);
  sm.SetPinned(true);
  assert(sm.mode() == agy::IslandMode::Pinned);
  auto pinnedBlur = sm.RequestCollapse(agy::CollapseReason::FocusLost, 4000);
  assert(!pinnedBlur.shouldCollapse);
  assert(sm.isExpanded());

  auto pinnedEsc = sm.RequestCollapse(agy::CollapseReason::Escape, 4200);
  assert(pinnedEsc.shouldCollapse);
  assert(pinnedEsc.shouldRestorePrevFocus);
  assert(pinnedEsc.targetRestoreHwnd == fakeNotepad);
}

static void TestScreenCaptureHelpers() {
  const uint8_t sample[3] = {'a', 'b', 'c'};
  assert(agy::EncodeBase64(sample, 3) == "YWJj");
  assert(agy::EncodeBase64(sample, 2) == "YWI=");
  assert(agy::EncodeBase64(sample, 1) == "YQ==");

  int outW = 0;
  int outH = 0;
  agy::ComputeScaledDimensions(3840, 2160, 2048, outW, outH);
  assert(outW == 2048 && outH == 1152);
  agy::ComputeScaledDimensions(1280, 720, 2048, outW, outH);
  assert(outW == 1280 && outH == 720);

  RECT clipped{};
  assert(agy::ClampRectToBounds(RECT{-100, -50, 500, 300}, RECT{0, 0, 1920, 1080}, clipped));
  assert(clipped.left == 0 && clipped.top == 0 && clipped.right == 500 && clipped.bottom == 300);
  assert(!agy::ClampRectToBounds(RECT{2000, 0, 2200, 300}, RECT{0, 0, 1920, 1080}, clipped));

  // Verify alpha=0 BGRA pixels encode cleanly as valid non-empty PNG base64.
  std::vector<uint8_t> pixels(16 * 16 * 4, 0);
  for (size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i + 0] = 240;  // B
    pixels[i + 1] = 160;  // G
    pixels[i + 2] = 40;   // R
    pixels[i + 3] = 0;    // A=0 from GDI BitBlt
  }
  std::string pngB64;
  int encW = 0;
  int encH = 0;
  std::wstring err;
  assert(agy::EncodeBgraToPngBase64(pixels.data(), 16, 16, 2048, pngB64, encW, encH, err));
  assert(encW == 16 && encH == 16);
  // PNG signature starts with 0x89 'P' 'N' 'G' -> base64 starts with "iVBORw"
  assert(pngB64.rfind("iVBORw", 0) == 0);

  // Verify CropRawCaptureBuffer extracts exact pixel sub-rectangle.
  agy::RawCaptureBuffer fakeScreen;
  fakeScreen.width = 24;
  fakeScreen.height = 24;
  fakeScreen.bgra.resize(24 * 24 * 4, 0);
  for (int y = 0; y < 24; ++y) {
    for (int x = 0; x < 24; ++x) {
      size_t idx = (static_cast<size_t>(y) * 24 + static_cast<size_t>(x)) * 4;
      fakeScreen.bgra[idx + 0] = static_cast<uint8_t>(x);
      fakeScreen.bgra[idx + 1] = static_cast<uint8_t>(y);
      fakeScreen.bgra[idx + 2] = 99;
      fakeScreen.bgra[idx + 3] = 255;
    }
  }
  agy::RawCaptureBuffer cropped;
  assert(agy::CropRawCaptureBuffer(fakeScreen, RECT{4, 6, 16, 18}, cropped, err));
  assert(cropped.width == 12 && cropped.height == 12);
  assert(cropped.bgra[0] == 4 && cropped.bgra[1] == 6 && cropped.bgra[2] == 99);
  assert(!agy::CropRawCaptureBuffer(fakeScreen, RECT{0, 0, 4, 4}, cropped, err));

  // Real desktop capture smoke test.
  agy::RawCaptureBuffer raw;
  assert(agy::CaptureRawScreenPixels(agy::CaptureMode::CurrentScreen, nullptr, nullptr, nullptr, raw, err));
  assert(raw.width >= 64 && raw.height >= 64);
  agy::CaptureResult finalized = agy::FinalizeCaptureToPng(raw, 1280);
  assert(finalized.ok);
  assert(finalized.base64Png.rfind("iVBORw", 0) == 0);
}

static void TestSideDockStateLifecycle() {
  agy::IslandStateMachine sm;
  HWND fakeWindow = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x5678));

  // Cannot enable side dock before expand
  sm.SetSideDock(true);
  assert(!sm.isSideDock());

  sm.BeginExpand(fakeWindow, 1000);
  sm.SetSideDock(true);
  assert(sm.isSideDock());
  assert(!sm.isPinned());

  // Side dock suppresses FocusLost collapse without mutating explicit pin state.
  auto blurOut = sm.RequestCollapse(agy::CollapseReason::FocusLost, 1500);
  assert(!blurOut.shouldCollapse);
  assert(!blurOut.exitedSideDock);
  assert(sm.isExpanded());
  assert(!sm.isPinned());

  // First Escape exits side dock back to compact island panel, preserving prevFocusHwnd.
  auto esc1 = sm.RequestCollapse(agy::CollapseReason::Escape, 2000);
  assert(!esc1.shouldCollapse);
  assert(esc1.exitedSideDock);
  assert(!sm.isSideDock());
  assert(sm.isExpanded());
  assert(sm.prevFocusHwnd() == fakeWindow);

  // Second Escape collapses panel and restores focus back to original window.
  auto esc2 = sm.RequestCollapse(agy::CollapseReason::Escape, 2200);
  assert(esc2.shouldCollapse);
  assert(!esc2.exitedSideDock);
  assert(esc2.shouldRestorePrevFocus);
  assert(esc2.targetRestoreHwnd == fakeWindow);
  assert(!sm.isSideDock());
  assert(!sm.isExpanded());

  // HotkeyToggle while in side dock collapses directly and resets side dock flag.
  sm.BeginExpand(fakeWindow, 3000);
  sm.SetPinned(true);
  sm.SetSideDock(true);
  auto escExitKeepPin = sm.RequestCollapse(agy::CollapseReason::Escape, 3500);
  assert(escExitKeepPin.exitedSideDock);
  assert(!sm.isSideDock());
  assert(sm.isPinned());

  sm.SetSideDock(true);
  auto toggleCollapse = sm.RequestCollapse(agy::CollapseReason::HotkeyToggle, 4000);
  assert(toggleCollapse.shouldCollapse);
  assert(!sm.isSideDock());
  assert(!sm.isExpanded());
}

static void TestMiniJsonParser() {
  const std::string sample = R"({
    "phase": "running_tool",
    "capsuleText": "Title with \"phase\":\"idle\" and } brace \u4E2D\u6587 \uD83D\uDE80",
    "stepDone": 2,
    "stepTotal": 5,
    "topCard": {
      "cardId": "card-1",
      "summary": "echo {hello} && rm -rf",
      "actions": [
        {"id": "allow", "label": "\u5141\u8BB8", "variant": "primary"},
        {"id": "deny", "label": "Deny", "variant": "danger"}
      ]
    },
    "settings": {
      "opacity": 0.92,
      "capsuleAutoPeek": true,
      "fullscreenAutoHide": false
    }
  })";

  agy::JsonValue root;
  assert(agy::ParseJson(sample, root));
  assert(root.isObject());
  assert(root.GetString("phase") == "running_tool");
  assert(root.GetInt("stepDone") == 2);
  assert(root.GetInt("stepTotal") == 5);
  assert(root.GetString("capsuleText").find("中文") != std::string::npos);
  assert(root.GetString("capsuleText").find("🚀") != std::string::npos);

  const agy::JsonValue* card = root.Get("topCard");
  assert(card && card->isObject());
  assert(card->GetString("summary") == "echo {hello} && rm -rf");
  const agy::JsonValue* actions = card->Get("actions");
  assert(actions && actions->isArray() && actions->arrVal.size() == 2);
  assert(actions->arrVal[0].GetString("label") == "允许");

  const agy::JsonValue* settings = root.Get("settings");
  assert(settings && settings->isObject());
  assert(std::fabs(settings->GetNumber("opacity") - 0.92) < 1e-6);
  assert(settings->GetBool("capsuleAutoPeek") == true);
  assert(settings->GetBool("fullscreenAutoHide") == false);

  agy::JsonValue bad;
  assert(!agy::ParseJson("{broken", bad));
  assert(!agy::ParseJson("{\"a\":1} trailing", bad));
}

static void TestTaskbarFreeSlotSolver() {
  int l = 0;
  int r = 0;
  bool fellBack = false;

  // 1. Win11 centered taskbar without widgets: left vertex slot starts right at edgePad.
  std::vector<std::pair<int, int>> centered = {{720, 1200}, {1680, 1920}};
  assert(agy::ComputeTaskbarFreeRect(0, 1920, centered, false, 8, 8, 40, l, r, &fellBack));
  assert(!fellBack && l == 8 && r == 712);

  // 2. Win11 centered taskbar with Widgets at [0..140]: skips widgets cleanly.
  std::vector<std::pair<int, int>> withWidgets = {{0, 140}, {720, 1200}, {1680, 1920}};
  assert(agy::ComputeTaskbarFreeRect(0, 1920, withWidgets, false, 8, 8, 40, l, r, &fellBack));
  assert(!fellBack && l == 148 && r == 712);

  // 3. Prefer right blank zone (between centered icons and system tray).
  assert(agy::ComputeTaskbarFreeRect(0, 1920, withWidgets, true, 8, 8, 40, l, r, &fellBack));
  assert(!fellBack && l == 1208 && r == 1672);

  // 4. Left-aligned taskbar (left half completely occupied) gracefully falls back to right gap.
  std::vector<std::pair<int, int>> leftAligned = {{0, 1020}, {1680, 1920}};
  assert(agy::ComputeTaskbarFreeRect(0, 1920, leftAligned, false, 8, 8, 40, l, r, &fellBack));
  assert(fellBack && l == 1028 && r == 1672);

  // 5. Completely packed taskbar returns false cleanly.
  std::vector<std::pair<int, int>> fullBar = {{0, 1920}};
  assert(!agy::ComputeTaskbarFreeRect(0, 1920, fullBar, false, 8, 8, 40, l, r, &fellBack));
}

static void TestFullscreenGeometryHelper() {
  const RECT mon{0, 0, 1920, 1080};
  const RECT workNormal{0, 0, 1920, 1032};    // standard 48px taskbar
  const RECT workAutoHide{0, 0, 1920, 1078};  // auto-hide taskbar

  // Normal maximized window stops at workNormal.bottom -> NOT fullscreen.
  assert(!agy::IsRectCoveringMonitor(RECT{0, 0, 1920, 1032}, mon, workNormal, true));
  // Browser F11 / video fullscreen covers full monitor -> fullscreen (even if caption style lingers).
  assert(agy::IsRectCoveringMonitor(RECT{0, 0, 1920, 1080}, mon, workNormal, true));
  assert(agy::IsRectCoveringMonitor(RECT{0, 0, 1920, 1080}, mon, workNormal, false));
  // Auto-hide taskbar: normal maximized window with caption frame -> NOT fullscreen.
  assert(!agy::IsRectCoveringMonitor(RECT{0, 0, 1920, 1080}, mon, workAutoHide, true));
  // Auto-hide taskbar: borderless/captionless fullscreen video/game -> fullscreen.
  assert(agy::IsRectCoveringMonitor(RECT{0, 0, 1920, 1080}, mon, workAutoHide, false));
  // Floating window -> NOT fullscreen.
  assert(!agy::IsRectCoveringMonitor(RECT{100, 80, 1400, 900}, mon, workNormal, false));
}

static void TestCardPopupPlacement() {
  const RECT work{0, 0, 1920, 1032};

  // 1. Taskbar Left: popup floats above taskbar aligned to left edge, slides up (+slideY).
  auto tbL = agy::ComputeCardPopupPlacement(RECT{8, 1038, 228, 1074}, work, agy::DockEdge::Top, agy::TaskbarDock::Left, 360, 86, 8, 12);
  assert(tbL.anchorEdge == 0 && tbL.slideOffsetX == 0 && tbL.slideOffsetY == 12);
  assert(tbL.rect.left == 8 && tbL.rect.bottom <= work.bottom);

  // 2. Taskbar Right: popup aligns to right edge.
  auto tbR = agy::ComputeCardPopupPlacement(RECT{1400, 1038, 1620, 1074}, work, agy::DockEdge::Top, agy::TaskbarDock::Right, 360, 86, 8, 12);
  assert(tbR.anchorEdge == 0 && tbR.rect.right == 1620);

  // 3. Left edge vertical bar: popup emerges cleanly to the RIGHT of the bar without overlapping it.
  auto leftSide = agy::ComputeCardPopupPlacement(RECT{0, 340, 22, 476}, work, agy::DockEdge::Left, agy::TaskbarDock::None, 360, 86, 8, 12);
  assert(leftSide.anchorEdge == 2 && leftSide.slideOffsetX == -12 && leftSide.slideOffsetY == 0);
  assert(leftSide.rect.left == 30);

  // 4. Right edge vertical bar: popup emerges cleanly to the LEFT of the bar.
  auto rightSide = agy::ComputeCardPopupPlacement(RECT{1898, 340, 1920, 476}, work, agy::DockEdge::Right, agy::TaskbarDock::None, 360, 86, 8, 12);
  assert(rightSide.anchorEdge == 3 && rightSide.slideOffsetX == 12 && rightSide.slideOffsetY == 0);
  assert(rightSide.rect.right == 1890);

  // 5. Top edge bar: popup emerges cleanly below it.
  auto topEdge = agy::ComputeCardPopupPlacement(RECT{840, 0, 1080, 22}, work, agy::DockEdge::Top, agy::TaskbarDock::None, 360, 86, 8, 12);
  assert(topEdge.anchorEdge == 1 && topEdge.slideOffsetY == -12 && topEdge.rect.top == 30);
}

static void TestSpringAndOpticalThemes() {
  const auto sp = agy::GetSpringPreset("snappy");
  assert(agy::EvalDampedSpring(0.0f, sp, agy::MotionTier::Spring) == 0.0f);
  const float mid = agy::EvalDampedSpring(70.0f, sp, agy::MotionTier::Spring);
  assert(mid > 0.4f && mid < 1.15f);
  const float settled = agy::EvalDampedSpring(sp.settleMs, sp, agy::MotionTier::Spring);
  assert(std::fabs(settled - 1.0f) < 0.02f);
  assert(agy::IsSpringSettled(sp.settleMs, sp, agy::MotionTier::Spring));
  assert(agy::EvalDampedSpring(1.0f, sp, agy::MotionTier::Off) == 1.0f);
  assert(agy::IsSpringSettled(0.0f, sp, agy::MotionTier::Off));

  assert(agy::ParseThemeId("titanium") == agy::ThemeId::Titanium);
  assert(agy::ParseThemeId("warm") == agy::ThemeId::Warm);
  assert(agy::ParseThemeId("daylight") == agy::ThemeId::Daylight);
  assert(agy::ParseThemeId("auto") == agy::ThemeId::Auto);
  assert(agy::ParseThemeId("custom") == agy::ThemeId::Custom);
  assert(agy::ParseThemeId("unknown") == agy::ThemeId::Obsidian);
  assert(agy::ResolveEffectiveTheme(agy::ThemeId::Auto, true) == agy::ThemeId::Daylight);
  assert(agy::ResolveEffectiveTheme(agy::ThemeId::Auto, false) == agy::ThemeId::Obsidian);
  assert(agy::GetOpticalPalette(agy::ThemeId::Daylight).isLight == true);
  assert(agy::GetOpticalPalette(agy::ThemeId::Obsidian).isLight == false);

  uint32_t rgb = 0;
  assert(agy::ParseHexRgb("#f472b6", rgb) && rgb == 0xF472B6);
  assert(!agy::ParseHexRgb("123456", rgb));

  agy::ThemeOverrides darkOv{true, 0xF472B6, true, 0x102030};
  const auto customDark = agy::GetOpticalPalette(agy::ThemeId::Custom, darkOv);
  assert(customDark.isLight == false && customDark.surfaceRgb == 0x102030 && customDark.primaryRgb == 0xF472B6);

  agy::ThemeOverrides lightOv{true, 0x0EA5E9, true, 0xF8FAFC};
  const auto customLight = agy::GetOpticalPalette(agy::ThemeId::Custom, lightOv);
  assert(customLight.isLight == true && customLight.surfaceRgb == 0xF8FAFC && customLight.primaryRgb == 0x0EA5E9);
}

static void TestMultiCapsuleQueueLayout() {
  // 1. Taskbar left (StartAligned): 3 orbs of 32px with 6px gap -> offsets 0, 38, 76.
  const auto tbL = agy::ComputeQueueLayoutOffsets({32, 32, 32}, 6, agy::QueueAlignMode::StartAligned);
  assert(tbL.size() == 3 && tbL[0] == 0 && tbL[1] == 38 && tbL[2] == 76);

  // Hovering orb #0 expands it to 180px -> orb #1 & #2 smoothly yield rightward without overlap.
  const auto tbLHover = agy::ComputeQueueLayoutOffsets({180, 32, 32}, 6, agy::QueueAlignMode::StartAligned);
  assert(tbLHover[0] == 0 && tbLHover[1] == 186 && tbLHover[2] == 224);

  // 2. Taskbar right (EndAligned): grows leftward -> offsets 0, -38, -76.
  const auto tbR = agy::ComputeQueueLayoutOffsets({32, 32, 32}, 6, agy::QueueAlignMode::EndAligned);
  assert(tbR[0] == 0 && tbR[1] == -38 && tbR[2] == -76);

  // 3. Top/Side centered: 2 bars of 80px with 8px gap -> symmetric -44 and +44 (8px separation).
  const auto cent = agy::ComputeQueueLayoutOffsets({80, 80}, 8, agy::QueueAlignMode::Centered);
  assert(cent[0] == -44 && cent[1] == 44);
}

static void TestResolveAxisCollisions() {
  // 1. Two capsules both docked to top center (960, 960) separate symmetrically with 8px gap.
  const auto same = agy::ResolveAxisCollisions({960, 960}, {200, 200}, 8, 8, 1912);
  assert(same.size() == 2 && same[0] == 856 && same[1] == 1064);

  // 2. Three capsules stacked at center spread cleanly: 752, 960, 1168.
  const auto tri = agy::ResolveAxisCollisions({960, 960, 960}, {200, 200, 200}, 8, 8, 1912);
  assert(tri.size() == 3 && tri[0] == 752 && tri[1] == 960 && tri[2] == 1168);

  // 3. Far-apart capsules stay at exact dropped coordinates (zero displacement).
  const auto apart = agy::ResolveAxisCollisions({400, 1400}, {200, 200}, 8, 8, 1912);
  assert(apart[0] == 400 && apart[1] == 1400);

  // 4. Near left edge clamps safely inside [8, 1912] without clipping.
  const auto clamped = agy::ResolveAxisCollisions({40, 60}, {200, 200}, 8, 8, 1912);
  assert(clamped[0] == 108 && clamped[1] == 316);
}

static void TestSpringChannelRetargeting() {
  const auto sp = agy::GetSpringPreset("snappy");
  agy::SpringChannel ch;
  ch.Snap(0.0f);
  ch.Retarget(200.0f, agy::MotionTier::Spring);
  assert(ch.active);

  // Advance 40ms (5 frames at 120Hz): position & velocity should both be strongly positive.
  for (int i = 0; i < 5; ++i) {
    ch.Step(0.008f, sp, agy::MotionTier::Spring);
  }
  const float posBeforeFlip = ch.pos;
  const float velBeforeFlip = ch.vel;
  assert(posBeforeFlip > 20.0f && posBeforeFlip < 200.0f);
  assert(velBeforeFlip > 200.0f);

  // Interrupt mid-flight and retarget backward to 50.0f.
  ch.Retarget(50.0f, agy::MotionTier::Spring);
  assert(ch.active);
  assert(std::fabs(ch.pos - posBeforeFlip) < 1e-4f);
  assert(std::fabs(ch.vel - velBeforeFlip) < 1e-4f);

  // Very next 8ms step must be C1 continuous (inherits forward momentum before reversing cleanly).
  ch.Step(0.008f, sp, agy::MotionTier::Spring);
  assert(std::fabs(ch.pos - posBeforeFlip) < 40.0f);
  assert(ch.vel < velBeforeFlip);

  // Converges accurately to 50.0f within 600ms.
  for (int i = 0; i < 80 && ch.active; ++i) {
    ch.Step(0.008f, sp, agy::MotionTier::Spring);
  }
  assert(!ch.active);
  assert(std::fabs(ch.pos - 50.0f) < 0.5f);

  // Subtle tier: critically damped, zero overshoot.
  agy::SpringChannel subtle;
  subtle.Snap(0.0f);
  subtle.Retarget(100.0f, agy::MotionTier::Subtle);
  float maxPos = 0.0f;
  for (int i = 0; i < 60 && subtle.active; ++i) {
    subtle.Step(0.008f, sp, agy::MotionTier::Subtle);
    if (subtle.pos > maxPos) maxPos = subtle.pos;
  }
  assert(maxPos <= 100.5f);
  assert(std::fabs(subtle.pos - 100.0f) < 0.5f);

  // Off tier: instant snap.
  agy::SpringChannel off;
  off.Snap(10.0f);
  off.Retarget(180.0f, agy::MotionTier::Off);
  assert(!off.active && std::fabs(off.pos - 180.0f) < 1e-4f);
}

int main() {
  TestHotkeyParsing();
  TestMiniJsonParser();
  TestStateMachineClickVsDrag();
  TestFocusAndPinLifecycle();
  TestSideDockStateLifecycle();
  TestScreenCaptureHelpers();
  TestTaskbarFreeSlotSolver();
  TestFullscreenGeometryHelper();
  TestCardPopupPlacement();
  TestSpringAndOpticalThemes();
  TestSpringChannelRetargeting();
  TestMultiCapsuleQueueLayout();
  TestResolveAxisCollisions();
  std::cout << "[agy-island-tests] ALL C++ TESTS PASSED\n";
  return 0;
}
