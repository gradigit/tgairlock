#include "fixtures.hpp"
#include "roster.hpp"
#include <filesystem>
using namespace tg;
int main(int, char **argv) {
  roster::Roster r;
  r.account = 101;
  r.app = 500;
  r.entries.push_back({"desk", -1001, 0, 7, r.next++, true});
  CHECK(!roster::validate(r));
  auto text = roster::encode(r);
  auto back = roster::decode(text);
  CHECK(back && roster::encode(*back) == text);
  // Each command validates the whole list and leaves it unchanged on error.
  CHECK(!roster::apply(r, "roster add ops -1002 0 3"));
  CHECK(r.entries.size() == 2 && r.entries[1].file == 1 && r.entries[1].fresh);
  CHECK(roster::apply(r, "roster add ops -1003 0 3"));     // alias reused
  CHECK(roster::apply(r, "roster add x -1002 0 3"));       // chat reused
  // Own account = Saved Messages: allowed for the owner (agents are refused
  // by the worker), with a topic never; it is a new entry, never the first.
  CHECK(roster::apply(r, "roster add self 101 4 3"));      // own account topic
  CHECK(!roster::apply(r, "roster add self 101 0 3") &&
        r.entries.back().peer == 101);
  CHECK(!roster::apply(r, "roster remove self"));
  CHECK(roster::apply(r, "roster add svc 777000 0 3"));    // service
  CHECK(roster::apply(r, "roster add Bad -1004 0 3"));     // alias case
  CHECK(roster::apply(r, "roster add dm 55 4 3"));         // DM topic
  CHECK(roster::apply(r, "roster add y -1005 0 3651"));    // days range
  CHECK(roster::apply(r, "roster add y -1005 0 3 extra")); // extra word
  CHECK(roster::apply(r, "roster days desk -1"));
  CHECK(!roster::apply(r, "roster days desk 30") && r.entries[0].days == 30);
  CHECK(roster::apply(r, "roster remove desk")); // coordinator
  CHECK(roster::apply(r, "roster remove nobody"));
  CHECK(!roster::apply(r, "roster remove ops") && r.entries.size() == 1);
  // A removed storage number is never reused (1 was ops, 2 Saved Messages).
  CHECK(!roster::apply(r, "roster add ops2 -1002 0 3") &&
        r.entries[1].file == 3);
  CHECK(!r.agentAdmin && !roster::apply(r, "roster admin on") && r.agentAdmin);
  CHECK(roster::apply(r, "roster admin maybe") && r.agentAdmin);
  CHECK(roster::apply(r, "pilot stop"));
  // Graded permissions: off / ask / allowed; sending never above ask; the
  // admin level allows everything else. Saved and reloaded exactly.
  CHECK(!roster::apply(r, "roster admin off") && r.level(0) == roster::off);
  CHECK(!roster::apply(r, "roster perm history 2") &&
        r.level(1) == roster::allowed && r.level(0) == roster::off);
  CHECK(!roster::apply(r, "roster perm sending 2") &&
        r.level(2) == roster::ask);
  CHECK(roster::apply(r, "roster perm sending 3") &&
        roster::apply(r, "roster perm nothing 1"));
  CHECK(!roster::apply(r, "roster ceiling 5") && r.ceiling == 5 &&
        roster::apply(r, "roster ceiling 61"));
  CHECK(!roster::apply(r, "roster admin on") && r.level(0) == roster::allowed &&
        r.level(3) == roster::ask && r.level(2) == roster::ask);
  {
    auto copy = roster::decode(roster::encode(r));
    CHECK(copy && copy->agentAdmin && copy->permissions == r.permissions &&
          copy->ceiling == 5);
    // A file from before graded permissions keeps exactly what "admin 1"
    // allowed: the chat list and history windows.
    auto text = roster::encode(r);
    auto legacy = text.substr(0, text.find("perm "));
    legacy.replace(legacy.find("admin 0"), 7, "admin 1");
    auto old = roster::decode(legacy);
    CHECK(old && !old->agentAdmin && old->level(0) == roster::allowed &&
          old->level(1) == roster::allowed && old->level(3) == roster::off);
  }
  // Action permissions (edit .. groups) start off, reach allowed, survive a
  // save, and "agent is admin" leaves them at ask.
  for (size_t i = 4; i < roster::permissionCount; ++i)
    CHECK(r.level(i) == roster::ask); // admin is still on here
  CHECK(!roster::apply(r, "roster admin off"));
  for (auto key : {"edit", "delete", "forward", "schedule", "join", "groups"}) {
    auto i = size_t(roster::permissionIndex(key));
    CHECK(i >= 4 && r.level(i) == roster::off);
    CHECK(!roster::apply(r, std::string("roster perm ") + key + " 2") &&
          r.level(i) == roster::allowed);
    auto copy = roster::decode(roster::encode(r));
    CHECK(copy && copy->level(i) == roster::allowed);
    CHECK(!roster::apply(r, std::string("roster perm ") + key + " 0"));
  }
  CHECK(!roster::apply(r, "roster perm history 0") &&
        !roster::apply(r, "roster perm sending 0") &&
        !roster::apply(r, "roster ceiling 10"));
  // Owner adds with a starting mode: every chat in the batch starts in
  // "send after approval" (and autonomous with auto:N); the mark is saved
  // while the storage is new and dropped once it exists.
  {
    auto t = r;
    auto at = [&](const char *alias) -> roster::Entry & {
      for (auto &e : t.entries)
        if (e.alias == alias)
          return e;
      CHECK(false);
      return t.entries.front();
    };
    CHECK(!roster::apply(t, "roster addas auto-5 a1 -7001 0 3 a2 -7002 0 3"));
    CHECK(at("a1").startDirected && at("a2").startDirected &&
          at("a1").autonomous == 5 && at("a2").autonomous == 5 &&
          at("a1").fresh);
    auto copy = roster::decode(roster::encode(t));
    CHECK(copy && copy->entries.back().startDirected &&
          copy->entries.back().autonomous == 5);
    at("a2").fresh = false;
    copy = roster::decode(roster::encode(t));
    CHECK(copy && !copy->entries.back().startDirected);
    CHECK(!roster::apply(t, "roster addas directed a3 -7003 0 3") &&
          at("a3").startDirected && !at("a3").autonomous);
    CHECK(!roster::apply(t, "roster addas readonly a4 -7004 0 3") &&
          !at("a4").startDirected);
    CHECK(roster::apply(t, "roster addas auto-61 a5 -7005 0 3"));
    CHECK(roster::apply(t, "roster addas send a5 -7005 0 3"));
    // One command sets autonomy for several chats; an unknown alias leaves
    // everything unchanged.
    CHECK(!roster::apply(t, "roster auto a1 0 a2 9") &&
          at("a1").autonomous == 0 && at("a2").autonomous == 9);
    CHECK(roster::apply(t, "roster auto a1 3 nobody 3") &&
          at("a1").autonomous == 0);
    CHECK(roster::apply(t, "roster auto"));
  }
  // A multi-select adds many chats in one signed command (well over the old
  // 330-byte owner line), up to 128 entries.
  std::string many = "roster add";
  for (int i = 0; i < 40; ++i)
    many += " c" + std::to_string(i) + " -100" + std::to_string(2000 + i) +
            " 0 0";
  CHECK(many.size() > 330 && !roster::apply(r, many) &&
        r.entries.size() == 42);
  for (int i = 40; i < 126; ++i)
    CHECK(!roster::apply(r, "roster add c" + std::to_string(i) + " -" +
                                std::to_string(2000 + i) + " 0 1"));
  CHECK(r.entries.size() == 128 &&
        roster::apply(r, "roster add full -3000 0 1"));
  // File storage: private, atomic and rejected when tampered.
  std::string dir = argv[1];
  std::filesystem::create_directory(dir);
  std::filesystem::permissions(dir, std::filesystem::perms::owner_all);
  CHECK(!roster::load(dir));
  roster::save(dir, r);
  auto loaded = roster::load(dir);
  CHECK(loaded && roster::encode(*loaded) == roster::encode(r));
  chmod(roster::path(dir).c_str(), 0644);
  bool threw = false;
  try {
    roster::load(dir);
  } catch (...) {
    threw = true;
  }
  CHECK(threw);
  chmod(roster::path(dir).c_str(), 0600);
  CHECK(
      !roster::decode("tgk-roster-v1\naccount 1\napp 1\nnext 0\nadmin 2\n"));
  // Several chats in one change; any invalid group rejects the whole change.
  {
    auto b = r;
    auto before = b.entries.size();
    CHECK(roster::apply(b, "roster add m1 -5001 0 2 m2 -5002 0"));
    CHECK(roster::apply(b, "roster add m1 -5001 0 2 m1 -5002 0 2"));
    CHECK(b.entries.size() == before);
    b.entries.resize(1);
    CHECK(!roster::apply(b, "roster add m1 -5001 0 2 m2 -5002 0 3"));
    CHECK(b.entries.size() == 3 && b.entries[2].alias == "m2");
  }
  // Autonomous sending: owner command, 0-60 per hour, saved and restored.
  {
    auto a = r;
    CHECK(!roster::apply(a, "roster auto desk 10"));
    CHECK(a.entries[0].autonomous == 10);
    CHECK(roster::apply(a, "roster auto desk 61"));
    CHECK(roster::apply(a, "roster auto nobody 5"));
    auto round = roster::decode(roster::encode(a));
    CHECK(round && round->entries[0].autonomous == 10 &&
          round->entries[1].autonomous == 0);
    CHECK(!roster::apply(a, "roster auto desk 0") &&
          a.entries[0].autonomous == 0);
    CHECK(roster::encode(a).find("auto ") == std::string::npos);
    CHECK(!roster::decode(roster::encode(r) + "auto desk 0\n"));
    CHECK(!roster::decode(roster::encode(r) + "auto ghost 3\n"));
  }
  // Saved secrets: private, validated, and required for unattended starts.
  CHECK(!roster::loadSecrets(dir) && !roster::unattended(dir));
  roster::Secrets secrets{std::string(32, 'a'), std::string(64, 'b')};
  roster::saveSecrets(dir, secrets);
  auto again = roster::loadSecrets(dir);
  CHECK(again && again->hash == secrets.hash && again->key == secrets.key);
  CHECK(roster::unattended(dir));
  bool rejected = false;
  try {
    roster::saveSecrets(dir, {"short", std::string(64, 'b')});
  } catch (...) {
    rejected = true;
  }
  CHECK(rejected);
  chmod(roster::secretsPath(dir).c_str(), 0640);
  CHECK(!roster::unattended(dir));
  chmod(roster::secretsPath(dir).c_str(), 0600);
  CHECK(roster::unattended(dir));
  {
    // Chats the owner hid stay remembered after removal, survive saving,
    // and only an add (the owner's own change) clears one.
    roster::Roster h;
    h.account = 101;
    h.app = 500;
    h.entries.push_back({"desk", -1001, 0, 7, h.next++, true});
    h.rememberHidden(-1002, 0);
    h.rememberHidden(-1003, 5);
    h.rememberHidden(-1002, 0); // once
    CHECK(h.hidden.size() == 2 && h.wasHidden(-1003, 5) &&
          !h.wasHidden(-1003, 0));
    // The whole chat and its topics overlap both ways.
    CHECK(h.overlapsHidden(-1003, 0) && h.overlapsHidden(-1002, 7) &&
          !h.overlapsHidden(-1003, 6) && !h.overlapsHidden(-1009, 0));
    auto saved = roster::decode(roster::encode(h));
    CHECK(saved && saved->hidden == h.hidden);
    CHECK(!roster::decode(roster::encode(h) + "hidden -1002 0\n")); // twice
    CHECK(!roster::decode(roster::encode(h) + "hidden 0 0\n"));
    CHECK(!roster::decode(roster::encode(h) + "hidden -1004 -1\n"));
    CHECK(!roster::apply(h, "roster add ops -1002 0 3") &&
          !h.wasHidden(-1002, 0) && h.wasHidden(-1003, 5));
    CHECK(!roster::apply(h, "roster remove ops") && !h.wasHidden(-1002, 0));
    for (int64_t i = 0; i < 1100; ++i)
      h.rememberHidden(-2000 - i, 0);
    CHECK(h.hidden.size() == roster::Roster::hiddenLimit &&
          !h.wasHidden(-2000, 0) && h.wasHidden(-3099, 0));
    CHECK(roster::decode(roster::encode(h)));
  }
  std::cout << "Roster encoding, validation, commands, storage numbers, "
               "remembered hidden chats, private file storage, saved secrets and "
               "unattended starts "
               "passed"
            << std::endl;
}
