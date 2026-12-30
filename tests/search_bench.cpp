// Search benchmark: CHATS history files with ROWS messages each, searched one
// chat after another as the worker's search tool does, then merged.
//   search_bench DIR [CHATS ROWS]   (builds DIR once, reuses it afterwards)
// Prints per-query wall and CPU time and a hash of the exact results, so two
// builds can be compared for speed and identical output.
#include "history.hpp"
#include "fixtures.hpp"
#include <algorithm>
#include <atomic>
#include <thread>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>
using namespace tg;
static Id nowSeconds() { return 1767000000; }
static double cpuMs() {
  rusage u{};
  getrusage(RUSAGE_SELF, &u);
  return (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1e3 +
         (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e3;
}
int main(int argc, char **argv) {
  if (argc != 2 && argc != 4)
    return 2;
  std::string dir = argv[1];
  int chats = argc == 4 ? atoi(argv[2]) : 50;
  int rows = argc == 4 ? atoi(argv[3]) : 4000;
  bool fresh = !std::filesystem::exists(dir);
  std::filesystem::create_directories(dir);
  const char *words[] = {
      "거래소", "상장", "수수료", "입금", "출금", "확인", "부탁드립니다",
      "감사합니다", "계좌", "지갑", "API", "listing", "fee", "market",
      "maker", "rebate", "volume", "KYC", "KYB", "documents", "please",
      "confirm", "deposit", "withdrawal", "account", "settlement", "OTC",
      "spread", "liquidity", "contract", "invoice", "meeting", "tomorrow",
      "공유드립니다", "회의", "내일", "정산", "유동성", "스프레드", "계약서"};
  const char *people[] = {"Sam Park", "Jamie Lee", "Riley Chen", "Alex Kim",
                          "김민수", "이서연", "Jordan Wu", "Taylor Song"};
  const char *files[] = {"Exchange_API_Documentation.pdf", "MM_FAQ.docx",
                         "fee_schedule_2026.xlsx", "KYB_checklist.pdf",
                         "계약서_최종.pdf", "settlement_report.csv"};
  std::vector<std::unique_ptr<History>> stores;
  std::mt19937 rng(42);
  for (int c = 0; c < chats; ++c) {
    Rules r = rules;
    r.scope.peer = 1000 + c;
    stores.push_back(std::make_unique<History>(
        r, 0, 1000000, nowSeconds, dir + "/" + std::to_string(c) + ".sqlite"));
    if (!fresh)
      continue;
    for (int i = 1; i <= rows; ++i) {
      std::string body;
      int n = 4 + rng() % 30;
      for (int w = 0; w < n; ++w) {
        body += words[rng() % (sizeof words / sizeof *words)];
        body += ' ';
      }
      std::string meta = std::string("{\"sender\":\"") +
                         people[rng() % 8] + "\",\"sender_id\":\"" +
                         std::to_string(rng() % 8) + "\"";
      if (rng() % 10 == 0)
        meta += std::string(",\"media\":\"document\",\"file_name\":\"") +
                files[rng() % 6] + "\"";
      meta += "}";
      CHECK(stores.back()->update(r.scope, Id(i), Id(i), body,
                                  Id(1700000000 + i * 60), meta));
    }
  }
  struct Query {
    const char *name;
    SearchOptions o;
  };
  std::vector<Query> queries = {
      {"거래소", {{"거래소"}}},
      {"api", {{"api"}}},
      {"listing fee", {{"listing", "fee"}}},
      {"수수료 정산", {{"수수료", "정산"}}},
      {"rare: 계약서_최종", {{"계약서_최종"}}},
      {"recent api", {{"api"}, false, "", "", 0, 0, true}},
      {"documents filter", {{}, false, "document"}},
      {"short MM", {{"MM"}}},
  };
  for (auto &q : queries) {
    std::vector<double> wall;
    double cpu0 = cpuMs();
    size_t hash = 0, count = 0;
    for (int rep = 0; rep < 5; ++rep) {
      auto t = std::chrono::steady_clock::now();
      // The worker's merge: rank (when ranked), then newest first.
      bool ranked = !q.o.recent && !q.o.terms.empty();
      auto before = [&](const SearchHit &a, const SearchHit &b) {
        if (ranked && a.rank != b.rank)
          return a.rank < b.rank;
        return a.sent > b.sent;
      };
      std::vector<SearchHit> all;
#ifdef TWO_PHASE
      // Rank every chat in parallel, merge, render only the winners.
      std::vector<std::vector<RankedHit>> per(chats);
      std::atomic<int> next{0};
      std::vector<std::thread> pool;
      int threads = std::min<int>(chats, std::thread::hardware_concurrency());
      for (int k = 0; k < threads; ++k)
        pool.emplace_back([&] {
          for (int c; (c = next++) < chats;) {
            Scope s = rules.scope;
            s.peer = 1000 + c;
            if (auto r = stores[c]->rankTop(s, q.o))
              per[c] = std::move(*r);
          }
        });
      for (auto &th : pool)
        th.join();
      struct Pick {
        RankedHit h;
        int chat;
      };
      std::vector<Pick> picks;
      for (int c = 0; c < chats; ++c)
        for (auto &h : per[c])
          picks.push_back({h, c});
      std::stable_sort(picks.begin(), picks.end(), [&](auto &a, auto &b) {
        if (ranked && a.h.rank != b.h.rank)
          return a.h.rank < b.h.rank;
        return a.h.sent > b.h.sent;
      });
      if (picks.size() > q.o.limit)
        picks.resize(q.o.limit);
      std::vector<std::vector<Id>> ids(chats);
      for (auto &pk : picks)
        ids[pk.chat].push_back(pk.h.id);
      std::vector<std::vector<std::string>> json(chats);
      for (int c = 0; c < chats; ++c)
        if (!ids[c].empty()) {
          Scope s = rules.scope;
          s.peer = 1000 + c;
          json[c] = stores[c]->render(s, q.o, ids[c]);
        }
      std::vector<size_t> used(chats);
      for (auto &pk : picks)
        all.push_back({pk.h.rank, pk.h.sent, json[pk.chat][used[pk.chat]++],
                       pk.h.id});
#else
      for (int c = 0; c < chats; ++c) {
        Scope s = rules.scope;
        s.peer = 1000 + c;
        if (auto hits = stores[c]->search(s, q.o))
          for (auto &h : *hits)
            all.push_back(std::move(h));
      }
      std::stable_sort(all.begin(), all.end(), before);
      if (all.size() > q.o.limit)
        all.resize(q.o.limit);
#endif
      wall.push_back(std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t)
                         .count());
      hash = 0;
      for (auto &h : all)
        hash = hash * 31 + std::hash<std::string>{}(h.json) +
               std::hash<double>{}(h.rank);
      count = all.size();
    }
    std::sort(wall.begin(), wall.end());
    printf("%-20s median %8.2f ms  min %8.2f ms  cpu/run %8.2f ms  hits %zu  "
           "hash %016zx\n",
           q.name, wall[2], wall[0], (cpuMs() - cpu0) / 5, count, hash);
  }
}
