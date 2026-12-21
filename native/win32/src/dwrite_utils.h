#pragma once

#include <dwrite.h>
#include <windows.h>

namespace agy {

inline const wchar_t* ResolveUiFontFamily(IDWriteFactory* factory) {
  static bool checked = false;
  static bool hasSegoeVar = false;
  if (!checked && factory) {
    checked = true;
    IDWriteFontCollection* collection = nullptr;
    if (SUCCEEDED(factory->GetSystemFontCollection(&collection)) && collection) {
      UINT32 idx = 0;
      BOOL exists = FALSE;
      if (SUCCEEDED(collection->FindFamilyName(L"Segoe UI Variable Text", &idx, &exists)) && exists) {
        hasSegoeVar = true;
      }
      collection->Release();
    }
  }
  return hasSegoeVar ? L"Segoe UI Variable Text" : L"Microsoft YaHei UI";
}

inline HRESULT CreateUiTextFormat(
    IDWriteFactory* factory,
    float sizeDip,
    DWRITE_FONT_WEIGHT weight,
    IDWriteTextFormat** outFmt) {
  if (!factory || !outFmt) return E_INVALIDARG;
  return factory->CreateTextFormat(
      ResolveUiFontFamily(factory),
      nullptr,
      weight,
      DWRITE_FONT_STYLE_NORMAL,
      DWRITE_FONT_STRETCH_NORMAL,
      sizeDip,
      L"zh-CN",
      outFmt);
}

}  // namespace agy
