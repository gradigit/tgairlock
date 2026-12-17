#pragma once
#include "policy.hpp"
#include <cstdlib>
#include <iostream>
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      std::cerr << __FILE__ << ":" << __LINE__ << " failed " << #x             \
                << std::endl;                                                  \
      std::abort();                                                            \
    }                                                                          \
  } while (false)
namespace tg {
constexpr Scope support{1, 2, Kind::group, 3, 4, 1};
constexpr Rules rules{1,
                      support,
                      Mode::automatic,
                      Mode::directed,
                      Mode::directed,
                      Mode::automatic,
                      Mode::confirmed};
inline Action reply{{support, 8, Op::reply, 17, false}, "Received", {}, {}};
inline Action reaction{{support, 9, Op::react, 17, false}, "👍", {}, {}};
inline Action pdf{
    {support, 10, Op::reply, 17, true}, "Report", "report.pdf", "%PDF-test"};
} // namespace tg
