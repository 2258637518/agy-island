#include "card_popup_window.h"

#include <windowsx.h>
#include <algorithm>
#include <cmath>

#include "dwrite_utils.h"
#include "taskbar_utils.h"

namespace agy {
namespace {

constexpr wchar_t kCardPopupClass[] = L"AgyIslandCardPopupWindow";
constexpr UINT WM_APP_CARD_TICK = WM_APP + 51;
constexpr float kExitDurationMs = 135.0f;

float EaseInCubic(float t) {
  const float c = std::clamp(t, 0.0f, 1.0f);
  return c * c * c;
}

D2D1_COLOR_F CardAccentColor(const std::wstring& type, const OpticalThemePalette& p) {
  if (type == L"tool_approval") return D2D1::ColorF(p.warnRgb, 1.0f);
  if (type == L"host_attention") return D2D1::ColorF(p.primaryRgb, 1.0f);
  return D2D1::ColorF(p.okRgb, 1.0f);
}

std::wstring BuildCardSignature(const MicroCardView& c, float dpiScale, int anchorEdge, ThemeId theme) {
  std::wstring sig = c.cardId + L"|" + c.type + L"|" + c.title + L"|" + c.summary + L"|" +
      std::to_wstring(anchorEdge) + L"|" + std::to_wstring(static_cast<int>(theme)) + L"|" +
      std::to_wstring(static_cast<int>(std::lround(dpiScale * 100.0f)));
  for (const auto& a : c.actions) {
    sig += L"|" + a.id + L":" + a.label + L":" + a.variant;
  }
  return sig;
}

}  // namespace

CardPopupWindow::CardPopupWindow(Callbacks cb) : cb_(std::move(cb)) {}

CardPopupWindow::~CardPopupWindow() {
  StopAnimPacer();
  ReleaseDibBuffer();
  ReleaseBrushes();
  if (fmtBtn_) fmtBtn_->Release();
  if (fmtBody_) fmtBody_->Release();
  if (fmtTitle_) fmtTitle_->Release();
  if (dwriteFactory_) dwriteFactory_->Release();
  if (dcTarget_) dcTarget_->Release();
  if (d2dFactory_) d2dFactory_->Release();
  if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

bool CardPopupWindow::Create(HINSTANCE hInst) {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = CardPopupWindow::WndProc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
  wc.lpszClassName = kCardPopupClass;
  RegisterClassExW(&wc);

  hwnd_ = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
      kCardPopupClass,
      L"Agy Island 通知",
      WS_POPUP,
      0, 0, 360, 86,
      nullptr,
      nullptr,
      hInst,
      this);
  if (!hwnd_) return false;
  EnsureD2D();
  return true;
}

void CardPopupWindow::SetVisualStyle(
    ThemeId theme,
    MotionTier motionTier,
    int animFps,
    const ThemeOverrides& overrides) {
  const bool themeChanged = (theme_ != theme || themeOverrides_ != overrides);
  theme_ = theme;
  themeOverrides_ = overrides;
  motionTier_ = motionTier;
  animFps_ = std::clamp(animFps, 30, 120);
  if (animating_ && hwnd_) {
    FrameConductor::Instance().Subscribe(hwnd_, WM_APP_CARD_TICK, animFps_, FrameRateMode::HighFps);
  }
  if (themeChanged && shown_ && !animating_) {
    lastCardSig_.clear();
    RenderLayered(1.0f, placement_.rect.left, placement_.rect.top);
  }
}

void CardPopupWindow::ReleaseBrushes() {
  if (dynamicBrush_) { dynamicBrush_->Release(); dynamicBrush_ = nullptr; }
}

void CardPopupWindow::ReleaseDibBuffer() {
  if (memDc_) {
    if (oldBmp_) {
      SelectObject(memDc_, oldBmp_);
      oldBmp_ = nullptr;
    }
    DeleteDC(memDc_);
    memDc_ = nullptr;
  }
  if (dib_) {
    DeleteObject(dib_);
    dib_ = nullptr;
  }
  dibW_ = 0;
  dibH_ = 0;
}

void CardPopupWindow::EnsureDibBuffer(int w, int h) {
  // Grow-only capacity cache avoids GDI reallocation stutter during animated transitions.
  if (memDc_ && dib_ && dibW_ >= w && dibH_ >= h) return;
  const int capW = std::max(w, dibW_);
  const int capH = std::max(h, dibH_);
  ReleaseDibBuffer();

  HDC screenDc = GetDC(nullptr);
  if (!screenDc) return;
  memDc_ = CreateCompatibleDC(screenDc);
  if (memDc_) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = capW;
    bmi.bmiHeader.biHeight = -capH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    dib_ = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib_) {
      oldBmp_ = SelectObject(memDc_, dib_);
      dibW_ = capW;
      dibH_ = capH;
    } else {
      DeleteDC(memDc_);
      memDc_ = nullptr;
    }
  }
  ReleaseDC(nullptr, screenDc);
}

void CardPopupWindow::EnsureD2D() {
  if (!d2dFactory_) {
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_);
  }
  if (d2dFactory_ && !dcTarget_) {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f,
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);
    d2dFactory_->CreateDCRenderTarget(&props, &dcTarget_);
  }
  if (dcTarget_ && !dynamicBrush_) {
    dcTarget_->CreateSolidColorBrush(D2D1::ColorF(0x34D399, 1.0f), &dynamicBrush_);
  }
  if (!dwriteFactory_) {
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory_));
  }
  if (dwriteFactory_ && !fmtTitle_) {
    CreateUiTextFormat(dwriteFactory_, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtTitle_);
    if (fmtTitle_) {
      fmtTitle_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      fmtTitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      IDWriteInlineObject* ellipsis = nullptr;
      if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fmtTitle_, &ellipsis))) {
        fmtTitle_->SetTrimming(&trim, ellipsis);
        ellipsis->Release();
      }
    }
  }
  if (dwriteFactory_ && !fmtBody_) {
    CreateUiTextFormat(dwriteFactory_, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, &fmtBody_);
    if (fmtBody_) {
      fmtBody_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
      fmtBody_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
      DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      IDWriteInlineObject* ellipsis = nullptr;
      if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fmtBody_, &ellipsis))) {
        fmtBody_->SetTrimming(&trim, ellipsis);
        ellipsis->Release();
      }
    }
  }
  if (dwriteFactory_ && !fmtBtn_) {
    CreateUiTextFormat(dwriteFactory_, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtBtn_);
    if (fmtBtn_) {
      fmtBtn_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      fmtBtn_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
      fmtBtn_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
  }
}

void CardPopupWindow::EnsureMouseTracking() {
  if (trackingMouseLeave_ || !hwnd_) return;
  TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
  if (TrackMouseEvent(&tme)) {
    trackingMouseLeave_ = true;
  }
}

void CardPopupWindow::StartAnimPacer() {
  if (!hwnd_) return;
  animating_ = true;
  lastTickQpc_ = AnimPacer::NowQpc();
  FrameConductor::Instance().Subscribe(hwnd_, WM_APP_CARD_TICK, animFps_, FrameRateMode::HighFps);
}

void CardPopupWindow::StopAnimPacer() {
  animating_ = false;
  if (hwnd_) {
    FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_CARD_TICK);
  }
}

void CardPopupWindow::EnsureZOrder(HWND taskbarHwnd) {
  if (!hwnd_ || !shown_) return;
  if (tbDock_ != TaskbarDock::None && taskbarHwnd && IsWindow(taskbarHwnd)) {
    PinWindowJustAboveTaskbar(taskbarHwnd, hwnd_);
  } else {
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  }
}

void CardPopupWindow::ShowOrUpdate(
    const MicroCardView& card,
    const RECT& anchorRect,
    const RECT& workArea,
    DockEdge edge,
    TaskbarDock tbDock,
    HWND taskbarHwnd,
    float dpiScale) {
  if (!hwnd_) return;
  dpiScale_ = dpiScale;
  tbDock_ = tbDock;
  taskbarHwnd_ = taskbarHwnd;

  const bool hasActions = !card.actions.empty();
  const float cardWDip = hasActions ? 386.0f : 352.0f;
  const float cardHDip = hasActions ? 92.0f : 68.0f;
  const int cardW = static_cast<int>(std::lround(cardWDip * dpiScale_));
  const int cardH = static_cast<int>(std::lround(cardHDip * dpiScale_));
  const int gapPx = std::max(6, static_cast<int>(std::lround(8.0f * dpiScale_)));
  const int slidePx = std::max(8, static_cast<int>(std::lround(14.0f * dpiScale_)));

  const CardPopupPlacement nextPlacement =
      ComputeCardPopupPlacement(anchorRect, workArea, edge, tbDock, cardW, cardH, gapPx, slidePx);
  const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
  const std::wstring nextSig = BuildCardSignature(card, dpiScale_, nextPlacement.anchorEdge, effTheme);

  const bool isNewCard = !shown_ || hiding_ || (card.cardId != card_.cardId);
  const bool rectMoved = !EqualRect(&placement_.rect, &nextPlacement.rect);

  card_ = card;
  placement_ = nextPlacement;

  if (isNewCard) {
    hoveredBtnIdx_ = -1;
    hoveredBody_ = false;
    hiding_ = false;
    lastCardSig_ = nextSig;
    shown_ = true;

    if (motionTier_ == MotionTier::Off) {
      StopAnimPacer();
      progressSpring_.Snap(1.0f);
      RenderLayered(1.0f, placement_.rect.left, placement_.rect.top);
      ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
      EnsureZOrder(taskbarHwnd_);
      return;
    }

    if (!animating_) {
      progressSpring_.Snap(std::clamp(progressSpring_.pos, 0.0f, 1.0f));
    }
    progressSpring_.Retarget(1.0f, motionTier_, 0.004f, 0.02f);
    const float p = std::clamp(progressSpring_.pos, 0.0f, 1.0f);
    const int curX = placement_.rect.left + static_cast<int>(std::lround(placement_.slideOffsetX * (1.0f - p)));
    const int curY = placement_.rect.top + static_cast<int>(std::lround(placement_.slideOffsetY * (1.0f - p)));
    RenderLayered(std::max(0.05f, p), curX, curY);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    EnsureZOrder(taskbarHwnd_);
    StartAnimPacer();
    return;
  }

  if (nextSig != lastCardSig_ || rectMoved) {
    lastCardSig_ = nextSig;
    const float p = std::clamp(progressSpring_.pos, 0.05f, 1.0f);
    const int curX = placement_.rect.left + static_cast<int>(std::lround(placement_.slideOffsetX * (1.0f - progressSpring_.pos)));
    const int curY = placement_.rect.top + static_cast<int>(std::lround(placement_.slideOffsetY * (1.0f - progressSpring_.pos)));
    RenderLayered(p, curX, curY);
    EnsureZOrder(taskbarHwnd_);
  }
}

void CardPopupWindow::HideAnimated() {
  if (!hwnd_ || !shown_ || hiding_) return;
  if (motionTier_ == MotionTier::Off) {
    HideImmediate();
    return;
  }
  hiding_ = true;
  progressSpring_.Retarget(0.0f, motionTier_, 0.004f, 0.02f);
  StartAnimPacer();
}

void CardPopupWindow::HideImmediate() {
  StopAnimPacer();
  hiding_ = false;
  progressSpring_.Snap(0.0f);
  hoveredBtnIdx_ = -1;
  hoveredBody_ = false;
  trackingMouseLeave_ = false;
  lastCardSig_.clear();
  if (hwnd_ && shown_) {
    ShowWindow(hwnd_, SW_HIDE);
  }
  shown_ = false;
}

void CardPopupWindow::TickAnimation() {
  if (!hwnd_ || !shown_) {
    StopAnimPacer();
    return;
  }
  const uint64_t nowQpc = AnimPacer::NowQpc();
  const float dtSec = (lastTickQpc_ > 0 && nowQpc >= lastTickQpc_)
      ? std::clamp(static_cast<float>(AnimPacer::ElapsedMsSince(lastTickQpc_)) * 0.001f, 0.001f, 0.05f)
      : (1.0f / static_cast<float>(std::max(30, animFps_)));
  lastTickQpc_ = nowQpc;

  const SpringParams sp = hiding_ ? SpringParams{520.0f, 44.0f, 1.0f, 160.0f} : GetSpringPreset("snappy");
  const bool stillActive = progressSpring_.Step(dtSec, sp, motionTier_, 0.004f, 0.02f);
  const float pos = progressSpring_.pos;

  if (!hiding_) {
    const float alpha = std::clamp(pos, 0.05f, 1.0f);
    const int curX = placement_.rect.left + static_cast<int>(std::lround(placement_.slideOffsetX * (1.0f - pos)));
    const int curY = placement_.rect.top + static_cast<int>(std::lround(placement_.slideOffsetY * (1.0f - pos)));
    if (!stillActive) {
      progressSpring_.Snap(1.0f);
      RenderLayered(1.0f, placement_.rect.left, placement_.rect.top);
      StopAnimPacer();
    } else {
      RenderLayered(alpha, curX, curY);
    }
  } else {
    if (!stillActive || pos <= 0.02f) {
      HideImmediate();
      return;
    }
    const float alpha = std::clamp(pos, 0.0f, 1.0f);
    const int curX = placement_.rect.left + static_cast<int>(std::lround(placement_.slideOffsetX * (1.0f - pos)));
    const int curY = placement_.rect.top + static_cast<int>(std::lround(placement_.slideOffsetY * (1.0f - pos)));
    RenderLayered(alpha, curX, curY);
  }
}

int CardPopupWindow::HitTestButton(int clientX, int clientY) const {
  const float dipX = static_cast<float>(clientX) / dpiScale_;
  const float dipY = static_cast<float>(clientY) / dpiScale_;
  for (size_t i = 0; i < card_.actions.size(); ++i) {
    const auto& r = card_.actions[i].rect;
    if (dipX >= r.left && dipX <= r.right && dipY >= r.top && dipY <= r.bottom) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

void CardPopupWindow::RenderLayered(float alpha, int posX, int posY) {
  if (!hwnd_ || !dcTarget_ || !dynamicBrush_) return;
  const int w = placement_.rect.right - placement_.rect.left;
  const int h = placement_.rect.bottom - placement_.rect.top;
  if (w <= 0 || h <= 0) return;

  EnsureDibBuffer(w, h);
  if (!memDc_ || !dib_) return;

  const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
  const OpticalThemePalette pal = GetOpticalPalette(effTheme, themeOverrides_);

  RECT rc{0, 0, w, h};
  if (SUCCEEDED(dcTarget_->BindDC(memDc_, &rc))) {
    dcTarget_->BeginDraw();
    dcTarget_->SetTransform(D2D1::Matrix3x2F::Scale(dpiScale_, dpiScale_));
    dcTarget_->Clear(D2D1::ColorF(0, 0.0f));

    const float dipW = static_cast<float>(w) / dpiScale_;
    const float dipH = static_cast<float>(h) / dpiScale_;
    const D2D1_COLOR_F accent = CardAccentColor(card_.type, pal);

    D2D1_ROUNDED_RECT bgRect = D2D1::RoundedRect(
        D2D1::RectF(1.0f, 1.0f, dipW - 1.0f, dipH - 1.0f), 12.0f, 12.0f);

    dynamicBrush_->SetColor(D2D1::ColorF(pal.surfaceRgb, pal.surfaceAlpha));
    dcTarget_->FillRoundedRectangle(bgRect, dynamicBrush_);

    // Top 1px specular bevel highlight (Obsidian Prism directional light catch).
    dynamicBrush_->SetColor(D2D1::ColorF(pal.specularRgb, pal.specularAlpha));
    dcTarget_->DrawLine(
        D2D1::Point2F(13.0f, 1.7f),
        D2D1::Point2F(dipW - 13.0f, 1.7f),
        dynamicBrush_, 1.0f);

    // Subtle border blended with urgency accent on hover.
    D2D1_COLOR_F edgeStroke = hoveredBody_
        ? D2D1::ColorF(accent.r, accent.g, accent.b, pal.isLight ? 0.45f : 0.42f)
        : D2D1::ColorF(pal.borderRgb, pal.borderAlpha);
    dynamicBrush_->SetColor(edgeStroke);
    dcTarget_->DrawRoundedRectangle(bgRect, dynamicBrush_, 1.0f);

    // Directional accent beacon on the edge facing the stationary capsule/orb.
    D2D1_COLOR_F beacon = accent;
    beacon.a = 0.85f;
    dynamicBrush_->SetColor(beacon);
    if (placement_.anchorEdge == 2) {
      dcTarget_->FillRoundedRectangle(
          D2D1::RoundedRect(D2D1::RectF(1.8f, 14.0f, 4.3f, dipH - 14.0f), 1.25f, 1.25f), dynamicBrush_);
    } else if (placement_.anchorEdge == 3) {
      dcTarget_->FillRoundedRectangle(
          D2D1::RoundedRect(D2D1::RectF(dipW - 4.3f, 14.0f, dipW - 1.8f, dipH - 14.0f), 1.25f, 1.25f), dynamicBrush_);
    } else if (placement_.anchorEdge == 1) {
      dcTarget_->FillRoundedRectangle(
          D2D1::RoundedRect(D2D1::RectF(dipW * 0.5f - 22.0f, 1.8f, dipW * 0.5f + 22.0f, 4.1f), 1.2f, 1.2f), dynamicBrush_);
    } else {
      const float bx = (tbDock_ == TaskbarDock::Right) ? (dipW - 58.0f) : 16.0f;
      dcTarget_->FillRoundedRectangle(
          D2D1::RoundedRect(D2D1::RectF(bx, dipH - 4.1f, bx + 42.0f, dipH - 1.8f), 1.2f, 1.2f), dynamicBrush_);
    }

    // Header dot + title
    dynamicBrush_->SetColor(accent);
    dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(17.0f, 19.0f), 4.0f, 4.0f), dynamicBrush_);
    dcTarget_->DrawText(
        card_.title.c_str(), static_cast<UINT32>(card_.title.size()), fmtTitle_,
        D2D1::RectF(27.0f, 8.0f, dipW - 14.0f, 30.0f), dynamicBrush_);

    // Summary body
    const float bodyBottom = card_.actions.empty() ? (dipH - 10.0f) : (dipH - 36.0f);
    dynamicBrush_->SetColor(D2D1::ColorF(pal.textPrimaryRgb, 1.0f));
    dcTarget_->DrawText(
        card_.summary.c_str(), static_cast<UINT32>(card_.summary.size()), fmtBody_,
        D2D1::RectF(14.0f, 30.0f, dipW - 14.0f, bodyBottom), dynamicBrush_);

    // Action buttons (with cached DirectWrite text layout measurement)
    std::wstring btnSig;
    for (const auto& a : card_.actions) {
      btnSig += a.label + L"|";
    }
    const bool needMeasure = (btnSig != lastBtnSig_);
    if (needMeasure) {
      lastBtnSig_ = btnSig;
    }

    float curRight = dipW - 12.0f;
    for (int i = static_cast<int>(card_.actions.size()) - 1; i >= 0; --i) {
      auto& act = card_.actions[i];
      if (needMeasure || act.measuredWidth <= 0.0f) {
        float wDip = std::max(54.0f, static_cast<float>(act.label.size()) * 11.5f + 22.0f);
        if (dwriteFactory_ && fmtBtn_ && !act.label.empty()) {
          IDWriteTextLayout* layout = nullptr;
          if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                  act.label.c_str(), static_cast<UINT32>(act.label.size()),
                  fmtBtn_, 220.0f, 24.0f, &layout)) && layout) {
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(layout->GetMetrics(&m))) {
              wDip = std::clamp(m.width + 24.0f, 54.0f, 180.0f);
            }
            layout->Release();
          }
        }
        act.measuredWidth = wDip;
      }
      const float btnW = act.measuredWidth;
      const float btnH = 24.0f;
      const float top = dipH - btnH - 9.0f;
      act.rect = D2D1::RectF(curRight - btnW, top, curRight, top + btnH);
      curRight -= (btnW + 8.0f);

      D2D1_COLOR_F fill = pal.isLight ? D2D1::ColorF(0xEDF2F9, 1.0f) : D2D1::ColorF(0x22252F, 1.0f);
      D2D1_COLOR_F stroke = D2D1::ColorF(pal.borderRgb, pal.borderAlpha);
      D2D1_COLOR_F fg = D2D1::ColorF(pal.textPrimaryRgb, 1.0f);

      if (act.variant == L"primary") {
        fill = D2D1::ColorF(pal.primaryRgb, hoveredBtnIdx_ == i ? 0.90f : 1.0f);
        stroke = D2D1::ColorF(pal.primaryRgb, 0.85f);
        fg = D2D1::ColorF(0xFFFFFF, 1.0f);
      } else if (act.variant == L"danger") {
        fill = D2D1::ColorF(pal.dangerRgb, hoveredBtnIdx_ == i ? 0.92f : 0.80f);
        stroke = D2D1::ColorF(pal.dangerRgb, 0.85f);
        fg = D2D1::ColorF(0xFFFFFF, 1.0f);
      } else if (hoveredBtnIdx_ == i) {
        fill = pal.isLight ? D2D1::ColorF(0xE1E9F4, 1.0f) : D2D1::ColorF(0x2E3342, 1.0f);
        stroke = D2D1::ColorF(pal.borderRgb, pal.borderHoverAlpha);
      }

      D2D1_ROUNDED_RECT btnRr = D2D1::RoundedRect(act.rect, 6.0f, 6.0f);
      dynamicBrush_->SetColor(fill);
      dcTarget_->FillRoundedRectangle(btnRr, dynamicBrush_);
      dynamicBrush_->SetColor(stroke);
      dcTarget_->DrawRoundedRectangle(btnRr, dynamicBrush_, 1.0f);
      dynamicBrush_->SetColor(fg);
      dcTarget_->DrawText(act.label.c_str(), static_cast<UINT32>(act.label.size()), fmtBtn_, act.rect, dynamicBrush_);
    }

    dcTarget_->EndDraw();
  }

  HDC screenDc = GetDC(nullptr);
  if (screenDc) {
    POINT ptSrc{0, 0};
    SIZE sz{w, h};
    POINT ptDst{posX, posY};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(alpha * 255.0f)), 0, 255));
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd_, screenDc, &ptDst, &sz, memDc_, &ptSrc, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, screenDc);
  }
}

LRESULT CALLBACK CardPopupWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  CardPopupWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    self = static_cast<CardPopupWindow*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<CardPopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) {
    return self->HandleMessage(msg, wParam, lParam);
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CardPopupWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;

    case WM_APP_CARD_TICK:
      FrameConductor::Instance().NotifyTickConsumed(hwnd_, WM_APP_CARD_TICK);
      TickAnimation();
      return 0;

    case WM_MOUSEMOVE: {
      EnsureMouseTracking();
      const int idx = HitTestButton(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
      if (idx != hoveredBtnIdx_ || !hoveredBody_) {
        hoveredBtnIdx_ = idx;
        hoveredBody_ = true;
        if (!animating_ && shown_) {
          RenderLayered(1.0f, placement_.rect.left, placement_.rect.top);
        }
      }
      return 0;
    }

    case WM_MOUSELEAVE:
      trackingMouseLeave_ = false;
      if (hoveredBtnIdx_ != -1 || hoveredBody_) {
        hoveredBtnIdx_ = -1;
        hoveredBody_ = false;
        if (!animating_ && shown_) {
          RenderLayered(1.0f, placement_.rect.left, placement_.rect.top);
        }
      }
      return 0;

    case WM_LBUTTONUP: {
      const int idx = HitTestButton(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
      if (idx >= 0 && idx < static_cast<int>(card_.actions.size())) {
        const std::wstring cardId = card_.cardId;
        const std::wstring actionId = card_.actions[idx].id;
        HideAnimated();
        if (cb_.onCardAction) cb_.onCardAction(cardId, actionId);
      } else if (card_.type == L"turn_complete") {
        const std::wstring cardId = card_.cardId;
        HideAnimated();
        if (cb_.onBodyClick) cb_.onBodyClick(cardId);
      }
      return 0;
    }

    case WM_RBUTTONUP:
    case WM_MBUTTONUP: {
      const std::wstring cardId = card_.cardId;
      HideAnimated();
      if (cb_.onCardAction) cb_.onCardAction(cardId, L"dismiss");
      return 0;
    }

    default:
      break;
  }
  return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace agy
