// Isolate the in-memory edit path from scheduling and stdio costs.
#include "fixtures.hpp"
#include "history.hpp"
#include <algorithm>
#include <chrono>
#include <vector>
using namespace tg;
int main() {
  static Id now = 1000;
  History h(rules, 86400, 1024, [] { return now; });
  for (Id i = 1; i <= 20; ++i)
    CHECK(h.update(support, i, 1, std::string(112, 'x'), now));
  Id seq = 1;
  for (int trial = 0; trial < 3; trial++) {
    std::vector<double> samples;
    samples.reserve(10000);
    for (int i = 0; i < 10000; i++) {
      auto text = i % 2 ? "Updated" : "Edited";
      auto start = std::chrono::steady_clock::now();
      CHECK(h.update(support, 17, ++seq, {}));
      CHECK(h.update(support, 17, ++seq, text, now));
      auto page = h.read(support);
      auto end = std::chrono::steady_clock::now();
      CHECK(page && page->contains(text) &&
            !page->contains(i % 2 ? "Edited" : "Updated"));
      samples.push_back(
          std::chrono::duration<double, std::micro>(end - start).count());
    }
    std::sort(samples.begin(), samples.end());
    std::cout << samples[5000] << " " << samples[9500] << " " << samples[9900]
              << " " << samples.back() << "\n";
  }
}
