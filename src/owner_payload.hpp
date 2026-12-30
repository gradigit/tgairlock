#pragma once
// The exact bytes every owner signature covers, on macOS and Linux alike.
// Changing them breaks signing on both platforms at once.
#include <stdexcept>
#include <string>
#include <string_view>
namespace owner {
inline std::string payload(std::string_view nonce, std::string_view command) {
  if (nonce.size() != 64 ||
      nonce.find_first_not_of("0123456789abcdef") != nonce.npos ||
      command.empty() || command.size() > 65000 || // multi-chat roster adds
      command.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz -_") !=
          command.npos)
    throw std::runtime_error("Invalid owner request");
  return "tgk.owner.v1\n" + std::string(nonce) + "\n" + std::string(command);
}
// Key rotation: the new key proves possession by signing its own public
// key. The owner authorizes the change separately with the current key.
inline std::string rotationPayload(std::string_view pub) {
  return "tgk.owner.rotate.v1\n" + std::string(pub);
}
} // namespace owner
