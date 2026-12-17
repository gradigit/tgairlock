#pragma once
#include <string>
#include <string_view>
namespace tg {
inline std::string quoteText(std::string_view text) {
  std::string result = "\"";
  constexpr char hex[] = "0123456789abcdef";
  for (unsigned char c : text) {
    if (c < 32) {
      result += "\\u00";
      result += hex[c >> 4];
      result += hex[c & 15];
    } else {
      if (c == '"' || c == '\\')
        result += '\\';
      result += char(c);
    }
  }
  return result + '"';
}
} // namespace tg
