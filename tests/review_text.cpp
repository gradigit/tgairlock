// Same cases as tests/review_text.swift, for the Linux owner terminal.
#include "review_text.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>
#define CHECK(x)                                                               \
  if (!(x)) {                                                                  \
    fprintf(stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x);              \
    abort();                                                                   \
  }
std::string utf8(uint32_t c) {
  std::string s;
  if (c < 0x80)
    s += char(c);
  else if (c < 0x800)
    s += char(0xC0 | c >> 6), s += char(0x80 | (c & 0x3F));
  else if (c < 0x10000)
    s += char(0xE0 | c >> 12), s += char(0x80 | (c >> 6 & 0x3F)),
        s += char(0x80 | (c & 0x3F));
  else
    s += char(0xF0 | c >> 18), s += char(0x80 | (c >> 12 & 0x3F)),
        s += char(0x80 | (c >> 6 & 0x3F)), s += char(0x80 | (c & 0x3F));
  return s;
}
int main() {
  std::string plain = "거래소 보고서\nBTC 👍 \\u{202E}";
  CHECK(tg::reviewText(plain) == plain);
  auto mixed = "A" + utf8(0x202E) + "txt.exe" + utf8(0x200B) + "\\u{202E}";
  CHECK(tg::reviewText(mixed) == R"(A\u{202E}txt.exe\u{200B}\\u{202E})");
  for (uint32_t p : {0u, 9u, 13u, 0x85u, 0xA0u, 0x34Fu, 0x61Cu, 0x200Du,
                     0x2028u, 0x2029u, 0x2066u, 0xFE0Fu, 0xFEFFu, 0xE0061u}) {
    char want[16];
    snprintf(want, sizeof want, "\\u{%04X}", p);
    CHECK(tg::reviewText(p ? utf8(p) : std::string(1, '\0')) == want);
  }
  CHECK(tg::reviewText(std::string(4095, 'a') + "\t").ends_with(R"(\u{0009})"));
  CHECK(tg::reviewText("\x1b[2J") == R"(\u{001B}[2J)");
  CHECK(tg::reviewText("ok\xff") == R"(ok\u{FFFD})");
  puts("Owner terminal display: Unicode escapes, backslashes, Korean, terminal "
       "escapes and invalid UTF-8 passed");
}
