#include "upload.hpp"
#include "fixtures.hpp"
using namespace tg;
int main() {
  Upload u;
  auto hash = sha256("abc");
  CHECK(hash ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  for (auto name : {"../secrets", "/tmp/doc", "http://x", "a\\x", ".env",
                    "a\n.txt", "x\u202Etxt.exe"})
    CHECK(!u.append(support, 1, "", name, 3, hash, 0, "616263"));
  CHECK(!u.append(support, 1, "", "a", 3, hash, 0, "616264"));
  CHECK(!u.append(support, 1, "", "a", 10485761, hash, 0, "61"));
  auto p = u.append(support, 1, "", "a", 3, hash, 0, "61");
  CHECK(p && !p->complete);
  auto a = reply;
  CHECK(!u.attach(a, p->token, 1));
  CHECK(!u.append(support, 1, p->token, "b", 3, hash, 1, "6263"));
  CHECK(!u.append(support, 1, p->token, "a", 3, hash, 2, "63"));
  auto ok = u.append(support, 2, p->token, "a", 3, hash, 1, "6263");
  CHECK(ok && ok->complete);
  auto alt = a;
  alt.task.scope.revision++;
  CHECK(!u.attach(alt, p->token, 3));
  CHECK(!u.append(support, 3, p->token, "a", 3, hash, 0, "616263"));
  CHECK(u.attach(a, p->token, 300) && a.bytes == "abc");
  CHECK(u.buffered());
  u.sweep(301);
  CHECK(!u.buffered());
  CHECK(!u.attach(a, p->token, 301));
  CHECK(u.append(support, 302, "", "a", 3, hash, 0, "61"));
  u.sweep(303, alt.task.scope);
  CHECK(u.buffered());
  u.sweep(303, support);
  CHECK(!u.buffered());
  CHECK(decide(rules, a, Evidence{Instruction{a.task, 333}, {}, {}}, 300) ==
        Decision::need_confirmation);
  std::cout << "Upload integrity, expiry, policy binding and strict approval "
               "passed\n";
}
