#include "collector.hpp"
#include "shutdown.hpp"
#include <chrono>
#include <iostream>
#include <td/telegram/Client.h>
#include <td/telegram/td_api.h>
namespace api = td::td_api;
int main(int argc, char **) {
  tg::Shutdown shutdown;
  using namespace std::chrono;
  td::ClientManager::execute(api::make_object<api::setLogVerbosityLevel>(0));
  td::ClientManager manager;
  const auto id = manager.create_client_id();
  auto ms = []() {
    return tg::Id(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
            .count());
  };
  tg::Id ticket = 0;
  int requests = 0;
  tg::Collector collector(id, 1, [&](tg::Id key, tg::Collector::Request q) {
    ++requests;
    if (q->get_id() != api::getAuthorizationState::ID)
      throw std::runtime_error("unexpected request before login");
    ticket = key;
    manager.send(id, key, std::move(q));
  });
  tg::Task task{{1, 2, tg::Kind::group, 3, 4, 1}, 101, tg::Op::send, 0, false};
  if (!collector.begin(task, 1, ms()))
    return 3;
  bool waiting = false;
  auto deadline = steady_clock::now() + seconds(10);
  while (steady_clock::now() < deadline) {
    auto r = manager.receive(.2);
    if (!r.object || r.client_id != id)
      continue;
    if (r.request_id == ticket) {
      if (r.object->get_id() != api::authorizationStateWaitTdlibParameters::ID)
        return 2;
      if (!collector.receive(r.client_id, r.request_id, r.object, ms()) ||
          requests != 1 || collector.ready() ||
          collector.take(task, ms()).observed)
        return 4;
      waiting = true;
      tg::Shutdown::install();
      std::raise(argc == 1 ? SIGTERM : SIGINT);
      if (!shutdown.begin() || shutdown.begin())
        return 5;
      manager.send(id, 2, api::make_object<api::close>());
    }
    if (r.request_id == 0 &&
        r.object->get_id() == api::updateAuthorizationState::ID) {
      auto &state = static_cast<api::updateAuthorizationState &>(*r.object)
                        .authorization_state_;
      if (state && state->get_id() == api::authorizationStateClosed::ID &&
          waiting) {
        std::cout << "TDLib blocked preflight before identity lookup and "
                     "closed cleanly "
                     "without credentials\n";
        return 0;
      }
    }
  }
  return 1;
}
