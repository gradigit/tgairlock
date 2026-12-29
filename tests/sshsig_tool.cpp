// Linux only: drive the owner signature code from tests/sshsig.py.
//   sshsig_tool verify KEY MESSAGE_FILE SIGNATURE_HEX  -> exit 0 if valid
//   sshsig_tool sign MESSAGE_FILE  -> prints the public key blob hex and an
//                                     sshsig hex made by the software signer
#include "owner_key.hpp"
#include <fstream>
#include <iostream>
#include <sstream>
int main(int argc, char **argv) {
  auto read = [](const char *path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
  };
  std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "verify" && argc == 5)
    return owner::verifyWith(argv[2], read(argv[3]), argv[4]) ? 0 : 1;
  if (mode == "sign" && argc == 3) {
    auto key = owner::signingKey();
    std::cout << owner::ssh::hex(owner::softwareBlob(key.get())) << "\n"
              << owner::signMessage(key.get(), read(argv[2])) << "\n";
    return 0;
  }
  return 2;
}
