#pragma once

#include <windows.h>
#include <string>
#include <string_view>

namespace agy {

struct ParsedHotkey {
  UINT modifiers = 0;
  UINT vk = 0;
  std::wstring canonical;
};

/**
 * Parse expressions like "Alt+Q" or "Ctrl+Shift+Space" into Win32 RegisterHotKey flags.
 * Rejects Escape (both standalone and modified) and bare unmodified non-function keys.
 */
bool ParseHotkey(std::wstring_view expr, ParsedHotkey& out, std::wstring& err);

}  // namespace agy
