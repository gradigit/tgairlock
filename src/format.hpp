#pragma once
#include <charconv>
#include <string_view>
namespace tg {
// Public ranges count Unicode scalars. TDLib ranges count UTF-16 code units.
// Input text has already passed JSON UTF-8 validation on the wire.
template <class Emit>
bool parseFormat(std::string_view text, std::string_view spec, Emit emit) {
  if (spec.empty())
    return true;
  if (spec.size() > 1024 || text.size() > 4096)
    return false;
  unsigned scalar = 0, units = 0, count = 0;
  auto advance = [&](unsigned goal) {
    while (scalar < goal) {
      if (text.empty())
        return false;
      unsigned char lead = text.front();
      unsigned n = lead < 128   ? 1
                   : lead < 194 ? 0
                   : lead < 224 ? 2
                   : lead < 240 ? 3
                   : lead < 245 ? 4
                                : 0;
      if (!n || text.size() < n)
        return false;
      for (unsigned i = 1; i < n; i++)
        if ((text[i] & 192) != 128)
          return false;
      if (n >= 3) {
        unsigned char b = text[1];
        if ((lead == 224 && b < 160) || (lead == 237 && b >= 160) ||
            (lead == 240 && b < 144) || (lead == 244 && b >= 144))
          return false;
      }
      units += n == 4 ? 2 : 1;
      ++scalar;
      text.remove_prefix(n);
    }
    return true;
  };
  auto number = [&](unsigned &v) {
    auto begin = spec.data();
    auto [end, err] = std::from_chars(begin, begin + spec.size(), v);
    if (err != std::errc{} || v > 4096 || (end - begin > 1 && *begin == '0'))
      return false;
    spec.remove_prefix(end - begin);
    return true;
  };
  while (true) {
    auto colon = spec.find(':');
    auto style = spec.substr(0, colon);
    if (++count > 64 || colon == spec.npos ||
        (style != "bold" && style != "italic" && style != "underline" &&
         style != "strike" && style != "code"))
      return false;
    spec.remove_prefix(colon + 1);
    unsigned start, length;
    if (!number(start) || start < scalar || !spec.starts_with(':'))
      return false;
    spec.remove_prefix(1);
    if (!number(length) || !length || !advance(start))
      return false;
    auto offset = units;
    if (!advance(start + length))
      return false;
    emit(style, offset, units - offset);
    if (spec.empty())
      return true;
    if (!spec.starts_with(','))
      return false;
    spec.remove_prefix(1);
  }
}
inline bool validFormat(std::string_view text, std::string_view spec) {
  return parseFormat(text, spec, [](auto, auto, auto) {});
}
} // namespace tg
