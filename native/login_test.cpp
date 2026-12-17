#include "login.hpp"
#include <iostream>
int main(int argc, char **argv) try {
  if (argc != 2)
    return 2;
  tg::login::ScopeInput c;
  tg::login::directory(argv[1], c);
  auto hash = tg::login::hexSecret("Hash: ", 32);
  auto key = tg::login::hexSecret("Key: ", 64);
  auto code = tg::login::secret("Code: ");
  if (c.account != 101 || c.chats.at(0).peer != -202 ||
      c.chats.at(0).topic != 9 || c.app != 500 || hash.size() != 32 ||
      key.size() != 64 || code.size() != 6)
    return 1;
  std::cout << "validated" << std::endl;
  return 0;
} catch (...) {
  return 1;
}
