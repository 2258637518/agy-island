#include "hover_pill_window.h"

#include <algorithm>
#include <cmath>

#include "dwrite_utils.h"
#include "host_utils.h"

namespace agy {
namespace {

constexpr wchar_t kHoverPillClassName[] = L"AgyIslandHoverPillWnd";
constexpr UINT WM_APP_HOVER_TICK = WM_APP + 61;

D2D1_COLOR_F PhaseColorFor(const OpticalThemePalette& pal, const std::wstring& phase) {
  if (phase == L"replied") return D2D1::ColorF(pal.okRgb, 1.0f);
  if (phase == L"thinking") return D2D1::ColorF(pal.thinkingRgb, 1.0f);
  if (phase == L"running_tool") return D2D1::ColorF(pal.toolRgb, 1.0f);
  if (phase == L"waiting_approval") return D2D1::ColorF(pal.warnRgb, 1.0f);
  return D2D1::ColorF(pal.idleRgb, 1.0f);
}

}  // namespace

HoverPillWindow::~HoverPillWindow() {
  StopAnim();
  if (hwnd_ && IsWindow(hwnd_)) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
  ReleaseDibBuffer();
  if (brush_) brush_->Release();
  if (dcTarget_) dcTarget_->Release();
  if (d2dFactory_) d2dFactory_->Release();
  if (fmtBadge_) fmtBadge_->Release();
  if (fmtTitle_) fmtTitle_->Release();
  if (dwriteFactory_) dwriteFactory_->Release();
}

LRESULT CALLBACK HoverPillWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  HoverPillWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    self = static_cast<HoverPillWindow*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<HoverPillWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) return self->HandleMessage(msg, wParam, lParam);
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT HoverPillWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
  if (msg == WM_NCHITTEST) return HTTRANSPARENT;
  if (msg == WM_APP_HOVER_TICK) {
    FrameConductor::Instance().NotifyTickConsumed(hwnd_, WM_APP_HOVER_TICK);
    TickAnimation();
    return 0;
  }
  return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

bool HoverPillWindow::Create(HINSTANCE hInst) {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.lpszClassName = kHoverPillClassName;
  RegisterClassExW(&wc);

  hwnd_ = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
      kHoverPillClassName,
      L"",
      WS_POPUP,
      0, 0, 160, 30,
      nullptr,
      nullptr,
      hInst,
      this);
  if (!hwnd_) return false;
  EnsureD2D();
  return true;
}

void HoverPillWindow::SetVisualStyle(
    ThemeId theme,
    MotionTier motionTier,
    int animFps,
    const ThemeOverrides& overrides) {
  theme_ = theme;
  motionTier_ = motionTier;
  animFps_ = std::clamp(animFps, 30, 120);
  themeOverrides_ = overrides;
  if (animating_ && hwnd_) {
    FrameConductor::Instance().Subscribe(hwnd_, WM_APP_HOVER_TICK, animFps_, FrameRateMode::HighFps);
  }
  if (visible_ && hwnd_ && !animating_) {
    RenderLayered(
        lastRect_.right - lastRect_.left,
        lastRect_.bottom - lastRect_.top,
        lastRect_.left,
        lastRect_.top,
        1.0f);
  }
}

void HoverPillWindow::EnsureD2D() {
  if (!d2dFactory_) {
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_);
  }
  if (!dwriteFactory_) {
    DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&dwriteFactory_));
  }
  if (dwriteFactory_ && !fmtBadge_) {
    CreateUiTextFormat(dwriteFactory_, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtBadge_);
    if (fmtBadge_) {
      fmtBadge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
      fmtBadge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      fmtBadge_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
  }
  if (dwriteFactory_ && !fmtTitle_) {
    CreateUiTextFormat(dwriteFactory_, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, &fmtTitle_);
    if (fmtTitle_) {
      fmtTitle_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
      fmtTitle_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      fmtTitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      IDWriteInlineObject* ellipsis = nullptr;
      if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fmtTitle_, &ellipsis)) && ellipsis) {
        fmtTitle_->SetTrimming(&trim, ellipsis);
        ellipsis->Release();
      }
    }
  }
  if (d2dFactory_ && !dcTarget_) {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (SUCCEEDED(d2dFactory_->CreateDCRenderTarget(&props, &dcTarget_)) && dcTarget_) {
      dcTarget_->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFF, 1.0f), &brush_);
    }
  }
}

void HoverPillWindow::EnsureDibBuffer(int w, int h) {
  if (w <= 0 || h <= 0) return;
  if (memDc_ && dib_ && w <= dibW_ && h <= dibH_) return;
  ReleaseDibBuffer();

  const int allocW = std::max(w, dibW_);
  const int allocH = std::max(h, dibH_);
  HDC screenDc = GetDC(nullptr);
  memDc_ = CreateCompatibleDC(screenDc);
  ReleaseDC(nullptr, screenDc);
  if (!memDc_) return;

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = allocW;
  bmi.bmiHeader.biHeight = -allocH;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  dib_ = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (dib_) {
    oldBmp_ = SelectObject(memDc_, dib_);
    dibW_ = allocW;
    dibH_ = allocH;
  }
}

void HoverPillWindow::ReleaseDibBuffer() {
  if (memDc_ && oldBmp_) {
    SelectObject(memDc_, oldBmp_);
    oldBmp_ = nullptr;
  }
  if (dib_) {
    DeleteObject(dib_);
    dib_ = nullptr;
  }
  if (memDc_) {
    DeleteDC(memDc_);
    memDc_ = nullptr;
  }
  dibW_ = 0;
  dibH_ = 0;
}

void HoverPillWindow::ShowAboveOrb(
    const RECT& orbRect,
    const CapsuleDisplayState& display,
    bool isPinned,
    int orbitCount,
    float dpiScale) {
  if (!hwnd_) return;
  EnsureD2D();
  display_ = display;
  isPinned_ = isPinned;
  orbitCount_ = orbitCount;
  dpiScale_ = std::max(1.0f, dpiScale);

  // Measure title width dynamically so the floating pill wraps tightly around short & long titles.
  float badgeW = 46.0f;
  float titleW = 120.0f;
  if (dwriteFactory_ && fmtBadge_ && !display_.phaseLabel.empty()) {
    IDWriteTextLayout* layout = nullptr;
    if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
            display_.phaseLabel.c_str(), static_cast<UINT32>(display_.phaseLabel.size()),
            fmtBadge_, 120.0f, 30.0f, &layout)) && layout) {
      DWRITE_TEXT_METRICS m{};
      if (SUCCEEDED(layout->GetMetrics(&m))) {
        badgeW = std::clamp(m.width + 2.0f, 30.0f, 76.0f);
      }
      layout->Release();
    }
  }
  const std::wstring title = display_.convTitle.empty() ? L"Agy Island" : display_.convTitle;
  if (dwriteFactory_ && fmtTitle_) {
    IDWriteTextLayout* layout = nullptr;
    if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
            title.c_str(), static_cast<UINT32>(title.size()),
            fmtTitle_, 240.0f, 30.0f, &layout)) && layout) {
      DWRITE_TEXT_METRICS m{};
      if (SUCCEEDED(layout->GetMetrics(&m))) {
        titleW = std::clamp(m.width + 4.0f, 44.0f, 210.0f);
      }
      layout->Release();
    }
  }

  const float pinExtra = isPinned_ ? 12.0f : 0.0f;
  const float pillWDip = std::clamp(24.0f + badgeW + 14.0f + titleW + 14.0f + pinExtra, 128.0f, 320.0f);
  const float pillHDip = 30.0f;
  const int w = static_cast<int>(std::lround(pillWDip * dpiScale_));
  const int h = static_cast<int>(std::lround(pillHDip * dpiScale_));
  const int gapPx = std::max(6, static_cast<int>(std::lround(8.0f * dpiScale_)));

  HMONITOR hMon = MonitorFromRect(&orbRect, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  if (hMon && GetMonitorInfoW(hMon, &mi)) {
    work = mi.rcWork;
  }

  const int orbCx = (orbRect.left + orbRect.right) / 2;
  int x = orbCx - w / 2;
  x = std::clamp(x, static_cast<int>(work.left + 8), std::max(static_cast<int>(work.left + 8), static_cast<int>(work.right - w - 8)));
  int y = std::min(static_cast<int>(orbRect.top) - h - gapPx, static_cast<int>(work.bottom) - h - 6);
  y = std::max(static_cast<int>(work.top + 8), y);

  lastRect_ = RECT{x, y, x + w, y + h};

  if (motionTier_ == MotionTier::Off) {
    StopAnim();
    xSpring_.Snap(static_cast<float>(x));
    ySpring_.Snap(static_cast<float>(y));
    wSpring_.Snap(static_cast<float>(w));
    alphaSpring_.Snap(1.0f);
    RenderLayered(w, h, x, y, 1.0f);
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    visible_ = true;
    return;
  }

  if (!visible_) {
    // First appearance: float up 6 DIP + fade in smoothly over ~120ms.
    const float liftPx = 6.0f * dpiScale_;
    xSpring_.Snap(static_cast<float>(x));
    wSpring_.Snap(static_cast<float>(w));
    ySpring_.Snap(static_cast<float>(y) + liftPx);
    alphaSpring_.Snap(0.05f);
    ySpring_.Retarget(static_cast<float>(y), motionTier_);
    alphaSpring_.Retarget(1.0f, motionTier_, 0.008f, 0.04f);
    RenderLayered(w, h, x, static_cast<int>(std::lround(ySpring_.pos)), alphaSpring_.pos);
    SetWindowPos(
        hwnd_, HWND_TOPMOST,
        x, static_cast<int>(std::lround(ySpring_.pos)), w, h,
        SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    visible_ = true;
    StartAnim();
  } else {
    // Cross-orb glide: keep pill visible and spring-interpolate x, y, and width smoothly.
    xSpring_.Retarget(static_cast<float>(x), motionTier_);
    ySpring_.Retarget(static_cast<float>(y), motionTier_);
    wSpring_.Retarget(static_cast<float>(w), motionTier_);
    alphaSpring_.Retarget(1.0f, motionTier_, 0.008f, 0.04f);
    const int curW = std::max(32, static_cast<int>(std::lround(wSpring_.pos)));
    RenderLayered(curW, h, static_cast<int>(std::lround(xSpring_.pos)), static_cast<int>(std::lround(ySpring_.pos)), std::clamp(alphaSpring_.pos, 0.05f, 1.0f));
    if (xSpring_.active || ySpring_.active || wSpring_.active || alphaSpring_.active) {
      StartAnim();
    }
  }
}

void HoverPillWindow::StartAnim() {
  if (!hwnd_) return;
  animating_ = true;
  lastTickQpc_ = AnimPacer::NowQpc();
  FrameConductor::Instance().Subscribe(hwnd_, WM_APP_HOVER_TICK, animFps_, FrameRateMode::HighFps);
}

void HoverPillWindow::StopAnim() {
  animating_ = false;
  if (hwnd_) {
    FrameConductor::Instance().Unsubscribe(hwnd_, WM_APP_HOVER_TICK);
  }
}

void HoverPillWindow::TickAnimation() {
  if (!hwnd_ || !visible_) {
    StopAnim();
    return;
  }
  const uint64_t nowQpc = AnimPacer::NowQpc();
  const float dtSec = (lastTickQpc_ > 0 && nowQpc >= lastTickQpc_)
      ? std::clamp(static_cast<float>(AnimPacer::ElapsedMsSince(lastTickQpc_)) * 0.001f, 0.001f, 0.05f)
      : (1.0f / static_cast<float>(std::max(30, animFps_)));
  lastTickQpc_ = nowQpc;

  const SpringParams sp = GetSpringPreset("snappy");
  const SpringParams fadeSp{540.0f, 46.0f, 1.0f, 140.0f};
  const bool a = xSpring_.Step(dtSec, sp, motionTier_);
  const bool b = ySpring_.Step(dtSec, sp, motionTier_);
  const bool c = wSpring_.Step(dtSec, sp, motionTier_);
  const bool d = alphaSpring_.Step(dtSec, fadeSp, motionTier_, 0.008f, 0.04f);

  const int h = std::max(16, static_cast<int>(lastRect_.bottom - lastRect_.top));
  const int curW = std::max(32, static_cast<int>(std::lround(wSpring_.pos)));
  const int curX = static_cast<int>(std::lround(xSpring_.pos));
  const int curY = static_cast<int>(std::lround(ySpring_.pos));
  const float alpha = std::clamp(alphaSpring_.pos, 0.05f, 1.0f);

  RenderLayered(curW, h, curX, curY, alpha);
  if (!a && !b && !c && !d) {
    StopAnim();
  }
}

void HoverPillWindow::Hide() {
  StopAnim();
  if (!visible_ || !hwnd_) return;
  ShowWindow(hwnd_, SW_HIDE);
  visible_ = false;
}

void HoverPillWindow::RenderLayered(int w, int h, int posX, int posY, float alpha) {
  if (!hwnd_ || !dcTarget_ || !brush_ || w <= 0 || h <= 0) return;
  EnsureDibBuffer(w, h);
  if (!memDc_ || !dib_) return;

  const ThemeId effTheme = ResolveEffectiveTheme(theme_, IsWindowsSystemLightTheme());
  const OpticalThemePalette pal = GetOpticalPalette(effTheme, themeOverrides_);
  const D2D1_COLOR_F phaseClr = PhaseColorFor(pal, display_.phase);

  RECT bindRect{0, 0, w, h};
  if (SUCCEEDED(dcTarget_->BindDC(memDc_, &bindRect))) {
    dcTarget_->BeginDraw();
    dcTarget_->SetDpi(96.0f * dpiScale_, 96.0f * dpiScale_);
    dcTarget_->Clear(D2D1::ColorF(0, 0.0f));

    const float dipW = static_cast<float>(w) / dpiScale_;
    const float dipH = static_cast<float>(h) / dpiScale_;
    const float radius = 10.0f;
    D2D1_ROUNDED_RECT bg = D2D1::RoundedRect(D2D1::RectF(1.0f, 1.0f, dipW - 1.0f, dipH - 1.0f), radius, radius);

    brush_->SetColor(D2D1::ColorF(pal.surfaceRgb, std::max(0.92f, pal.surfaceAlpha)));
    dcTarget_->FillRoundedRectangle(bg, brush_);

    // Top specular edge sheen.
    brush_->SetColor(D2D1::ColorF(pal.specularRgb, pal.specularAlpha));
    dcTarget_->DrawLine(
        D2D1::Point2F(radius + 2.0f, 1.6f),
        D2D1::Point2F(dipW - radius - 2.0f, 1.6f),
        brush_, 1.0f);

    // Crisp rim border.
    brush_->SetColor(D2D1::ColorF(pal.borderRgb, pal.borderHoverAlpha));
    dcTarget_->DrawRoundedRectangle(bg, brush_, 1.0f);

    // Status dot.
    const float dotX = 13.0f;
    const float dotY = dipH * 0.5f;
    D2D1_COLOR_F halo = phaseClr;
    halo.a = 0.24f;
    brush_->SetColor(halo);
    dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 5.6f, 5.6f), brush_);
    brush_->SetColor(phaseClr);
    dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 3.3f, 3.3f), brush_);

    // Phase label.
    float badgeW = 42.0f;
    const std::wstring badgeText = display_.phaseLabel.empty() ? L"空闲" : display_.phaseLabel;
    if (dwriteFactory_ && fmtBadge_) {
      IDWriteTextLayout* layout = nullptr;
      if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
              badgeText.c_str(), static_cast<UINT32>(badgeText.size()),
              fmtBadge_, 90.0f, dipH, &layout)) && layout) {
        DWRITE_TEXT_METRICS m{};
        if (SUCCEEDED(layout->GetMetrics(&m))) {
          badgeW = std::clamp(m.width + 2.0f, 28.0f, 76.0f);
        }
        layout->Release();
      }
      brush_->SetColor(display_.phase == L"idle" ? D2D1::ColorF(pal.textMutedRgb, 1.0f) : phaseClr);
      dcTarget_->DrawText(
          badgeText.c_str(), static_cast<UINT32>(badgeText.size()), fmtBadge_,
          D2D1::RectF(22.0f, 0.0f, 22.0f + badgeW + 2.0f, dipH), brush_);
    }

    // Subtle vertical divider.
    const float sepX = 22.0f + badgeW + 6.0f;
    brush_->SetColor(D2D1::ColorF(pal.borderRgb, pal.borderAlpha));
    dcTarget_->DrawLine(D2D1::Point2F(sepX, 8.0f), D2D1::Point2F(sepX, dipH - 8.0f), brush_, 1.0f);

    // Conversation title.
    const float rightReserve = isPinned_ ? 20.0f : 12.0f;
    const std::wstring title = display_.convTitle.empty() ? L"Agy Island" : display_.convTitle;
    if (fmtTitle_) {
      brush_->SetColor(D2D1::ColorF(pal.textPrimaryRgb, 0.96f));
      dcTarget_->DrawText(
          title.c_str(), static_cast<UINT32>(title.size()), fmtTitle_,
          D2D1::RectF(sepX + 8.0f, 0.0f, std::max(sepX + 20.0f, dipW - rightReserve), dipH), brush_);
    }

    if (isPinned_) {
      brush_->SetColor(D2D1::ColorF(pal.warnRgb, 0.95f));
      dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dipW - 10.5f, dipH * 0.5f), 2.5f, 2.5f), brush_);
    }

    dcTarget_->EndDraw();
  }

  HDC screenDc = GetDC(nullptr);
  if (screenDc) {
    POINT srcPt{0, 0};
    POINT dstPt{posX, posY};
    SIZE wndSize{w, h};
    const BYTE byteAlpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(alpha * 255.0f)), 0, 255));
    BLENDFUNCTION bf{AC_SRC_OVER, 0, byteAlpha, AC_SRC_ALPHA};
    UpdateLayeredWindow(hwnd_, screenDc, &dstPt, &wndSize, memDc_, &srcPt, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDc);
  }
}

}  // namespace agy
