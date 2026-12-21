#include "hotkey.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace agy {
namespace {

std::wstring Trim(std::wstring_view sv) {
  size_t b = 0;
  while (b < sv.size() && (sv[b] == L' ' || sv[b] == L'\t')) ++b;
  size_t e = sv.size();
  while (e > b && (sv[e - 1] == L' ' || sv[e - 1] == L'\t')) --e;
  return std::wstring(sv.substr(b, e - b));
}

std::wstring ToLower(std::wstring_view sv) {
  std::wstring res(sv);
  for (wchar_t& ch : res) {
    if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
  }
  return res;
}

}  // namespace

bool ParseHotkey(std::wstring_view expr, ParsedHotkey& out, std::wstring& err) {
  out = ParsedHotkey{};
  err.clear();

  if (expr.empty()) {
    err = L"快捷键不能为空";
    return false;
  }

  std::vector<std::wstring> tokens;
  size_t start = 0;
  while (start <= expr.size()) {
    size_t pos = expr.find(L'+', start);
    if (pos == std::wstring_view::npos) pos = expr.size();
    std::wstring tok = Trim(expr.substr(start, pos - start));
    if (!tok.empty()) tokens.push_back(tok);
    if (pos == expr.size()) break;
    start = pos + 1;
  }

  if (tokens.empty()) {
    err = L"快捷键格式无效";
    return false;
  }

  bool hasCtrl = false;
  bool hasAlt = false;
  bool hasShift = false;
  bool hasWin = false;
  UINT vk = 0;
  std::wstring mainName;

  for (const auto& tok : tokens) {
    const std::wstring lower = ToLower(tok);
    if (lower == L"esc" || lower == L"escape") {
      err = L"Esc 不可用于全局快捷键";
      return false;
    }
    if (lower == L"ctrl" || lower == L"control") {
      hasCtrl = true;
      continue;
    }
    if (lower == L"alt" || lower == L"option") {
      hasAlt = true;
      continue;
    }
    if (lower == L"shift") {
      hasShift = true;
      continue;
    }
    if (lower == L"win" || lower == L"meta" || lower == L"super") {
      hasWin = true;
      continue;
    }

    if (vk != 0) {
      err = L"仅允许包含一个主键";
      return false;
    }

    if (tok.size() == 1) {
      wchar_t ch = tok[0];
      if (ch >= L'a' && ch <= L'z') ch = static_cast<wchar_t>(ch - L'a' + L'A');
      if ((ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9')) {
        vk = static_cast<UINT>(ch);
        mainName = std::wstring(1, ch);
      } else if (ch == L'`') {
        vk = VK_OEM_3;
        mainName = L"`";
      } else if (ch == L'-') {
        vk = VK_OEM_MINUS;
        mainName = L"-";
      } else if (ch == L'=') {
        vk = VK_OEM_PLUS;
        mainName = L"=";
      } else if (ch == L'[') {
        vk = VK_OEM_4;
        mainName = L"[";
      } else if (ch == L']') {
        vk = VK_OEM_6;
        mainName = L"]";
      } else if (ch == L'\\') {
        vk = VK_OEM_5;
        mainName = L"\\";
      } else if (ch == L';') {
        vk = VK_OEM_1;
        mainName = L";";
      } else if (ch == L'\'') {
        vk = VK_OEM_7;
        mainName = L"'";
      } else if (ch == L',') {
        vk = VK_OEM_COMMA;
        mainName = L",";
      } else if (ch == L'.') {
        vk = VK_OEM_PERIOD;
        mainName = L".";
      } else if (ch == L'/') {
        vk = VK_OEM_2;
        mainName = L"/";
      }
    } else if (lower.size() >= 2 && lower[0] == L'f') {
      int fNum = 0;
      try {
        fNum = std::stoi(lower.substr(1));
      } catch (...) {
        fNum = 0;
      }
      if (fNum >= 1 && fNum <= 12) {
        vk = static_cast<UINT>(VK_F1 + (fNum - 1));
        mainName = L"F" + std::to_wstring(fNum);
      }
    } else if (lower == L"space" || lower == L"spacebar") {
      vk = VK_SPACE;
      mainName = L"Space";
    } else if (lower == L"tab") {
      vk = VK_TAB;
      mainName = L"Tab";
    } else if (lower == L"enter" || lower == L"return") {
      vk = VK_RETURN;
      mainName = L"Enter";
    } else if (lower == L"backspace") {
      vk = VK_BACK;
      mainName = L"Backspace";
    } else if (lower == L"delete" || lower == L"del") {
      vk = VK_DELETE;
      mainName = L"Delete";
    } else if (lower == L"insert" || lower == L"ins") {
      vk = VK_INSERT;
      mainName = L"Insert";
    } else if (lower == L"home") {
      vk = VK_HOME;
      mainName = L"Home";
    } else if (lower == L"end") {
      vk = VK_END;
      mainName = L"End";
    } else if (lower == L"pageup" || lower == L"pgup") {
      vk = VK_PRIOR;
      mainName = L"PageUp";
    } else if (lower == L"pagedown" || lower == L"pgdn") {
      vk = VK_NEXT;
      mainName = L"PageDown";
    } else if (lower == L"up" || lower == L"arrowup") {
      vk = VK_UP;
      mainName = L"Up";
    } else if (lower == L"down" || lower == L"arrowdown") {
      vk = VK_DOWN;
      mainName = L"Down";
    } else if (lower == L"left" || lower == L"arrowleft") {
      vk = VK_LEFT;
      mainName = L"Left";
    } else if (lower == L"right" || lower == L"arrowright") {
      vk = VK_RIGHT;
      mainName = L"Right";
    }

    if (vk == 0) {
      err = L"不支持的按键：" + tok;
      return false;
    }
  }

  if (vk == 0) {
    err = L"缺少主键（如 Q、Space 或 F9）";
    return false;
  }

  const bool isFunctionKey = (vk >= VK_F1 && vk <= VK_F12);
  if (!hasCtrl && !hasAlt && !hasShift && !hasWin && !isFunctionKey) {
    err = L"需至少包含 Ctrl / Alt / Shift / Win 修饰键之一（F1–F12 可单独使用）";
    return false;
  }

  UINT mods = MOD_NOREPEAT;
  std::wstring canonical;
  if (hasCtrl) {
    mods |= MOD_CONTROL;
    canonical += L"Ctrl+";
  }
  if (hasAlt) {
    mods |= MOD_ALT;
    canonical += L"Alt+";
  }
  if (hasShift) {
    mods |= MOD_SHIFT;
    canonical += L"Shift+";
  }
  if (hasWin) {
    mods |= MOD_WIN;
    canonical += L"Win+";
  }
  canonical += mainName;

  out.modifiers = mods;
  out.vk = vk;
  out.canonical = canonical;
  return true;
}

}  // namespace agy
