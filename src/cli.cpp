#include "format.hpp"
#include "quote.hpp"
#include "upload.hpp"
#include "worker_peer.hpp"
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <simdjson.h>
#include <vector>
using namespace std;
using tg::quoteText;
namespace {
constexpr auto usage =
    R"(tg --socket /absolute/path [--service-uid UID] [--worker-cdhash HASH] COMMAND
  chats
  history CHAT [--limit N] [--cursor TOKEN]
  search-in CHAT [--limit N] [--cursor TOKEN] one chat, query on stdin
  propose CHAT ACTION_ID [--reply-to ID] [--file|--photo|--video|--voice|--audio|--animation PATH]
          [--format STYLE:START:LENGTH,...] [--schedule YYYY-MM-DDTHH:MM:SSZ]
                                              message or caption on stdin
  react CHAT ACTION_ID TARGET_ID [EMOJI]      propose a reaction (default 👍)
  edit CHAT ACTION_ID MESSAGE_ID [--format ...]   new text on stdin (own messages)
  delete CHAT ACTION_ID MESSAGE_ID            delete an own message for everyone
  forward CHAT ACTION_ID FROM_CHAT MESSAGE_ID forward a visible message into CHAT
  sticker CHAT ACTION_ID STICKER [--reply-to ID] [--schedule WHEN]
  stickers sets | recent | SET_ID | search EMOJI_OR_WORDS
                                              sticker tokens for the sticker command
  status CHAT ACTION_ID
  cancel CHAT ACTION_ID
  search [QUERY] [--chat ALIAS]... [--media TYPE] [--sender NAME|ID]
         [--since YYYY-MM-DD] [--until YYYY-MM-DD] [--any] [--recent] [--limit N] [--deep]
  info CHAT                                   title, type, members, pinned
  members CHAT
  photo CHAT [USER_ID]                        saves the image, prints its path
  download CHAT MESSAGE_ID                    saves the file, prints its path
  sent [CHAT] [--limit N]                     messages agents sent (ledger)
  watch [QUERY] [--chat ALIAS]... [--media TYPE] [--sender NAME|ID] [--any]
        [--outgoing] [--cursor-file PATH] [--once]
                                              one JSON line per new message; runs until stopped,
                                              resuming from the cursor file across restarts
  tools                                       tool names and descriptions
  call TOOL JSON_ARGUMENTS                    any MCP tool, e.g. call search '{"query":"faq"}'
  admin status
  admin chats                                 Telegram chats with titles (owner switch required)
  admin add ALIAS CHAT_ID TOPIC DAYS          start reading a chat, read-only
  admin remove ALIAS
  admin days ALIAS DAYS
  admin sending ALIAS off|approval|autonomous [PER_HOUR]
  admin request REQUEST_ID                    outcome of a request waiting for the owner
  admin join @NAME|LINK                       join a channel or group
  admin create-group TITLE [USER_ID...]       create a group
                                              Each change follows the owner's permission:
                                              off refuses, ask waits for approval, allowed applies

Outputs JSON. Use the same decimal ACTION_ID to check a proposal after an interruption.
Proposals require independent owner authorization. There is no approval command.
)";
struct Usage {};
struct Unavailable {};
void check(bool ok) {
  if (!ok)
    throw runtime_error("transport");
}
struct File {
  int fd;
  ~File() {
    if (fd >= 0)
      close(fd);
  }
};
string input(int fd, size_t limit) {
  string data;
  char buffer[16384];
  for (;;) {
    auto n = read(fd, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 || data.size() + n > limit)
      throw Usage{};
    if (!n)
      return data;
    data.append(buffer, n);
  }
}
struct Client {
  File channel{socket(AF_UNIX, SOCK_STREAM, 0)};
  simdjson::dom::parser parser;
  int sequence = 0;
  explicit Client(string_view path, uid_t service, string_view digest) {
    auto addr = ipc::address(string(path));
    int fd = channel.fd;
    timeval timeout{10, 0};
    check(addr && fd >= 0 &&
          ipc::connectWorker(fd, *addr, service, digest) ==
              ipc::Connection::ready &&
          !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) &&
          !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout));
    auto hello = rpc(
        "initialize",
        R"({"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"tgk","version":"0.1"}})");
    check(hello["capabilities"]["tools"].is_object());
    string ack = R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
    check(ipc::sendFrame(fd, ack) && ipc::frame(fd) == "+ready");
  }
  simdjson::dom::element rpc(string_view method, string params) {
    string body = "{\"jsonrpc\":\"2.0\",\"id\":" + to_string(++sequence) +
                  ",\"method\":" + quoteText(method) + ",\"params\":" + params +
                  "}";
    check(ipc::sendFrame(channel.fd, body));
    auto frame = ipc::frame(channel.fd);
    check(frame.has_value());
    auto j = parser.parse(*frame).value();
    check(j["id"].get_int64().value() == sequence);
    if (!j["error"].error())
      throw Unavailable{};
    return j["result"].value();
  }
  // Full tool result, including image content.
  simdjson::dom::element callRaw(string_view tool, const string &args) {
    auto result = rpc("tools/call", "{\"name\":" + quoteText(tool) +
                                        ",\"arguments\":{" + args + "}}");
    if (!result["isError"].error() && result["isError"].get_bool().value())
      throw Unavailable{};
    return result;
  }
  simdjson::dom::element list() { return rpc("tools/list", "{}"); }
  void patient() { // for wait_for_messages, which blocks up to 60 s
    timeval timeout{75, 0};
    check(!setsockopt(channel.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                      sizeof timeout));
  }
  simdjson::dom::element call(string_view tool, const string &args) {
    auto result = rpc("tools/call", "{\"name\":" + quoteText(tool) +
                                        ",\"arguments\":{" + args + "}}");
    if (!result["isError"].error() && result["isError"].get_bool().value())
      throw Unavailable{};
    return result["structuredContent"].value();
  }
  string stage(const string &chat, string path) {
    auto name = filesystem::path(path).filename().string();
    if (!tg::Upload::validName(name))
      throw Usage{};
    File file{
        open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC)};
    struct stat st{};
    if (file.fd < 0 || fstat(file.fd, &st) || !S_ISREG(st.st_mode) ||
        st.st_size < 1 || st.st_size > 10485760)
      throw Usage{};
    auto data = input(file.fd, 10485760);
    if (data.size() != size_t(st.st_size))
      throw Usage{};
    auto meta = chat + ",\"name\":" + quoteText(name) +
                ",\"size\":" + to_string(data.size()) +
                ",\"sha256\":" + quoteText(tg::sha256(data));
    string token;
    for (size_t offset = 0; offset < data.size();) {
      size_t size = min<size_t>(262144, data.size() - offset);
      auto args = meta + ",\"offset\":" + to_string(offset) + ",\"hex\":\"" +
                  tg::hexString(reinterpret_cast<const unsigned char *>(
                                    data.data() + offset),
                                size) +
                  "\"";
      if (offset)
        args += ",\"file\":" + quoteText(token);
      auto part = call("stage_file", args);
      auto returned = part["file"].get_string().value();
      check(!returned.empty() && (!offset || returned == token));
      token = returned;
      offset += size;
      check(part["offset"].get_uint64().value() == offset &&
            part["complete"].get_bool().value() == (offset == data.size()));
    }
    return token;
  }
};
long long number(string_view text) {
  long long n{};
  auto result = from_chars(text.begin(), text.end(), n);
  if (result.ec != errc{} || result.ptr != text.end() || n <= 0 ||
      text.starts_with('0'))
    throw Usage{};
  return n;
}
// Images come back inline as base64; the CLI saves them to a private
// temporary file and prints the path instead.
string unbase64(string_view in) {
  auto value = [](char c) -> int {
    if (c >= 'A' && c <= 'Z')
      return c - 'A';
    if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
    if (c >= '0' && c <= '9')
      return c - '0' + 52;
    if (c == '+')
      return 62;
    if (c == '/')
      return 63;
    return -1;
  };
  string out;
  int bits = 0, buffer = 0;
  for (char c : in) {
    int v = value(c);
    if (v < 0)
      continue;
    buffer = (buffer << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += char((buffer >> bits) & 0xff);
    }
  }
  return out;
}
string printResult(simdjson::dom::element result) {
  auto content = result["content"];
  if (!content.error())
    for (auto item : content.get_array()) {
      if (item["type"].error() || item["type"].get_string().value() != "image")
        continue;
      string mime(item["mimeType"].get_string().value());
      auto ext = mime == "image/png"    ? ".png"
                 : mime == "image/webp" ? ".webp"
                                        : ".jpg";
      const char *base = getenv("TMPDIR");
      string path =
          string(base && *base ? base : "/tmp/") + "/tgk-XXXXXX" + ext;
      vector<char> name(path.begin(), path.end());
      name.push_back(0);
      int fd = mkstemps(name.data(), int(strlen(ext)));
      check(fd >= 0);
      auto bytes = unbase64(item["data"].get_string().value());
      bool ok = write(fd, bytes.data(), bytes.size()) == ssize_t(bytes.size());
      close(fd);
      check(ok);
      return "{\"path\":" + quoteText(name.data()) +
             ",\"mime\":" + quoteText(mime) +
             ",\"size\":" + to_string(bytes.size()) + "}";
    }
  auto structured = result["structuredContent"];
  return string(
      simdjson::minify(structured.error() ? result : structured.value()));
}
int run(int argc, char **argv) {
  if (argc == 2 && string_view(argv[1]) == "--help") {
    cout << usage;
    return 0;
  }
  if (argc < 4 || string_view(argv[1]) != "--socket")
    throw Usage{};
  vector<string_view> v(argv + 3, argv + argc);
  uid_t service = geteuid();
  if (v.front() == "--service-uid") {
    if (v.size() < 3)
      throw Usage{};
    auto uid = ipc::parseUid(v[1]);
    if (!uid)
      throw Usage{};
    service = *uid;
    v.erase(v.begin(), v.begin() + 2);
  }
  string_view workerHash;
  if (v.front() == "--worker-cdhash") {
    if (!ipc::canPinBuild || v.size() < 3 || !ipc::validHash(v[1]))
      throw Usage{};
    workerHash = v[1];
    v.erase(v.begin(), v.begin() + 2);
  }
  auto cmd = v[0];
  // Read tools, the ledger and a generic passthrough.
  if (cmd == "search" || cmd == "info" || cmd == "members" || cmd == "photo" ||
      cmd == "download" || cmd == "sent" || cmd == "tools" || cmd == "call") {
    string tool, body;
    auto add = [&](const string &field) {
      body += (body.empty() ? "" : ",") + field;
    };
    if (cmd == "tools") {
      if (v.size() != 1)
        throw Usage{};
      Client client(argv[2], service, workerHash);
      string out = "{\"tools\":[";
      bool first = true;
      for (auto t : client.list()["tools"].get_array()) {
        out += (first ? "" : ",") + string("{\"name\":") +
               quoteText(t["name"].get_string().value()) + ",\"description\":" +
               quoteText(t["description"].get_string().value()) + "}";
        first = false;
      }
      cout << out << "]}\n";
      return 0;
    }
    if (cmd == "call") {
      if (v.size() != 3 || v[2].size() < 2 || v[2].front() != '{' ||
          v[2].back() != '}')
        throw Usage{};
      tool = string(v[1]);
      body = string(v[2].substr(1, v[2].size() - 2));
    } else if (cmd == "info" || cmd == "members") {
      if (v.size() != 2)
        throw Usage{};
      tool = cmd == "info" ? "get_chat_info" : "list_members";
      add("\"chat\":" + quoteText(v[1]));
    } else if (cmd == "photo") {
      if (v.size() != 2 && v.size() != 3)
        throw Usage{};
      tool = "get_photo";
      add("\"chat\":" + quoteText(v[1]));
      if (v.size() == 3) {
        number(v[2]);
        add("\"user_id\":" + quoteText(v[2]));
      }
    } else if (cmd == "download") {
      if (v.size() != 3)
        throw Usage{};
      number(v[2]);
      tool = "download_media";
      add("\"chat\":" + quoteText(v[1]));
      add("\"message_id\":" + quoteText(v[2]));
    } else if (cmd == "sent") {
      tool = "list_sent";
      size_t i = 1;
      if (i < v.size() && !v[i].starts_with("--"))
        add("\"chat\":" + quoteText(v[i++]));
      if (i + 1 < v.size() + 1 && i < v.size()) {
        if (v[i] != "--limit" || i + 2 != v.size())
          throw Usage{};
        add("\"limit\":" + to_string(number(v[i + 1])));
      }
    } else {
      tool = "search";
      size_t i = 1;
      if (i < v.size() && !v[i].starts_with("--"))
        add("\"query\":" + quoteText(v[i++]));
      string chats;
      for (; i < v.size(); ++i) {
        auto flag = v[i];
        auto value = [&]() -> string_view {
          if (i + 1 >= v.size())
            throw Usage{};
          return v[++i];
        };
        if (flag == "--any")
          add("\"match\":\"any\"");
        else if (flag == "--recent")
          add("\"sort\":\"recent\"");
        else if (flag == "--deep")
          add("\"deep\":true");
        else if (flag == "--chat")
          chats += (chats.empty() ? "" : ",") + quoteText(value());
        else if (flag == "--media")
          add("\"media\":" + quoteText(value()));
        else if (flag == "--sender")
          add("\"sender\":" + quoteText(value()));
        else if (flag == "--since")
          add("\"since\":" + quoteText(value()));
        else if (flag == "--until")
          add("\"until\":" + quoteText(value()));
        else if (flag == "--limit")
          add("\"limit\":" + to_string(number(value())));
        else
          throw Usage{};
      }
      if (!chats.empty())
        add("\"chats\":[" + chats + "]");
    }
    Client client(argv[2], service, workerHash);
    cout << printResult(client.callRaw(tool, body)) << '\n';
    return 0;
  }
  if (cmd == "watch") {
    string filter, chats, cursorFile;
    bool once = false;
    auto add = [&](const string &field) {
      filter += (filter.empty() ? "" : ",") + field;
    };
    size_t i = 1;
    if (i < v.size() && !v[i].starts_with("--"))
      add("\"query\":" + quoteText(v[i++]));
    for (; i < v.size(); ++i) {
      auto flag = v[i];
      auto value = [&]() -> string_view {
        if (i + 1 >= v.size())
          throw Usage{};
        return v[++i];
      };
      if (flag == "--any")
        add("\"match\":\"any\"");
      else if (flag == "--outgoing")
        add("\"include_outgoing\":true");
      else if (flag == "--once")
        once = true;
      else if (flag == "--chat")
        chats += (chats.empty() ? "" : ",") + quoteText(value());
      else if (flag == "--media")
        add("\"media\":" + quoteText(value()));
      else if (flag == "--sender")
        add("\"sender\":" + quoteText(value()));
      else if (flag == "--cursor-file")
        cursorFile = string(value());
      else
        throw Usage{};
    }
    if (!chats.empty())
      add("\"chats\":[" + chats + "]");
    string cursor;
    if (!cursorFile.empty()) {
      File f{open(cursorFile.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC)};
      if (f.fd >= 0) {
        cursor = input(f.fd, 4096);
        while (!cursor.empty() && (cursor.back() == '\n' || cursor.back() == ' '))
          cursor.pop_back();
      }
    }
    auto save = [&] {
      if (cursorFile.empty())
        return;
      auto tmp = cursorFile + ".tmp";
      File f{open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW |
                                   O_CLOEXEC,
                  0600)};
      auto line = cursor + "\n";
      check(f.fd >= 0 && write(f.fd, line.data(), line.size()) ==
                             ssize_t(line.size()) &&
            !fsync(f.fd) && !rename(tmp.c_str(), cursorFile.c_str()));
    };
    signal(SIGPIPE, SIG_IGN);
    unsigned failures = 0;
    for (;;) {
      try {
        Client client(argv[2], service, workerHash);
        client.patient();
        for (;;) {
          auto args = filter;
          if (!cursor.empty())
            args += (args.empty() ? "" : ",") + string("\"cursor\":") +
                    quoteText(cursor);
          args += (args.empty() ? "" : ",") + string("\"timeout\":50");
          auto r = client.call("wait_for_messages", args);
          failures = 0;
          for (auto m : r["messages"].get_array())
            cout << simdjson::minify(m) << '\n';
          cout.flush();
          if (!cout)
            return 1;
          cursor = string(r["cursor"].get_string().value());
          save();
          if (once)
            return 0;
        }
      } catch (const Usage &) {
        throw;
      } catch (...) {
        // Worker restart or temporary unavailability: reconnect with the
        // same cursor so nothing is skipped or repeated.
        if (once || ++failures > 720)
          return 1;
        sleep(min(failures, 5u));
      }
    }
  }
  if (cmd == "admin") {
    // Agent-admin tools; each follows the owner's permission for it.
    auto sub = v.size() > 1 ? v[1] : string_view{};
    string tool, body;
    if (sub == "status" && v.size() == 2)
      tool = "admin_status";
    else if (sub == "chats" && v.size() == 2)
      tool = "admin_list_telegram_chats";
    else if (sub == "add" && v.size() == 6) {
      tool = "admin_add_chat";
      body = "\"alias\":" + quoteText(v[2]) +
             ",\"chat_id\":" + quoteText(v[3]) + ",\"topic\":" +
             (v[4] == "0" ? string("0") : to_string(number(v[4]))) +
             ",\"days\":" + to_string(number(v[5]));
    } else if (sub == "remove" && v.size() == 3) {
      tool = "admin_remove_chat";
      body = "\"alias\":" + quoteText(v[2]);
    } else if (sub == "days" && v.size() == 4) {
      tool = "admin_set_days";
      body = "\"alias\":" + quoteText(v[2]) +
             ",\"days\":" + to_string(number(v[3]));
    } else if (sub == "sending" && (v.size() == 4 || v.size() == 5)) {
      tool = "admin_set_sending";
      body = "\"alias\":" + quoteText(v[2]) + ",\"mode\":" + quoteText(v[3]);
      if (v.size() == 5)
        body += ",\"per_hour\":" + to_string(number(v[4]));
    } else if (sub == "request" && v.size() == 3) {
      tool = "admin_get_request";
      body = "\"request_id\":" + quoteText(v[2]);
    } else if (sub == "join" && v.size() == 3) {
      tool = "admin_join_chat";
      body = "\"chat\":" + quoteText(v[2]);
    } else if (sub == "create-group" && v.size() >= 3 && v.size() <= 53) {
      tool = "admin_create_group";
      body = "\"title\":" + quoteText(v[2]);
      if (v.size() > 3) {
        body += ",\"user_ids\":[";
        for (size_t i = 3; i < v.size(); ++i) {
          number(v[i]);
          body += (i > 3 ? "," : "") + quoteText(v[i]);
        }
        body += "]";
      }
    } else
      throw Usage{};
    Client client(argv[2], service, workerHash);
    cout << simdjson::minify(client.call(tool, body)) << '\n';
    return 0;
  }
  if (cmd == "stickers") {
    string tool, body;
    if (v.size() == 2 && v[1] == "sets")
      tool = "list_sticker_sets";
    else if (v.size() == 2 && v[1] == "recent")
      tool = "get_stickers";
    else if (v.size() == 3 && v[1] == "search") {
      tool = "search_stickers";
      // Emoji (non-ASCII first byte) or keywords.
      body = ((unsigned char)v[2][0] >= 0x80 ? "\"emoji\":" : "\"query\":") +
             quoteText(v[2]);
    } else if (v.size() == 2) {
      tool = "get_stickers";
      body = "\"set_id\":" + quoteText(v[1]);
    } else
      throw Usage{};
    Client client(argv[2], service, workerHash);
    cout << simdjson::minify(client.call(tool, body)) << '\n';
    return 0;
  }
  // Actions on an existing message, and stickers: no text or text on stdin.
  if (cmd == "edit" || cmd == "delete" || cmd == "forward" ||
      cmd == "sticker") {
    bool fwd = cmd == "forward";
    if (v.size() < (fwd ? 5u : 4u))
      throw Usage{};
    number(v[2]);
    string args = "\"chat\":" + quoteText(v[1]) +
                  ",\"action_id\":" + quoteText(v[2]);
    size_t pos = 4;
    if (cmd == "sticker")
      args += ",\"sticker\":" + quoteText(v[3]);
    else if (fwd) {
      number(v[4]);
      args += ",\"operation\":\"forward\",\"from_chat\":" + quoteText(v[3]) +
              ",\"target\":" + quoteText(v[4]);
      pos = 5;
    } else {
      number(v[3]);
      args += ",\"operation\":" + quoteText(cmd) +
              ",\"target\":" + quoteText(v[3]);
    }
    string format;
    bool reply = false;
    while (pos < v.size()) {
      if (pos + 1 == v.size() || v[pos + 1].empty())
        throw Usage{};
      auto flag = v[pos], value = v[pos + 1];
      pos += 2;
      if (cmd == "edit" && flag == "--format" && format.empty()) {
        format = value;
        args += ",\"format\":" + quoteText(format);
      } else if (cmd == "sticker" && flag == "--reply-to" && !reply) {
        number(value);
        reply = true;
        args += ",\"target\":" + quoteText(value);
      } else if (cmd == "sticker" && flag == "--schedule")
        args += ",\"schedule_at\":" + quoteText(value);
      else
        throw Usage{};
    }
    if (cmd == "sticker")
      args += string(",\"operation\":") + (reply ? "\"reply\"" : "\"send\"");
    if (cmd == "edit") {
      auto text = input(STDIN_FILENO, 4096);
      if (!tg::validFormat(text, format) || text.empty() ||
          text.contains(char(0)))
        throw Usage{};
      args += ",\"text\":" + quoteText(text);
    }
    Client client(argv[2], service, workerHash);
    cout << simdjson::minify(client.call("propose_action", args)) << '\n';
    return 0;
  }
  bool read = cmd == "history" || cmd == "search-in";
  bool reaction = cmd == "react";
  bool proposal = cmd == "propose";
  size_t pos = cmd == "chats" ? 1 : read ? 2 : 3;
  if (v.size() < pos || (!read && !proposal && !reaction && cmd != "chats" &&
                         cmd != "status" && cmd != "cancel"))
    throw Usage{};
  string args = pos == 1 ? "" : "\"chat\":" + quoteText(v[1]);
  auto chat = args;
  if (pos == 3) {
    number(v[2]);
    args += ",\"action_id\":" + quoteText(v[2]);
  }
  if (reaction) {
    if (v.size() != 4 && v.size() != 5)
      throw Usage{};
    number(v[pos]);
    args += ",\"operation\":\"react\",\"text\":" +
            quoteText(v.size() == 5 ? v[4] : string_view("👍")) +
            ",\"target\":" + quoteText(v[pos++]);
    pos = v.size();
  }
  string file, format;
  bool reply = false, limit = false, cursor = false;
  while (pos < v.size()) {
    if (pos + 1 == v.size() || v[pos + 1].empty())
      throw Usage{};
    auto flag = v[pos], value = v[pos + 1];
    pos += 2;
    if (read && flag == "--limit" && !limit && number(value) <= 100) {
      limit = true;
      args += ",\"limit\":" + string(value);
    } else if (read && flag == "--cursor" && !cursor) {
      cursor = true;
      args += ",\"cursor\":" + quoteText(value);
    } else if (proposal && flag == "--reply-to" && !reply) {
      number(value);
      reply = true;
      args += ",\"target\":" + quoteText(value);
    } else if (proposal && flag == "--format" && format.empty()) {
      format = value;
      args += ",\"format\":" + quoteText(format);
    } else if (proposal &&
               (flag == "--file" || flag == "--photo" || flag == "--video" ||
                flag == "--voice" || flag == "--audio" ||
                flag == "--animation") &&
               file.empty() && !value.empty()) {
      file = value;
      if (flag != "--file")
        args += ",\"media\":" + quoteText(flag.substr(2));
    } else if (proposal && flag == "--schedule") {
      args += ",\"schedule_at\":" + quoteText(value);
    } else
      throw Usage{};
  }
  if (cmd == "search-in" || proposal) {
    auto text = input(STDIN_FILENO, proposal ? 4096 : 256);
    if (!tg::validFormat(text, format) || text.empty() ||
        text.contains(char(0)))
      throw Usage{};
    if (proposal)
      args += ",\"operation\":" + quoteText(reply ? "reply" : "send") +
              ",\"text\":" + quoteText(text);
    else
      args += ",\"query\":" + quoteText(text);
  }
  Client client(argv[2], service, workerHash);
  if (!file.empty())
    args += ",\"file\":" + quoteText(client.stage(chat, file));
  auto result = client.call(cmd == "chats"         ? "list_chats"
                            : cmd == "history"     ? "get_messages"
                            : cmd == "search-in"   ? "search_messages"
                            : proposal || reaction ? "propose_action"
                            : cmd == "status"      ? "get_action"
                                                   : "cancel_action",
                            args);
  cout << simdjson::minify(result) << '\n';
  return 0;
}
} // namespace
int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  try {
    return run(argc, argv);
  } catch (const Usage &) {
    cerr << usage;
    return 2;
  } catch (const Unavailable &) {
    cerr << "Request unavailable or denied\n";
    return 3;
  } catch (...) {
    cerr << "Connection or protocol failure. Check action status before "
            "retrying.\n";
    return 1;
  }
}
