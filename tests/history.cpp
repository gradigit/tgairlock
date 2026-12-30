#include "history.hpp"
#include "fixtures.hpp"
#include <climits>
#include <cstdlib>
#include <thread>
#include <unistd.h>
using namespace tg;
// Ranked search: text, captions, file names and senders; filters; BM25.
static void rankedSearch() {
  History h(rules, 0, 100);
  auto put = [&](Id id, const char *text, const char *meta, Id sent) {
    CHECK(h.update(support, id, id, std::string_view(text), sent, meta));
  };
  put(1, "", R"({"media":"document","file_name":"Exchange_API_Documentation.pdf","mime_type":"application/pdf","sender":"riley chen","sender_id":"8"})", 1000);
  put(2, "market maker program FAQ attached", R"({"media":"document","file_name":"MM_FAQ.docx","sender":"Sam Park","sender_id":"15"})", 2000);
  put(3, "API rate limits are different on the testnet api api", R"({"sender":"Jamie Lee","sender_id":"78"})", 3000);
  put(4, "거래소 API 문서 공유드립니다", R"({"sender":"Sam Park","sender_id":"15"})", 4000);
  put(5, "see https://x.test", R"({"entities":[{"type":"url","offset":4,"length":14}],"sender":"riley chen","sender_id":"8"})", 5000);
  auto run = [&](SearchOptions o) {
    auto hits = h.search(support, o);
    CHECK(hits);
    std::vector<std::string> ids;
    for (auto &x : *hits)
      ids.push_back(x.json.substr(7, x.json.find('"', 7) - 7));
    return ids;
  };
  using V = std::vector<std::string>;
  // File names are searchable; a captionless PDF is found by its name.
  CHECK(run({{"documentation"}}) == V{"1"});
  CHECK(run({{"api"}, false, "pdf"}) == V{"1"});
  // Korean without spaces (trigram), and sender names.
  CHECK(run({{"거래소"}}) == V{"4"});
  CHECK(run({{"api"}, false, "", "sam"}) == V{"4"});
  // All vs any.
  CHECK(run({{"market", "testnet"}}).empty());
  CHECK(run({{"market", "testnet"}, true}).size() == 2);
  // Short terms fall back to substring matching.
  CHECK(run({{"MM"}}) == V{"2"});
  // Filters without terms list newest first; dates are [since, until).
  CHECK(run({{}, false, "document"}) == (V{"2", "1"}));
  CHECK(run({{}, false, "link"}) == V{"5"});
  SearchOptions window;
  window.sender = "8";
  window.after = 1000;
  window.before = 5000;
  CHECK(run(window) == V{"1"});
  // BM25 ranks the denser match first; recent sorts by time.
  SearchOptions api{{"api"}};
  auto ranked = run(api);
  CHECK(ranked.size() == 3 && ranked.front() == "3");
  api.recent = true;
  CHECK(run(api) == (V{"4", "3", "1"}));
  // Results carry a snippet, metadata and respect revocation.
  auto hit = (*h.search(support, {{"rate limits"}})).front();
  CHECK(hit.json.contains("\"snippet\":") && hit.json.contains("[rate limits]") &&
        hit.json.contains("\"sender\":\"Jamie Lee\"") && hit.sent == 3000);
  // Stream mode: (afterId, uptoId], oldest first, own messages optional.
  CHECK(h.latest(support) == 5);
  CHECK(h.update(support, 6, 6, std::string_view("my reply"), 6000,
                 R"({"outgoing":true,"sent_by":"you"})"));
  SearchOptions s;
  s.afterId = 2;
  s.uptoId = 5;
  CHECK(run(s) == (V{"3", "4", "5"}));
  s.uptoId = 6;
  s.incomingOnly = true;
  CHECK(run(s) == (V{"3", "4", "5"}));
  s.incomingOnly = false;
  s.terms = {"api"};
  CHECK(run(s) == (V{"3", "4"}));
  auto before = History::changes();
  CHECK(h.update(support, 7, 7, std::string_view("new"), 7000));
  CHECK(History::changes() != before);
  h.revoke();
  CHECK(!h.search(support, {{"api"}}) && !h.latest(support));
  std::cout << "Ranked search, file names, Korean, filters, dates and BM25 passed\n";
}
// Saved stores (production): no row cap, survive a reopen, continue
// sequences above the stored ones, re-date expiry for a changed window,
// remember how far back the load reached and delete their files on revoke.
static Id savedNow = 10000;
static void savedStore() {
  char folder[] = "/tmp/tgk-history-XXXXXX";
  CHECK(mkdtemp(folder));
  // SQLite refuses symbolic links in the path (/tmp is one on macOS).
  char real[PATH_MAX];
  CHECK(realpath(folder, real));
  auto path = std::string(real) + "/0.sqlite";
  auto exists = [&] { return access(path.c_str(), F_OK) == 0; };
  bool refused = false;
  try {
    History bad(rules, 0, 0); // no cap needs a file
  } catch (const std::invalid_argument &) {
    refused = true;
  }
  CHECK(refused);
  {
    History h(rules, 0, 0, [] { return savedNow; }, path);
    CHECK(h.saved() && !h.previousTop() && !h.loadedTo(0));
    // More rows than any in-memory cap would keep.
    for (Id id = 1; id <= 1500; ++id)
      CHECK(h.update(support, id, id, std::string_view("row"), 5000 + id));
    CHECK(h.update(support, 1501, 1501, std::string_view("deleted soon"), 9000));
    CHECK(h.update(support, 1501, 1502, {}));
    h.markLoaded(0);
  }
  CHECK(exists());
  {
    History h(rules, 0, 0, [] { return savedNow; }, path);
    CHECK(h.previousTop() == 1500 && h.previousBottom() == 1);
    // Rows without text (deleted, service messages) count for the newest
    // stored ID, which the restart gap check compares with Telegram's.
    CHECK(h.previousNewest() == 1501);
    CHECK(h.loadedTo(0) && h.loadedTo(100));
    CHECK(h.target(support, 1) == "row" && !h.target(support, 1501));
    // A new run's sequence 1 is newer than anything stored before.
    CHECK(h.update(support, 1500, 1, std::string_view("edited after restart"),
                   6500));
    CHECK(h.target(support, 1500) == "edited after restart");
    // The deletion tombstone survived the restart.
    CHECK(!h.read(support, "deleted")->contains("soon"));
    h.markLoaded(4000);
  }
  {
    // A wider window than the loaded one needs more history.
    History h(rules, 0, 0, [] { return savedNow; }, path);
    CHECK(!h.loadedTo(3000) && h.loadedTo(4000) && h.loadedTo(5000));
  }
  {
    // Narrow the window to 4000 seconds: rows sent before 6000 expire.
    History h(rules, 4000, 0, [] { return savedNow; }, path);
    CHECK(!h.target(support, 999) && h.target(support, 1001) == "row");
    CHECK(h.oldest() == 6001);
    h.revoke();
    CHECK(!h.read(support));
  }
  CHECK(!exists());
  // Reopening a large store must be quick: the account loop opens every
  // chat's store at once and treats a 2-second stall as a lost connection.
  {
    History big(rules, 0, 0, [] { return savedNow; }, path);
    std::string text(200, 'x');
    for (Id id = 1; id <= 40000; ++id) {
      text[id % 200] = char('a' + id % 26);
      CHECK(big.update(support, id, id, std::string_view(text), 5000 + id));
    }
  }
  for (Id window : {Id(0), Id(0), Id(100000), Id(100000)}) {
    auto start = std::chrono::steady_clock::now();
    History again(rules, window, 0, [] { return savedNow; }, path);
    auto took = std::chrono::steady_clock::now() - start;
    CHECK(again.previousTop() == 40000);
    // The second open with the same window changes nothing.
    std::cout << "reopen " << window << ": "
              << std::chrono::duration_cast<std::chrono::milliseconds>(took)
                     .count()
              << " ms\n";
    if (window == 0)
      CHECK(took < std::chrono::milliseconds(300));
  }
  {
    History drop(rules, 0, 0, [] { return savedNow; }, path);
    drop.revoke();
  }
  for (auto suffix : {"-wal", "-shm", "-journal"})
    CHECK(access((path + suffix).c_str(), F_OK) != 0);
  rmdir(folder);
  std::cout << "Saved history: reopen, sequence base, tombstones, load mark, "
               "expiry and revoke deletion passed\n";
}
int main() {
  savedStore();
  rankedSearch();
  static Id now = 100;
  {
    History reuse(rules, 10, 3, [] { return now; });
    for (Id seq = 1; seq <= 80; ++seq) {
      CHECK(reuse.update(support, 17, seq, "private sample", 100));
      CHECK(reuse.target(support, 17) == "private sample");
      CHECK(reuse.update(support, 17, ++seq, {}));
      CHECK(!reuse.target(support, 17));
      CHECK(!reuse.read(support, "private")->contains("sample"));
      CHECK(!reuse.read(support)->contains("sample"));
    }
    reuse.revoke();
    CHECK(!reuse.read(support));
  }
  {
    // A refresh that changes nothing (saved messages checked after a
    // restart) keeps cursors and the cached page; an edit or a deletion
    // still invalidates cursors, as documented.
    History paged(rules);
    CHECK(paged.update(support, 30, 1, "alpha one"));
    CHECK(paged.update(support, 31, 2, "alpha two"));
    CHECK(paged.update(support, 32, 3, "alpha three"));
    auto first = *paged.read(support, {}, 1);
    CHECK(first.contains("alpha three") && first.contains("cursor"));
    auto next = first.substr(first.find("cursor") + 9, 32);
    CHECK(paged.update(support, 31, 4, "alpha two"));   // unchanged
    CHECK(paged.update(support, 32, 5, "alpha three")); // unchanged
    auto second = paged.read(support, {}, 1, next);
    CHECK(second && second->contains("alpha two"));
    CHECK(paged.update(support, 32, 6, "alpha three edited"));
    CHECK(paged.read(support, {}, 1)->contains("alpha three edited"));
    CHECK(!paged.read(support, {}, 1, next)); // a change ends the cursor
    first = *paged.read(support, {}, 1);
    next = first.substr(first.find("cursor") + 9, 32);
    CHECK(paged.update(support, 31, 7, {})); // deleted
    CHECK(!paged.read(support, {}, 1, next));
    CHECK(!paged.read(support, {}, 3)->contains("alpha two"));
    // A check after a restart may change a message an agent is paging
    // through: its cursor stays valid and the first page shows the change.
    first = *paged.read(support, {}, 1);
    next = first.substr(first.find("cursor") + 9, 32);
    CHECK(paged.update(support, 32, 8, "alpha three checked", 0, {}, true));
    CHECK(paged.read(support, {}, 1)->contains("alpha three checked"));
    auto kept = paged.read(support, {}, 1, next);
    CHECK(kept && kept->contains("alpha one"));
  }
  History bounded(rules, 10, 3, [] { return now; });
  CHECK(bounded.update(support, 12, 1, "old BTC", 91));
  CHECK(bounded.update(support, 13, 2, "new BTC", 100));
  CHECK(bounded.read(support)->contains("old BTC"));
  auto page = *bounded.read(support, "BTC", 1);
  CHECK(page.contains("cursor"));
  auto token = page.substr(page.find("cursor") + 9, 32);
  CHECK(bounded.read(support, "BTC", 1, token)->contains("old BTC"));
  CHECK(bounded.target(support, 12) == "old BTC");
  now = 101;
  CHECK(!bounded.target(support, 12));
  CHECK(!bounded.read(support)->contains("old BTC"));
  CHECK(!bounded.read(support, "BTC", 1, token));
  CHECK(!bounded.read(support, "BTC")->contains("old BTC"));
  CHECK(bounded.update(support, 14, 3, "future", 102));
  CHECK(!bounded.read(support)->contains("future"));
  CHECK(bounded.update(support, 15, 4, "newest", 101));
  CHECK(!bounded.update(support, 12, 5, "late", 101));
  CHECK(bounded.update(support, 16, 6, "added", 101));
  CHECK(!bounded.read(support, "BTC")->contains("BTC"));
  CHECK(!bounded.update(support, 13, 7, "late", 101));
  now = 111;
  bounded.sweep();
  now = 99;
  CHECK(!bounded.read(support)->contains("newest"));
  CHECK(bounded.update(support, 17, 8, "stale", 99));
  CHECK(!bounded.read(support)->contains("stale"));
  History h(rules);
  auto alt = support;
  alt.topic++;
  CHECK(!h.update(alt, 17, 1, "LEAK"));
  CHECK(!h.read(alt));
  CHECK(h.update(support, 17, 1, "거래소 BTC-USDT 0xAbC \"OK\""));
  for (auto term : {"거", "거래", "거래소", "btc-", "0xAbC", "\"OK\""})
    CHECK(h.read(support, term)->contains("USDT"));
  CHECK(!h.read(support, "BTC OR 거래소")->contains("USDT"));
  CHECK(h.update(support, 17, 2, "edited"));
  CHECK(!h.update(support, 17, 1, "stale"));
  CHECK(!h.read(support, "btc")->contains("edited"));
  CHECK(h.read(support, "edit")->contains("edited"));
  CHECK(h.update(support, 17, 3, {}));
  CHECK(!h.update(support, 17, 2, "resurrect"));
  CHECK(!h.read(support)->contains("edited"));
  CHECK(h.update(support, 18, 4, "again"));
  CHECK(h.update(support, 19, 5, "newer"));
  CHECK(h.read(support, {}, 1)->contains("\"more\":true"));
  CHECK(!h.read(support, {}, 1)->contains("again"));
  std::jthread reader([&] {
    for (int i = 0; i < 100; i++)
      h.read(support, "again");
  });
  h.revoke();
  CHECK(!h.read(support));
  CHECK(!h.update(support, 18, 6, "late"));
  std::cout << "Scope, Korean, token punctuation, edits, deletion and "
               "revocation passed\n";
}
