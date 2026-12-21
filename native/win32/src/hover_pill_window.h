#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <string>

#include "anim_pacer.h"
#include "capsule_window.h"
#include "frame_conductor.h"
#include "spring_solver.h"
#include "theme_tokens.h"

namespace agy {

/**
 * Lightweight, click-through (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE) frosted-glass hover badge
 * shown directly above a hovered taskbar orb so multiple orbs stay rock-steady in place
 * while immediately identifying each orb's status and conversation title.
 */
class HoverPillWindow {
 public:
  HoverPillWindow() = default;
  ~HoverPillWindow();

  bool Create(HINSTANCE hInst);
  void SetVisualStyle(
      ThemeId theme,
      MotionTier motionTier = MotionTier::Spring,
      int animFps = 120,
      const ThemeOverrides& overrides = {});
  void ShowAboveOrb(
      const RECT& orbRect,
      const CapsuleDisplayState& display,
      bool isPinned,
      int orbitCount,
      float dpiScale);
  void Hide();
  HWND hwnd() const { return hwnd_; }
  bool isVisible() const { return visible_; }

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
  LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
  void EnsureD2D();
  void EnsureDibBuffer(int w, int h);
  void ReleaseDibBuffer();
  void StartAnim();
  void StopAnim();
  void TickAnimation();
  void RenderLayered(int w, int h, int posX, int posY, float alpha);

  HWND hwnd_ = nullptr;
  bool visible_ = false;
  bool animating_ = false;
  ThemeId theme_ = ThemeId::Obsidian;
  ThemeOverrides themeOverrides_{};
  MotionTier motionTier_ = MotionTier::Spring;
  int animFps_ = 120;
  CapsuleDisplayState display_;
  bool isPinned_ = false;
  int orbitCount_ = 0;
  float dpiScale_ = 1.0f;
  RECT lastRect_{};

  SpringChannel xSpring_{};
  SpringChannel ySpring_{};
  SpringChannel wSpring_{};
  SpringChannel alphaSpring_{};
  uint64_t lastTickQpc_ = 0;

  HDC memDc_ = nullptr;
  HBITMAP dib_ = nullptr;
  HGDIOBJ oldBmp_ = nullptr;
  int dibW_ = 0;
  int dibH_ = 0;

  ID2D1Factory* d2dFactory_ = nullptr;
  ID2D1DCRenderTarget* dcTarget_ = nullptr;
  ID2D1SolidColorBrush* brush_ = nullptr;
  IDWriteFactory* dwriteFactory_ = nullptr;
  IDWriteTextFormat* fmtBadge_ = nullptr;
  IDWriteTextFormat* fmtTitle_ = nullptr;
};

}  // namespace agy
