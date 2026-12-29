#pragma once
// Display only: the C++ port of admin/Models/ReviewText.swift for the Linux
// owner terminal. Hidden, control, format and odd whitespace characters are
// shown as \u{XXXX} (which also defuses terminal escape sequences), and
// backslashes are doubled whenever anything was escaped, so an approval
// cannot look different from what will be sent. Signatures always bind the
// original text.
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
namespace tg {
namespace review {
struct Range {
  uint32_t first, last;
};
// Unicode Default_Ignorable_Code_Point, general categories Cc and Cf, and
// White_Space other than U+0020 (Unicode 15).
inline constexpr Range hidden[] = {
    {0x0000, 0x001F},   {0x007F, 0x009F},   {0x00A0, 0x00A0},
    {0x00AD, 0x00AD},   {0x034F, 0x034F},   {0x061C, 0x061C},
    {0x0600, 0x0605},   {0x06DD, 0x06DD},   {0x070F, 0x070F},
    {0x0890, 0x0891},   {0x08E2, 0x08E2},   {0x115F, 0x1160},
    {0x1680, 0x1680},   {0x17B4, 0x17B5},   {0x180B, 0x180F},
    {0x2000, 0x200F},   {0x2028, 0x202F},   {0x205F, 0x206F},
    {0x3000, 0x3000},   {0x3164, 0x3164},   {0xFE00, 0xFE0F},
    {0xFEFF, 0xFEFF},   {0xFFA0, 0xFFA0},   {0xFFF0, 0xFFFB},
    {0x110BD, 0x110BD}, {0x110CD, 0x110CD}, {0x13430, 0x1343F},
    {0x1BCA0, 0x1BCA3}, {0x1D173, 0x1D17A}, {0xE0000, 0xE0FFF},
};
inline bool isHidden(uint32_t c) {
  if (c == '\n')
    return false;
  for (auto r : hidden)
    if (c >= r.first && c <= r.last)
      return true;
  return false;
}
// Decode one UTF-8 scalar; returns 0xFFFD and consumes one byte if invalid.
inline uint32_t next(std::string_view s, size_t &i, bool &valid) {
  auto b = [&](size_t k) { return uint8_t(s[k]); };
  uint8_t c = b(i);
  int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
  valid = n >= 0 && i + n < s.size();
  uint32_t v = n == 0 ? c : n == 1 ? c & 0x1F : n == 2 ? c & 0x0F : c & 0x07;
  for (int k = 1; valid && k <= n; ++k) {
    valid = (b(i + k) >> 6) == 2;
    v = v << 6 | (b(i + k) & 0x3F);
  }
  static constexpr uint32_t minimum[] = {0, 0x80, 0x800, 0x10000};
  valid = valid && v >= minimum[n] && v <= 0x10FFFF && (v < 0xD800 || v > 0xDFFF);
  if (!valid) {
    ++i;
    return 0xFFFD;
  }
  i += size_t(n) + 1;
  return v;
}
} // namespace review
inline std::string reviewText(std::string_view text) {
  std::string out;
  bool changed = false;
  for (size_t i = 0; i < text.size();) {
    size_t start = i;
    bool valid = true;
    auto c = review::next(text, i, valid);
    if (!valid || review::isHidden(c)) {
      char buf[16];
      snprintf(buf, sizeof buf, "\\u{%04X}", unsigned(c));
      out += buf;
      changed = true;
    } else if (c == '\\') {
      out += "\\\\";
    } else {
      out.append(text.substr(start, i - start));
    }
  }
  return changed ? out : std::string(text);
}
} // namespace tg
