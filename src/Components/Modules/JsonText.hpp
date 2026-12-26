#pragma once

#include <cstdio>
#include <string>
#include <string_view>

// IW4x-32: text the game hands us, as a JSON string. Names are in the game's own 8-bit character set, now and
// then in UTF-8: UTF-8 passes as it is, any other byte above 0x7F becomes \\u00XX, so the file always parses.
namespace Components::JsonText
{
  // How many bytes the UTF-8 character at `i` has; 0 = there is none.
  inline int Utf8At(const std::string_view s, const std::size_t i)
  {
    const auto at = [&](const std::size_t k) { return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u; };
    const unsigned c = at(i), d = at(i + 1);
    const int n = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;

    for (int k = 1; k < n; ++k)
      if ((at(i + k) & 0xC0) != 0x80) return 0;
    if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d > 0x9F) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d > 0x8F))
      return 0; // too long a form, a surrogate, past the last character
    return n;
  }

  // `s` with everything a JSON string may not hold escaped, without the quotes, appended to `out`.
  inline void Escape(const std::string_view s, std::string& out)
  {
    for (std::size_t i = 0; i < s.size(); ++i)
    {
      const auto c = static_cast<unsigned char>(s[i]);
      if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
      else if (c == '\n') out += "\\n";
      else if (c == '\r') out += "\\r";
      else if (c == '\t') out += "\\t";
      else if (c >= 0x20 && c < 0x7F) out += static_cast<char>(c);
      else if (const int n = c >= 0x80 ? Utf8At(s, i) : 0) { out.append(s.substr(i, n)); i += n - 1; }
      else
      {
        char u[8];
        std::snprintf(u, sizeof(u), "\\u%04x", c);
        out += u;
      }
    }
  }
}
