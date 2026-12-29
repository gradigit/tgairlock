#ifdef TG_REPLAY_DELIVERY
#include "replay_delivery.hpp"
static tg::ReplayDelivery transport;
#endif
#include "format.hpp"
#include "history.hpp"
#include "listener.hpp"
#include "outbox.hpp"
#include "owner_server.hpp"
#include "upload.hpp"
#include <atomic>
#include <charconv>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <set>
#include <shared_mutex>
#include <simdjson.h>
#include <thread>
using namespace tg;
#include "attachment_review.hpp"
#include "attachment_rpc.hpp"
#include "rpc.hpp"
namespace {
// Fixtures are deliberately distinct from any live user state.
Id instant();
struct Conversation {
  string_view ref;
  Rules rules;
  string_view summary;
  string_view fixture;
  unique_ptr<History> history;
  unique_ptr<Outbox> box;
  void update(Id id, Id seq, optional<string_view> body) {
    if (!history->update(rules.scope, id, seq, body))
      return;
    box->invalidateSource(rules.scope, id);
  }
  void refresh() {
    rules = box->current();
    history = make_unique<History>(rules);
    history->update(rules.scope, 17, 1, fixture);
  }
  Conversation(string_view id, Rules r, string_view label, string_view body)
      : ref(id), rules(r), summary(label), fixture(body) {}
};
Conversation chats[] = {{"c1",
                         {.version = 1,
                          .scope = {1, 2, Kind::group, 3, 4, 1},
                          .visibility = Mode::automatic,
                          .send = Mode::confirmed,
                          .reply = Mode::directed,
                          .react = Mode::hidden,
                          .upload = Mode::confirmed},
                         R"({"chat":"c1","title":"Support"})",
                         "테스트 update"},
                        {"c2",
                         {1, {1, 2, Kind::group, 9, 4, 1}, Mode::hidden},
                         R"({"chat":"c2","title":"Support"})",
                         "HIDDEN_MARKER"},
                        {"self",
                         {1, {1, 2, Kind::self, 1, 0, 1}, Mode::automatic},
                         R"({"chat":"self"})",
                         "SELF_MARKER"}};
void stopAll() {
  sweepUploads(UINT64_MAX);
  for (auto &c : chats)
    if (c.box)
      c.box->stop();
}
bool stopped() { return chats[0].box->paused(); }
bool configure(string_view command) {
  for (auto &c : chats) {
    if (!c.box)
      continue;
    auto prefix = "policy " + string(c.ref) + " " +
                  to_string(c.rules.scope.revision) + " ";
    if (!command.starts_with(prefix))
      continue;
    auto modes = command.substr(prefix.size());
    if (modes.size() != 5 || modes.find_first_not_of("01234") != modes.npos)
      return false;
    auto mode = [&](size_t i) { return Mode(modes[i] - '0'); };
    // Automatic writes use worker-owned fixed templates only.
    for (int i = 1; i < 5; i++) {
      if (mode(i) == Mode::read_only)
        return false;
      if (mode(0) <= Mode::read_only && mode(i) != Mode::hidden)
        return false;
      if (mode(i) == Mode::automatic && i == 4)
        return false;
      if (mode(0) < Mode::automatic && mode(i) > mode(0))
        return false;
    }
    auto next = c.rules;
    next.scope.revision++;
    next.visibility = mode(0);
    next.send = mode(1);
    next.reply = mode(2);
    next.react = mode(3);
    next.upload = mode(4);
    if (!c.box->replace(next))
      return false;
    sweepUploads(0, c.rules.scope);
    c.refresh();
    return true;
  }
  return false;
}
string settings() {
  string result = "[";
  for (auto &c : chats) {
    if (!c.box)
      continue;
    if (result.size() > 1)
      result += ',';
    auto &r = c.rules;
    result += "{\"id\":\"" + string(c.ref) + "\",\"peer\":\"" +
              to_string(r.scope.peer) +
              "\",\"revision\":" + to_string(r.scope.revision) + ",\"modes\":[";
    for (auto m : {r.visibility, r.send, r.reply, r.react, r.upload})
      result += to_string(int(m)) + ",";
    result.pop_back();
    result += "]}";
  }
  return result + "]";
}
Id instant() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::steady_clock::now().time_since_epoch())
             .count() +
         1;
}
string ownerResponse(string line, owner::Verifier *verifier) {
  unique_lock guard(delivery);
  if (verifier && line != "list" && !line.starts_with("preview ")) {
    auto split = line.find(':');
    if (split == line.npos ||
        !verifier->verify(line.substr(split + 1), line.substr(0, split),
                          instant()))
      line = "invalid";
    else
      line.erase(0, split + 1);
  }
  if (line.size() > 160)
    throw Invalid{};
  bool accepted = false;
  string preview;
  if (line.starts_with("policy "))
    accepted = configure(line);
  else if (line == "list")
    accepted = true;
  else if (line == "stop") {
    stopAll();
    accepted = true;
  } else {
    for (auto &c : chats)
      if (c.box)
        for (auto &r : c.box->reviews(instant())) {
          const auto &digest = r.fingerprint;
          if (auto page = attachments::attachmentPreview(r, line);
              !page.empty()) {
            preview = std::move(page);
            accepted = true;
          } else if (line == "reject " + digest) {
            accepted = c.box
                           ->inspect(r.action->task.scope, r.action->task.id,
                                     instant(), true)
                           .state == State::cancelled;
          } else if (line == "instruct " + digest ||
                     line == "confirm " + digest) {
            auto &action = *r.action;
            if ((action.task.op == Op::reply || action.task.op == Op::react) &&
                (!action.replyContext ||
                 action.replyContext !=
                     c.history->target(action.task.scope,
                                       action.task.target))) {
              c.box->inspect(action.task.scope, action.task.id, instant(),
                             true);
              continue;
            }
            auto status = c.box->authorize(*r.action, instant(),
                                           line.starts_with("confirm "));
            accepted = status.state == State::sent ||
                       status.state == State::pending ||
                       status.state == State::checking ||
                       status.state == State::confirmation;
          }
        }
  }
  vector<Outbox::Review> rows;
  for (auto &c : chats)
    if (c.box) {
      auto items = c.box->reviews(instant());
      for (auto &item : items)
        rows.push_back(std::move(item));
    }
  auto policies = settings();
  guard.unlock();
  string snapshot = string("{\"accepted\":") + (accepted ? "true" : "false") +
                    ",\"stopped\":" + (stopped() ? "true" : "false") +
                    ",\"policies\":" + policies + ",\"items\":[";
  for (auto &r : rows) {
    if (snapshot.back() != '[')
      snapshot += ',';
    const auto &a = *r.action;
    auto &t = a.task;
    snapshot += "{\"account\":" + to_string(t.scope.account) +
                ",\"principal\":" + to_string(t.scope.principal) +
                ",\"topic\":" + to_string(t.scope.topic) + ",\"operation\":\"" +
                (t.op == Op::send    ? "send"
                 : t.op == Op::reply ? "reply"
                                     : "react") +
                "\",\"peer\":\"" + to_string(t.scope.peer) + "\",\"id\":\"" +
                r.fingerprint + "\",\"action\":\"" + to_string(t.id) +
                "\",\"text\":" + quoteText(a.text) +
                ",\"format\":" + quoteText(a.format) + ",\"target\":\"" +
                to_string(t.target) + "\",\"stage\":\"" +
                (r.stage == State::confirmation ? "confirm" : "instruct") +
                "\",\"remaining\":" + to_string(r.remaining) + "}";
    if (a.replyContext) {
      snapshot.pop_back();
      snapshot += ",\"replyContext\":" + quoteText(*a.replyContext) + "}";
    }
    if (t.upload) {
      snapshot.pop_back();
      snapshot += attachments::attachmentFields(r) + "}";
    }
  }
  snapshot += "]" + preview;
  if (verifier)
    snapshot += ",\"nonce\":\"" + verifier->challenge(instant()) + "\"";
  return snapshot + "}";
}
void ownerLoop(bool signedMode) {
  try {
    string line;
    unique_ptr<owner::Verifier> verifier;
    if (signedMode) {
      if (!getline(cin, line))
        _exit(1);
      verifier = make_unique<owner::Verifier>(line);
    }
    while (getline(cin, line)) {
      if (line.size() > owner::signatureHexLimit + 170)
        break;
      cout << ownerResponse(line, verifier.get()) << endl;
      if (!cout)
        break;
    }
  } catch (...) {
  }
  _exit(0);
}
// Only available in explicit replay mode, using a separate inherited stream.
// An acknowledgment is a barrier for previously admitted socket writes.
void replay(bool signedOwner) {
  char op;
  auto &c = chats[0];
  Id seq = 1;
  while (cin.get(op)) {
    unique_lock guard(delivery);
    // The signed harness accepts network events only. All decisions must
    // arrive through the authenticated owner socket.
    if (signedOwner && string_view("edkxzpwfy").find(op) == string_view::npos) {
      cout << "ignored" << endl;
      continue;
    }
    switch (op) {
#ifdef TG_REPLAY_DELIVERY
    case 'k':
    case 'x':
    case 'z':
    case 'p':
    case 'w':
    case 'f':
    case 'y':
      cout << (transport.step(op) ? "applied" : "ignored") << endl;
      continue;
#endif
    case 't':
    case 'u':
    case 'v': {
      auto now = Id(time(nullptr));
      auto result = c.box->automate({c.rules.scope, 37, 42, now, false,
                                     op == 't'   ? "/like"
                                     : op == 'u' ? "/ack"
                                                 : "/status"},
                                    42, now);
      cout << (result.state == State::sent ? "sent" : "denied") << endl;
      continue;
    }
    case 'b':
      for (int i = 18; i <= 36; ++i)
        c.update(i, ++seq, std::string(112, 'x'));
      break;
    case 'e':
      c.update(17, ++seq, "edited BTC-USDT");
      break;
    case 'd':
      c.update(17, ++seq, {});
      break;
    // Dedicated test harness only. These fixed actions are never taken from
    // MCP.
    case 'i':
    case 'a':
    case 'j': {
      Action sample{
          {c.rules.scope, 101, Op::send, 0, false}, "QA sample", {}, {}};
      if (op == 'j')
        sample = {
            {c.rules.scope, 102, Op::reply, 17, false}, "Acknowledged", {}, {}};
      if (op == 'j')
        sample.replyContext = string(c.fixture);
      c.box->authorize(sample, instant(), op == 'a');
      break;
    }
    case 's':
      stopAll();
      break;
    case 'r':
      stopAll();
      c.rules.visibility = Mode::hidden;
      ++c.rules.scope.revision;
      c.history->revoke();
      break;
    default:
      return;
    }
    cout << "applied" << endl;
  }
}
// Mirror compact JSON for clients that consume only text content.
Id parseId(string_view str) {
  Id id{};
  require(!str.empty() && str.front() != '0' && str.size() <= 19);
  auto result = from_chars(str.begin(), str.end(), id);
  require(result.ec == errc() && result.ptr == str.end() && id &&
          id <= INT64_MAX);
  return id;
}
string actionResult(string_view name, Json args) {
  const auto &c = chats[str(args, "chat") == "c2" ? 1 : 0];
  constexpr auto unavailable =
      R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  if (str(args, "chat") != c.ref || c.rules.visibility == Mode::hidden)
    return unavailable;
  // serve() owns a fresh thread for each accepted connection.
  thread_local auto staged = registerUpload();
  auto &upload = *staged;
  if (name == "stage_file") {
    if (stopped() || c.rules.upload < Mode::confirmed ||
        c.rules.visibility < Mode::confirmed)
      return unavailable;
    return stageBytes(upload, c.rules.scope, instant(), args);
  }
  auto id = parseId(str(args, "action_id"));
  Status status;
  if (name == "propose_action") {
    fields(args, {"chat", "action_id", "text", "operation", "target", "file",
                  "media", "format"});
    auto op = str(args, "operation");
    auto text = str(args, "text");
    require(!text.empty() && text.size() <= 4096 &&
            text.find(char(0)) == text.npos);
    require(op == "send" || op == "reply" || op == "react");
    if (op == "react")
      require(text == "👍" && args["file"].error() && args["format"].error());
    Id target = 0;
    if (op != "send") {
      target = parseId(str(args, "target"));

    } else
      require(args["target"].error() != simdjson::SUCCESS);
    Action a{{c.rules.scope, id,
              op == "send"    ? Op::send
              : op == "reply" ? Op::reply
                              : Op::react,
              target, false},
             string(text),
             {},
             {}};
    if (target) {
      a.replyContext = c.history->target(c.rules.scope, target);
      if (!a.replyContext)
        return unavailable;
    }
    if (!args["format"].error()) {
      auto spec = str(args, "format");
      require(!spec.empty() && validFormat(text, spec));
      a.format = spec;
    }
    if (!args["media"].error()) {
      auto media = str(args, "media");
      require(!args["file"].error() &&
              (media == "document" || media == "photo"));
      a.task.photo = media == "photo";
    }
    if (!args["file"].error() &&
        !upload.attach(a, str(args, "file"), instant()))
      return unavailable;
    status = c.box->propose(std::move(a), instant());
  } else {
    fields(args, {"chat", "action_id"});
    status =
        c.box->inspect(c.rules.scope, id, instant(), name == "cancel_action");
  }
  if (status.state == State::unavailable)
    return unavailable;
  constexpr string_view names[] = {"unavailable",  "conflict",  "instruction",
                                   "confirmation", "cancelled", "expired",
                                   "dispatching",  "unknown",   "sent",
                                   "failed",       "pending",   "checking"};
  auto index = static_cast<size_t>(status.state);
  require(index < size(names));
  string out = R"({"simulated":true,"action_id":")" + to_string(id) +
               R"(","state":")" + string(names[index]) + "\"";
  if (status.state == State::sent && status.receipt)
    out += ",\"receipt\":\"" + to_string(status.receipt) + "\"";
  return content(out + "}");
}
string readMessages(uid_t, bool list, string_view target,
                    optional<string_view> query, unsigned limit,
                    string_view cursor) {
  string data = "{\"chats\":[";
  for (auto &c : chats) {
    Action read{{c.rules.scope, 0, Op::read, 0, false}, {}, {}, {}};
    if (decide(c.rules, read, {}, 1) != Decision::ready)
      continue;
    if (list) {
      if (data.back() != '[')
        data += ',';
      data += c.summary;
    } else if (c.ref == target) {
      auto data = c.history->read(c.rules.scope, query, limit, cursor, content);
      if (data)
        return std::move(*data);
    }
  }
  if (!list)
    return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  return content(data + "]}");
}
} // namespace
int main(int argc, char **argv) {
#ifdef TG_REPLAY_DELIVERY
  if ((argc != 3 && argc != 4) || string_view(argv[1]) != "--fixture-replay")
    return 2;
  const bool persistent = argc == 4;
#else
  const bool persistent =
      argc == 4 && string_view(argv[1]) == "--persistent-simulation";
#endif
  bool isolated = argc == 4 && string_view(argv[1]) == "--isolated-simulation";
  uid_t allowed = geteuid();
  if (persistent) {
    try {
      owner::Verifier check(argv[3]);
    } catch (...) {
      return 2;
    }
  } else if (isolated) {
    auto uid = ipc::parseUid(argv[3]);
    if (!uid || *uid == geteuid())
      return 2;
    allowed = *uid;
  } else if (argc != 3 || (string_view(argv[1]) != "--synthetic" &&
                           string_view(argv[1]) != "--owner-simulation" &&
                           string_view(argv[1]) != "--signed-simulation" &&
                           string_view(argv[1]) != "--fixture-replay"))
    return 2;
  signal(SIGPIPE, SIG_IGN);
  umask(0077);
  ipc::Listener listener;
  int fd = listener.start(argv[2], isolated);
  if (fd < 0)
    return 1;
  try {
    auto directory = std::filesystem::canonical(
        std::filesystem::path(argv[2]).parent_path());
    if (isolated) {
      directory /= "state-" + to_string(allowed);
      struct stat state{};
      if ((mkdir(directory.c_str(), 0700) && errno != EEXIST) ||
          lstat(directory.c_str(), &state) || !S_ISDIR(state.st_mode) ||
          state.st_uid != geteuid() || (state.st_mode & 07777) != 0700 ||
          !ipc::noExtendedAcl(directory.c_str(), state))
        return 1;
      // An isolated simulation has no trusted owner endpoint. Start read-only.
      chats[0].rules.visibility = Mode::read_only;
      chats[0].rules.send = chats[0].rules.reply = chats[0].rules.upload =
          Mode::hidden;
      for (auto &c : chats)
        c.rules.scope.principal = allowed;
    }
    auto db = directory / "synthetic-actions.sqlite";
    for (auto &c : chats) {
      if (c.rules.scope.kind != Kind::group)
        continue;
      auto path =
          c.ref == "c1" ? db : db.parent_path() / "synthetic-actions-c2.sqlite";
#ifdef TG_REPLAY_DELIVERY
      c.box = make_unique<Outbox>(
          path.c_str(), c.rules,
          [&c](const Action &a) { return transport.submit(*c.box, a); },
          [&c](const Task &t, Id expires) {
            return transport.begin(*c.box, t, expires, instant());
          });
#else
      c.box = make_unique<Outbox>(path.c_str(), c.rules, [](const Action &a) {
        return Status{State::sent, a.task.id & Id(INT64_MAX)};
      });
#endif
      if (isolated && c.box->current().scope != c.rules.scope)
        return 1;
      c.refresh();
    }
    if (stopped())
      stopAll();
  } catch (const std::exception &) {
    std::cerr << "Unable to open synthetic action store\n";
    return 1;
  }
  ipc::Listener control;
  if (persistent) {
    int endpoint = control.start(string(argv[2]) + ".owner");
    if (endpoint < 0)
      return 1;
    thread(owner::server::listenOwner, endpoint, string(argv[3]), instant,
           ownerResponse, geteuid())
        .detach();
  }
  if (string_view(argv[1]) == "--fixture-replay")
    thread(replay, persistent).detach();
  cout << "ready" << endl;
  bool signedMode = string_view(argv[1]) == "--signed-simulation";
  if (string_view(argv[1]) == "--owner-simulation" || signedMode)
    thread(ownerLoop, signedMode).detach();
  thread([] {
    for (;;) {
      this_thread::sleep_for(chrono::seconds(1));
      unique_lock guard(delivery);
      auto now = instant();
      sweepUploads(now);
      try {
        for (auto &c : chats)
          if (c.box)
            c.box->sweep(now);
      } catch (...) {
        _exit(1);
      }
    }
  }).detach();
  return acceptClients(fd, allowed);
}
