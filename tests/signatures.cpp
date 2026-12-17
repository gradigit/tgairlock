#include "fixtures.hpp"
#include "owner_key.hpp"
using namespace owner;
int main() {
  auto key = signingKey(), wrong = signingKey();
  Verifier v(encodePublic(key.get()));
  auto cmd = "confirm " + std::string(64, 'a');
  auto start = v.challenge(1);
  auto good = sign(key.get(), start, cmd);
  CHECK(v.verify(cmd, good, 2));
  CHECK(!v.verify(cmd, good, 3));
  auto challenge = v.challenge(4);
  CHECK(!v.verify(cmd, sign(wrong.get(), challenge, cmd), 5));
  CHECK(!v.verify(cmd, sign(key.get(), challenge, cmd), 6));
  CHECK(!v.verify(cmd + "a", sign(key.get(), v.challenge(7), cmd), 8));
  CHECK(!v.verify("instruct " + std::string(64, 'a'),
                  sign(key.get(), v.challenge(9), cmd), 10));
  CHECK(!v.verify(cmd, sign(key.get(), v.challenge(11), cmd), 71));
  v.challenge(73);
  CHECK(!v.verify(cmd, good, 74));
  std::cout
      << "ECDSA decision binding, substitution, expiry and replay passed\n";
}
