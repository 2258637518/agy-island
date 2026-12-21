#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "anim_pacer.h"
#include "frame_conductor.h"
#include "spring_solver.h"
#include "state_machine.h"
#include "theme_tokens.h"

namespace agy {

struct CardButtonView {
  std::wstring id;
  std::wstring label;
  std::wstring variant;
  D2D1_RECT_F rect{};
  float measuredWidth = 0.0f;
};

struct MicroCardView {
  bool active = false;
  std::wstring cardId;
  std::wstring type;
  std::wstring title;
  std::wstring summary;
  std::vector<CardButtonView> actions;
};

/**
 * Independent zero-focus Direct2D popup bubble anchored beside CapsuleWindow.
 * Driven by 120Hz AnimPacer + analytical damped spring + 4-theme optical palette.
 */
class CardPopupWindow {
 public:
  struct Callbacks {
    std::function<void(const std::wstring& cardId, const std::wstring& actionId)> onCardAction;
    std::function<void(const std::wstring& cardId)> onBodyClick;
  };

  explicit CardPopupWindow(Callbacks cb);
  ~CardPopupWindow();

  bool Create(HINSTANCE hInst);
  HWND hwnd() const { return hwnd_; }
  bool isVisible() const { return shown_; }

  void SetVisualStyle(
      ThemeId theme,
      MotionTier motionTier,
      int animFps,
      const ThemeOverrides& overrides = {});

  void ShowOrUpdate(
      const MicroCardView& card,
      const RECT& anchorRect,
      const RECT& workArea,
      DockEdge edge,
      TaskbarDock tbDock,
      HWND taskbarHwnd,
      float dpiScale);
  void HideAnimated();
  void HideImmediate();
  void EnsureZOrder(HWND taskbarHwnd);

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
  LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

  void EnsureD2D();
  void ReleaseBrushes();
  void EnsureDibBuffer(int w, int h);
  void ReleaseDibBuffer();
  void EnsureMouseTracking();
  void StartAnimPacer();
  void StopAnimPacer();
  void TickAnimation();
  int HitTestButton(int clientX, int clientY) const;
  void RenderLayered(float alpha, int posX, int posY);

  Callbacks cb_;
  HWND hwnd_ = nullptr;
  MicroCardView card_;
  CardPopupPlacement placement_{};
  HWND taskbarHwnd_ = nullptr;
  TaskbarDock tbDock_ = TaskbarDock::None;
  float dpiScale_ = 1.0f;

  ThemeId theme_ = ThemeId::Obsidian;
  ThemeOverrides themeOverrides_{};
  MotionTier motionTier_ = MotionTier::Spring;
  int animFps_ = 120;

  bool shown_ = false;
  bool animating_ = false;
  bool hiding_ = false;
  SpringChannel progressSpring_{};
  uint64_t lastTickQpc_ = 0;

  int hoveredBtnIdx_ = -1;
  bool hoveredBody_ = false;
  bool trackingMouseLeave_ = false;
  std::wstring lastCardSig_;
  std::wstring lastBtnSig_;

  HDC memDc_ = nullptr;
  HBITMAP dib_ = nullptr;
  HGDIOBJ oldBmp_ = nullptr;
  int dibW_ = 0;
  int dibH_ = 0;

  ID2D1Factory* d2dFactory_ = nullptr;
  ID2D1DCRenderTarget* dcTarget_ = nullptr;
  ID2D1SolidColorBrush* dynamicBrush_ = nullptr;
  IDWriteFactory* dwriteFactory_ = nullptr;
  IDWriteTextFormat* fmtTitle_ = nullptr;
  IDWriteTextFormat* fmtBody_ = nullptr;
  IDWriteTextFormat* fmtBtn_ = nullptr;
};

}  // namespace agy
