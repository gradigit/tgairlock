#pragma once
#include <optional>
#include <string_view>
namespace tg {
struct Dimensions {
  int width, height;
};
// Bounded container checks only. Never decode pixels in the worker.
inline std::optional<Dimensions> photoSize(std::string_view name,
                                           std::string_view data) {
  if (data.size() > 10000000)
    return {};
  auto byte = [&](size_t i) { return static_cast<unsigned char>(data[i]); };
  auto word = [&](size_t i) -> unsigned {
    return byte(i) * 256u + byte(i + 1);
  };
  auto dword = [&](size_t i) { return word(i) * 65536u + word(i + 2); };
  auto checked = [](unsigned w, unsigned h) -> std::optional<Dimensions> {
    if (!w || !h || w > 10000 || h > 10000 || w + h > 10000 || w > 20 * h ||
        h > 20 * w)
      return {};
    return Dimensions{int(w), int(h)};
  };
  if (name.ends_with(".png") && data.starts_with("\x89PNG\r\n\x1a\n")) {
    if (data.size() < 33 || dword(8) != 13 || data.substr(12, 4) != "IHDR")
      return {};
    auto dims = checked(dword(16), dword(20));
    data.remove_prefix(33);
    bool pixels = false;
    while (data.size() >= 12) {
      auto n = dword(0);
      if (n > data.size() - 12)
        return {};
      auto kind = data.substr(4, 4);
      if (kind == "acTL" || kind == "IHDR")
        return {};
      if (kind == "IDAT" && n)
        pixels = true;
      if (kind == "IEND" && !n && pixels && data.size() == 12)
        return dims;
      data.remove_prefix(12 + n);
    }
  } else if ((name.ends_with(".jpg") || name.ends_with(".jpeg")) &&
             data.starts_with("\xff\xd8") && data.ends_with("\xff\xd9")) {
    data.remove_prefix(2);
    data.remove_suffix(2);
    std::optional<Dimensions> dims;
    while (data.size() >= 4 && byte(0) == 255) {
      if (byte(1) == 255) {
        data.remove_prefix(1);
        continue;
      }
      auto marker = byte(1);
      auto n = word(2);
      if (n < 2 || n > data.size() - 2)
        return {};
      if (marker == 0xc0 || marker == 0xc2) {
        if (dims || n < 11 || byte(4) != 8 || n != 8u + 3u * byte(9))
          return {};
        dims = checked(word(7), word(5));
        if (!dims)
          return {};
      } else if (marker == 0xda) {
        if (n >= 8 && n == 6u + 2u * byte(4) && data.size() > n + 2)
          return dims;
        return {};
      } else if (marker != 0xc4 && marker != 0xdb && marker != 0xdd &&
                 marker != 0xfe && (marker < 0xe0 || marker > 0xef))
        return {};
      data.remove_prefix(2 + n);
    }
  }
  return {};
}
} // namespace tg
