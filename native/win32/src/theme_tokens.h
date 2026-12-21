#pragma once

#include <windows.h>
#include <d2d1.h>
#include <algorithm>
#include <cstdint>
#include <string>

namespace agy {

enum class ThemeId {
  Obsidian = 0,  // Flagship neutral dark
  Titanium = 1,  // Deep indigo prism dark
  Warm = 2,      // Warm charcoal editorial dark
  Daylight = 3,  // Clean mineral crystal light
  Auto = 4,      // Follows Windows AppsUseLightTheme (Obsidian <-> Daylight)
  Custom = 5,    // User-defined custom surface + accent palette
};

struct ThemeOverrides {
  bool hasAccent = false;
  uint32_t accentRgb = 0x5B89D6;
  bool hasSurface = false;
  uint32_t surfaceRgb = 0x121826;

  bool operator==(const ThemeOverrides& o) const {
    return hasAccent == o.hasAccent &&
           accentRgb == o.accentRgb &&
           hasSurface == o.hasSurface &&
           surfaceRgb == o.surfaceRgb;
  }
  bool operator!=(const ThemeOverrides& o) const {
    return !(*this == o);
  }
};

struct OpticalThemePalette {
  bool isLight = false;
  uint32_t surfaceRgb = 0x151519;        // primary capsule/card surface
  float surfaceAlpha = 0.95f;
  uint32_t taskbarSurfaceRgb = 0x151519; // taskbar widget fill
  float taskbarSurfaceAlpha = 0.94f;
  uint32_t inlineSurfaceRgb = 0x111A18;  // inline taskbar summary fill
  uint32_t trackRgb = 0x0B0D10;          // slim glow bar track
  uint32_t borderRgb = 0xFFFFFF;
  float borderAlpha = 0.14f;
  float borderHoverAlpha = 0.24f;
  uint32_t specularRgb = 0xFFFFFF;       // top 1px specular bevel highlight
  float specularAlpha = 0.12f;
  uint32_t sheenTopRgb = 0xFFFFFF;       // subtle top-down light wash
  float sheenTopAlpha = 0.045f;
  uint32_t textPrimaryRgb = 0xF2F2F5;
  uint32_t textMutedRgb = 0x98A2B3;
  uint32_t primaryRgb = 0x5B89D6;
  uint32_t okRgb = 0x50A37B;
  uint32_t warnRgb = 0xF2B84B;
  uint32_t dangerRgb = 0xE5534B;
  uint32_t idleRgb = 0x7A8396;
  uint32_t thinkingRgb = 0x4C8DF6;       // prism cobalt
  uint32_t toolRgb = 0x9B72CB;           // prism iris
};

inline ThemeId ParseThemeId(const std::string& raw) {
  if (raw == "titanium") return ThemeId::Titanium;
  if (raw == "warm") return ThemeId::Warm;
  if (raw == "daylight") return ThemeId::Daylight;
  if (raw == "auto") return ThemeId::Auto;
  if (raw == "custom") return ThemeId::Custom;
  return ThemeId::Obsidian;
}

inline bool ParseHexRgb(const std::string& raw, uint32_t& outRgb) {
  if (raw.size() != 7 || raw[0] != '#') return false;
  uint32_t val = 0;
  for (size_t i = 1; i < 7; ++i) {
    char c = raw[i];
    uint32_t nib = 0;
    if (c >= '0' && c <= '9') nib = static_cast<uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f') nib = static_cast<uint32_t>(10 + (c - 'a'));
    else if (c >= 'A' && c <= 'F') nib = static_cast<uint32_t>(10 + (c - 'A'));
    else return false;
    val = (val << 4) | nib;
  }
  outRgb = val;
  return true;
}

inline uint32_t BlendRgb(uint32_t a, uint32_t b, float t) {
  const float c = std::clamp(t, 0.0f, 1.0f);
  const int ar = static_cast<int>((a >> 16) & 0xFF);
  const int ag = static_cast<int>((a >> 8) & 0xFF);
  const int ab = static_cast<int>(a & 0xFF);
  const int br = static_cast<int>((b >> 16) & 0xFF);
  const int bg = static_cast<int>((b >> 8) & 0xFF);
  const int bb = static_cast<int>(b & 0xFF);
  const uint32_t r = static_cast<uint32_t>(std::clamp(static_cast<int>(ar + (br - ar) * c + 0.5f), 0, 255));
  const uint32_t g = static_cast<uint32_t>(std::clamp(static_cast<int>(ag + (bg - ag) * c + 0.5f), 0, 255));
  const uint32_t bl = static_cast<uint32_t>(std::clamp(static_cast<int>(ab + (bb - ab) * c + 0.5f), 0, 255));
  return (r << 16) | (g << 8) | bl;
}

inline float PerceivedLuminance(uint32_t rgb) {
  const float r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
  const float g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
  const float b = static_cast<float>(rgb & 0xFF) / 255.0f;
  return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

inline bool IsWindowsSystemLightTheme() {
  DWORD value = 0;
  DWORD size = sizeof(value);
  const LSTATUS st = RegGetValueW(
      HKEY_CURRENT_USER,
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
      L"AppsUseLightTheme",
      RRF_RT_REG_DWORD,
      nullptr,
      &value,
      &size);
  return (st == ERROR_SUCCESS && value != 0);
}

inline ThemeId ResolveEffectiveTheme(ThemeId requested, bool systemIsLight) {
  if (requested == ThemeId::Auto) {
    return systemIsLight ? ThemeId::Daylight : ThemeId::Obsidian;
  }
  return requested;
}

inline OpticalThemePalette GetOpticalPalette(ThemeId effective, const ThemeOverrides& overrides = {}) {
  OpticalThemePalette p{};
  switch (effective) {
    case ThemeId::Custom: {
      const uint32_t base = overrides.hasSurface ? overrides.surfaceRgb : 0x121826;
      const bool light = PerceivedLuminance(base) >= 0.56f;
      p.isLight = light;
      p.surfaceRgb = base;
      p.surfaceAlpha = 0.96f;
      p.taskbarSurfaceRgb = light ? BlendRgb(base, 0xFFFFFF, 0.14f) : BlendRgb(base, 0x000000, 0.06f);
      p.taskbarSurfaceAlpha = 0.95f;
      p.inlineSurfaceRgb = BlendRgb(base, light ? 0xE6FAF0 : 0x102820, light ? 0.28f : 0.34f);
      p.trackRgb = light ? BlendRgb(base, 0xCBD5E1, 0.35f) : BlendRgb(base, 0x000000, 0.42f);
      p.borderRgb = light ? 0x0F172A : 0xFFFFFF;
      p.borderAlpha = light ? 0.14f : 0.14f;
      p.borderHoverAlpha = light ? 0.26f : 0.26f;
      p.specularRgb = 0xFFFFFF;
      p.specularAlpha = light ? 0.90f : 0.13f;
      p.sheenTopRgb = 0xFFFFFF;
      p.sheenTopAlpha = light ? 0.50f : 0.05f;
      p.textPrimaryRgb = light ? 0x0F172A : 0xF3F5FA;
      p.textMutedRgb = light ? 0x52627A : 0x9AA5BA;
      p.primaryRgb = light ? 0x2563EB : 0x5B89D6;
      p.okRgb = light ? 0x168055 : 0x50A37B;
      p.warnRgb = light ? 0xD97706 : 0xF2B84B;
      p.dangerRgb = light ? 0xDC2626 : 0xE5534B;
      p.idleRgb = light ? 0x64748B : 0x828FA6;
      p.thinkingRgb = p.primaryRgb;
      p.toolRgb = light ? 0x7C3AED : 0x9B72CB;
      break;
    }
    case ThemeId::Titanium:
      p.isLight = false;
      p.surfaceRgb = 0x111522;
      p.surfaceAlpha = 0.96f;
      p.taskbarSurfaceRgb = 0x121625;
      p.taskbarSurfaceAlpha = 0.95f;
      p.inlineSurfaceRgb = 0x0E1B1F;
      p.trackRgb = 0x080A10;
      p.borderRgb = 0xA6BCF8;
      p.borderAlpha = 0.17f;
      p.borderHoverAlpha = 0.30f;
      p.specularRgb = 0xBED2FF;
      p.specularAlpha = 0.14f;
      p.sheenTopRgb = 0x82A4FF;
      p.sheenTopAlpha = 0.055f;
      p.textPrimaryRgb = 0xEEF1FA;
      p.textMutedRgb = 0x9AA3BC;
      p.primaryRgb = 0x669DF6;
      p.okRgb = 0x46A778;
      p.warnRgb = 0xF2B84B;
      p.dangerRgb = 0xE5534B;
      p.idleRgb = 0x808AA8;
      p.thinkingRgb = 0x669DF6;
      p.toolRgb = 0xA37EE6;
      break;

    case ThemeId::Warm:
      p.isLight = false;
      p.surfaceRgb = 0x1B1A18;
      p.surfaceAlpha = 0.96f;
      p.taskbarSurfaceRgb = 0x1C1B19;
      p.taskbarSurfaceAlpha = 0.95f;
      p.inlineSurfaceRgb = 0x171F1B;
      p.trackRgb = 0x10100F;
      p.borderRgb = 0xF5F0E6;
      p.borderAlpha = 0.13f;
      p.borderHoverAlpha = 0.24f;
      p.specularRgb = 0xFFF8EC;
      p.specularAlpha = 0.11f;
      p.sheenTopRgb = 0xFFF4E4;
      p.sheenTopAlpha = 0.042f;
      p.textPrimaryRgb = 0xF2EFE9;
      p.textMutedRgb = 0xA39E93;
      p.primaryRgb = 0xD97757;
      p.okRgb = 0x5FA882;
      p.warnRgb = 0xD9A05B;
      p.dangerRgb = 0xE27872;
      p.idleRgb = 0x8F897D;
      p.thinkingRgb = 0xD97757;
      p.toolRgb = 0xC28A52;
      break;

    case ThemeId::Daylight:
      p.isLight = true;
      p.surfaceRgb = 0xFFFFFF;
      p.surfaceAlpha = 0.96f;
      p.taskbarSurfaceRgb = 0xF8FAFD;
      p.taskbarSurfaceAlpha = 0.95f;
      p.inlineSurfaceRgb = 0xF2FBF7;
      p.trackRgb = 0xE8EEF6;
      p.borderRgb = 0x0F172A;
      p.borderAlpha = 0.13f;
      p.borderHoverAlpha = 0.24f;
      p.specularRgb = 0xFFFFFF;
      p.specularAlpha = 0.92f;
      p.sheenTopRgb = 0xFFFFFF;
      p.sheenTopAlpha = 0.55f;
      p.textPrimaryRgb = 0x0F172A;
      p.textMutedRgb = 0x5B6B82;
      p.primaryRgb = 0x2563EB;
      p.okRgb = 0x168055;
      p.warnRgb = 0xD97706;
      p.dangerRgb = 0xDC2626;
      p.idleRgb = 0x64748B;
      p.thinkingRgb = 0x2563EB;
      p.toolRgb = 0x7C3AED;
      break;

    case ThemeId::Obsidian:
    default:
      p.isLight = false;
      p.surfaceRgb = 0x151519;
      p.surfaceAlpha = 0.96f;
      p.taskbarSurfaceRgb = 0x151519;
      p.taskbarSurfaceAlpha = 0.94f;
      p.inlineSurfaceRgb = 0x111B18;
      p.trackRgb = 0x09090B;
      p.borderRgb = 0xFFFFFF;
      p.borderAlpha = 0.125f;
      p.borderHoverAlpha = 0.23f;
      p.specularRgb = 0xFFFFFF;
      p.specularAlpha = 0.11f;
      p.sheenTopRgb = 0xFFFFFF;
      p.sheenTopAlpha = 0.042f;
      p.textPrimaryRgb = 0xF2F2F5;
      p.textMutedRgb = 0x8F8F9C;
      p.primaryRgb = 0x5B89D6;
      p.okRgb = 0x50A37B;
      p.warnRgb = 0xF2B84B;
      p.dangerRgb = 0xE5534B;
      p.idleRgb = 0x787886;
      p.thinkingRgb = 0x4C8DF6;
      p.toolRgb = 0x9B72CB;
      break;
  }
  if (overrides.hasAccent) {
    p.primaryRgb = overrides.accentRgb;
    p.thinkingRgb = overrides.accentRgb;
    p.toolRgb = BlendRgb(overrides.accentRgb, p.isLight ? 0x7C3AED : 0xB48EFF, 0.36f);
  }
  return p;
}

inline D2D1_COLOR_F LerpColorF(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
  const float c = std::clamp(t, 0.0f, 1.0f);
  return D2D1::ColorF(
      a.r + (b.r - a.r) * c,
      a.g + (b.g - a.g) * c,
      a.b + (b.b - a.b) * c,
      a.a + (b.a - a.a) * c);
}

}  // namespace agy
