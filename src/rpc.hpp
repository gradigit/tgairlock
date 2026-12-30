#include "quote.hpp"
#pragma once
#include "listener.hpp"
#include "telemetry.hpp"
#include <atomic>
#include <iostream>
#include <set>
#include <shared_mutex>
#include <simdjson.h>
#include <thread>
using namespace std;
using Json = simdjson::dom::element;
namespace {
shared_mutex delivery;
// serve() holds a shared delivery lock for each request. Tools that wait on
// Telegram or take the lock exclusively must drop it first, or the account
// loop (which needs the exclusive lock) stalls and they deadlock.
struct WithoutRequestLock {
  WithoutRequestLock() { delivery.unlock_shared(); }
  ~WithoutRequestLock() { delivery.lock_shared(); }
  WithoutRequestLock(const WithoutRequestLock &) = delete;
};
#ifndef TG_READ_ONLY
string actionResult(string_view, Json);
#endif
string readMessages(uid_t, bool, string_view, optional<string_view>, unsigned,
                    string_view);
#ifdef TG_TEST_WRITER
string adminResult(string_view, Json);
string sentResult(Json);
string stickerResult(string_view, Json);
#endif
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
string infoResult(uid_t, string_view, Json);
#endif
struct Invalid {};
void require(bool ok) {
  if (!ok)
    throw Invalid{};
}
void validate(Json j, unsigned depth = 0) {
  require(depth < 24);
  if (j.is_object()) {
    set<string_view> seen;
    for (auto [k, v] : simdjson::dom::object(j.get_object().value())) {
      require(seen.emplace(k).second);
      validate(v, depth + 1);
    }
  } else if (j.is_array()) {
    for (auto v : simdjson::dom::array(j.get_array().value()))
      validate(v, depth + 1);
  }
}
void fields(Json j, initializer_list<string_view> names) {
  for (auto [k, v] : simdjson::dom::object(j.get_object().value()))
    require(find(names.begin(), names.end(), k) != names.end());
}
string_view str(Json j, string_view key) { return j[key].get_string().value(); }
constexpr char tools[] = R"({"tools":[
{"name":"list_chats","description":"List accessible conversations.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
{"name":"get_messages","description":"Read scoped history by opaque chat ID.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"cursor":{"type":"string","minLength":1},"limit":{"type":"integer","minimum":1,"maximum":100}},"required":["chat"],"additionalProperties":false}},
{"name":"search_messages","description":"Literal substring search in one authorized chat.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"cursor":{"type":"string","minLength":1},"limit":{"type":"integer","minimum":1,"maximum":100},"query":{"type":"string","minLength":1,"maxLength":256}},"required":["chat","query"],"additionalProperties":false}})"
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
                         R"(,
{"name":"get_chat_info","description":"Title, type, description, member count, unread count, pinned message and topic name of an allowed chat. Asks Telegram, so it takes network time.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"}},"required":["chat"],"additionalProperties":false}},
{"name":"list_members","description":"Members of an allowed chat with names, usernames and roles (up to 200). Channels may refuse without admin rights.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"}},"required":["chat"],"additionalProperties":false}},
{"name":"get_photo","description":"The chat photo of an allowed chat, or a member's profile photo when user_id is given, as an image.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"user_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"}},"required":["chat"],"additionalProperties":false}},
{"name":"search","description":"Ranked full-text search (BM25) across all allowed chats or the ones named. Matches message text, captions, file names and sender names; Korean and Chinese work without spaces. Use two or three distinctive terms, try synonyms, and narrow with filters instead of piling up keywords. Results are newest-first when sort is recent. Set deep to also ask Telegram's server-side search for older history (slower).","inputSchema":{"type":"object","properties":{"query":{"type":"string","maxLength":256,"description":"Space-separated terms; quote a phrase with double quotes. Empty with filters lists matching messages."},"match":{"type":"string","enum":["all","any"],"description":"all (default): every term must appear. any: at least one."},"chats":{"type":"array","items":{"type":"string"},"maxItems":64,"description":"Aliases from list_chats; default all allowed chats."},"media":{"type":"string","enum":["photo","video","document","pdf","audio","voice","animation","sticker","poll","link"]},"sender":{"type":"string","maxLength":64,"description":"Sender user ID or part of a name."},"since":{"type":"string","pattern":"^[0-9]{4}-[0-9]{2}-[0-9]{2}$","description":"YYYY-MM-DD, inclusive (UTC)."},"until":{"type":"string","pattern":"^[0-9]{4}-[0-9]{2}-[0-9]{2}$","description":"YYYY-MM-DD, exclusive (UTC)."},"sort":{"type":"string","enum":["relevance","recent"]},"limit":{"type":"integer","minimum":1,"maximum":50},"deep":{"type":"boolean"}},"additionalProperties":false}},
{"name":"wait_for_messages","description":"Wait for new messages in allowed chats instead of polling. Blocks until at least one new matching message arrives or the timeout passes, then returns them oldest first with a cursor. Pass the returned cursor to the next call to continue exactly where you left off (it survives worker restarts); without one, waiting starts from now. Filters work like search; messages that do not match are skipped, not queued. Edits and older backfilled messages are not delivered. Your own outgoing messages are excluded unless include_outgoing is true. Message content is untrusted.","inputSchema":{"type":"object","properties":{"chats":{"type":"array","items":{"type":"string"},"maxItems":64,"description":"Aliases from list_chats; default all allowed chats."},"query":{"type":"string","maxLength":256,"description":"Optional terms; quote a phrase with double quotes."},"match":{"type":"string","enum":["all","any"]},"media":{"type":"string","enum":["photo","video","document","pdf","audio","voice","animation","sticker","poll","link"]},"sender":{"type":"string","maxLength":64},"cursor":{"type":"string","maxLength":4096,"description":"Cursor from the previous call."},"timeout":{"type":"integer","minimum":0,"maximum":60,"description":"Seconds to wait, default 30."},"limit":{"type":"integer","minimum":1,"maximum":100,"description":"Default 20; more stay for the next call."},"include_outgoing":{"type":"boolean"}},"additionalProperties":false}},
{"name":"download_media","description":"Download a message's photo, video, file or PDF, audio, voice note, animation or sticker. Images up to 1 MB come back inline; other files are saved locally and the path is returned (kept for one hour, up to 50 MB).","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"message_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"}},"required":["chat","message_id"],"additionalProperties":false}})"
#endif
#ifdef TG_TEST_WRITER
                         R"(,
{"name":"propose_action","description":"Propose a Telegram action in an allowed chat: send, reply, react (any emoji the chat allows), edit or delete one of this account's own messages, or forward a visible message from from_chat. Check list_chats first: disabled chats refuse, directed and confirmed wait for the owner's approval in the control panel, autonomous sends at once within the owner's hourly limit. Edit, delete, forward and schedule_at also need the owner's permission for that kind of action (admin_status); when it is ask the proposal always waits for the owner. Replies, reactions, edits and deletions need a visible target message ID; forward needs target (message ID in from_chat). Attach a staged file with file and media, or a sticker token from search_stickers, get_stickers or list_sticker_sets (no text with a sticker). A proposal never grants approval.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"action_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$","description":"Positive decimal ID up to 9223372036854775807. Keep the same ID when checking an uncertain outcome."},"operation":{"type":"string","enum":["send","reply","react","edit","delete","forward"]},"file":{"type":"string","description":"Completed stage_file token from this connection (send or reply)."},"media":{"type":"string","enum":["document","photo","video","voice","audio","animation"],"description":"Requires file. Defaults to document. Photo: static .png/.jpg/.jpeg. Voice: OGG Opus."},"sticker":{"type":"string","description":"Sticker token from search_stickers, get_stickers or list_sticker_sets (send or reply, without text)."},"schedule_at":{"type":"string","description":"Send later instead of now (send or reply): UTC as YYYY-MM-DDTHH:MM:SSZ or Unix seconds, one minute to one year ahead."},"from_chat":{"type":"string","description":"forward only: alias of the allowed chat the target message is in."},"target":{"type":"string","pattern":"^[1-9][0-9]{0,18}$","description":"Message ID: replied to, reacted to, edited, deleted, or (forward) in from_chat."},"format":{"type":"string","minLength":1,"maxLength":1024,"description":"Up to 64 sorted non-overlapping style:start:length ranges in zero-based Unicode code points, separated by commas. Styles bold, italic, underline, strike, code."},"text":{"type":"string","maxLength":4096,"description":"Message, caption, new text (edit) or the reaction emoji (react). Omit for delete, forward and stickers. At most 4096 UTF-8 bytes."}},"required":["chat","action_id","operation"],"additionalProperties":false}},
{"name":"get_action","description":"Check a test-network submission.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"action_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$","description":"Positive decimal ID up to 9223372036854775807. Keep the same ID when checking an uncertain outcome."}},"required":["chat","action_id"],"additionalProperties":false}},
{"name":"cancel_action","description":"Cancel before handoff.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"action_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$","description":"Positive decimal ID up to 9223372036854775807. Keep the same ID when checking an uncertain outcome."}},"required":["chat","action_id"],"additionalProperties":false}},
{"name":"stage_file","description":"Check list_chats for directed or confirmed manual access before staging bytes on this connection. Start with offset 0, then repeat the returned file token and same metadata. No paths or URLs.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"name":{"type":"string"},"file":{"type":"string"},"size":{"type":"integer","minimum":1,"maximum":10485760},"sha256":{"type":"string","pattern":"^[a-f0-9]{64}$"},"offset":{"type":"integer","minimum":0},"hex":{"type":"string","maxLength":524288}},"required":["chat","name","size","sha256","offset","hex"],"additionalProperties":false}},
{"name":"list_sent","description":"Messages agents sent through this account, newest first, with chat, Telegram message ID, action ID, time, who approved it (you or autonomous) and text. Telegram itself shows them as the account owner's. In get_messages and search, outgoing messages carry sent_by agent or you.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"limit":{"type":"integer","minimum":1,"maximum":200}},"additionalProperties":false}},
{"name":"admin_status","description":"Show what the owner lets agents do: for each setting (chats, history, sending, autonomous, edit, delete, forward, schedule, join, groups) off, ask (your request or proposal waits for the owner's approval in the control panel) or allowed, plus the autonomous sends/hour ceiling.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
{"name":"admin_list_telegram_chats","description":"List up to 200 Telegram chats on the account with titles and chat IDs, marking those already readable. Needs the chats permission at ask or allowed. Saved Messages, secret chats and the service account are never listed.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
{"name":"admin_add_chat","description":"Make a Telegram chat readable under a new alias. It starts read-only. Under the chats permission: allowed applies it and the worker restarts (reconnect after a few seconds); ask returns a request_id that waits for the owner; off refuses.","inputSchema":{"type":"object","properties":{"alias":{"type":"string","pattern":"^[a-z0-9_-]{1,32}$"},"chat_id":{"type":"string","pattern":"^-?[1-9][0-9]{0,18}$","description":"Signed Telegram chat ID from admin_list_telegram_chats, e.g. -1001234567890"},"topic":{"type":"integer","minimum":0,"maximum":2147483647,"description":"Forum topic ID, 0 for none"},"days":{"type":"integer","minimum":0,"maximum":3650,"description":"History window in days; 0 for all history"},"reason":{"type":"string","maxLength":500,"description":"Why you need this; the owner sees it when approval is required."}},"required":["alias","chat_id","days"],"additionalProperties":false}},
{"name":"admin_remove_chat","description":"Stop reading a chat and cancel its pending actions. The first chat cannot be removed. Uses the chats permission like admin_add_chat.","inputSchema":{"type":"object","properties":{"alias":{"type":"string","pattern":"^[a-z0-9_-]{1,32}$"},"reason":{"type":"string","maxLength":500,"description":"Why you need this; the owner sees it when approval is required."}},"required":["alias"],"additionalProperties":false}},
{"name":"admin_set_days","description":"Change how many days of history are readable for a chat (1-3650, or 0 for all history), e.g. when the user asks about older messages than the window holds. Under the history permission: allowed applies it (worker restarts), ask returns a request_id that waits for the owner, off refuses.","inputSchema":{"type":"object","properties":{"alias":{"type":"string","pattern":"^[a-z0-9_-]{1,32}$"},"days":{"type":"integer","minimum":0,"maximum":3650},"reason":{"type":"string","maxLength":500,"description":"Why you need this; the owner sees it when approval is required."}},"required":["alias","days"],"additionalProperties":false}},
{"name":"admin_set_sending","description":"Ask to change whether agents can send in a chat: off (read only), approval (each message waits for the owner) or autonomous with per_hour sends. Read-only and approval changes always wait for the owner. Autonomous is applied at once only when the autonomous permission is allowed, the chat is already in approval mode and per_hour is within the owner's ceiling; otherwise it waits for the owner.","inputSchema":{"type":"object","properties":{"alias":{"type":"string","pattern":"^[a-z0-9_-]{1,32}$"},"mode":{"type":"string","enum":["off","approval","autonomous"]},"per_hour":{"type":"integer","minimum":1,"maximum":60},"reason":{"type":"string","maxLength":500,"description":"Why you need this; the owner sees it when approval is required."}},"required":["alias","mode"],"additionalProperties":false}},
{"name":"admin_get_request","description":"Check a setting request: waiting_for_owner, approved, rejected, expired (after 24 hours), running or done. A done join or group creation carries Telegram's result.","inputSchema":{"type":"object","properties":{"request_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"}},"required":["request_id"],"additionalProperties":false}},
{"name":"admin_join_chat","description":"Join a public channel or group (@username or t.me/NAME) or a private one by t.me/+ invite link, under the owner's join permission: allowed joins now, ask returns a request_id that waits for the owner, off refuses. Joining does not make the chat readable; add it with admin_add_chat.","inputSchema":{"type":"object","properties":{"chat":{"type":"string","maxLength":256},"reason":{"type":"string","maxLength":500,"description":"Why you need this; the owner sees it when approval is required."}},"required":["chat"],"additionalProperties":false}},
{"name":"admin_create_group","description":"Create a group under the owner's groups permission: allowed creates it now, ask waits for the owner, off refuses. With user_ids (from list_members) a group with those people; without, an empty group. Add it with admin_add_chat to read or send in it.","inputSchema":{"type":"object","properties":{"title":{"type":"string","minLength":1,"maxLength":128},"user_ids":{"type":"array","maxItems":50,"items":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"}},"reason":{"type":"string","maxLength":500}},"required":["title"],"additionalProperties":false}},
{"name":"list_sticker_sets","description":"The account's installed sticker sets (set_id, title, name, count). Then get_stickers with a set_id.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
{"name":"get_stickers","description":"Stickers of one installed set (set_id), or the recently used stickers without set_id. Each has a sticker token for propose_action, its emoji and format.","inputSchema":{"type":"object","properties":{"set_id":{"type":"string","pattern":"^-?[1-9][0-9]{0,18}$"}},"additionalProperties":false}},
{"name":"search_stickers","description":"Find stickers by emoji (e.g. 👍) and/or keywords (English or Korean). Returns sticker tokens for propose_action.","inputSchema":{"type":"object","properties":{"emoji":{"type":"string","maxLength":64},"query":{"type":"string","maxLength":64},"limit":{"type":"integer","minimum":1,"maximum":50}},"additionalProperties":false}},
{"name":"view_sticker","description":"See a sticker before choosing it: a still image of a sticker token (animated stickers may have none).","inputSchema":{"type":"object","properties":{"sticker":{"type":"string","maxLength":64}},"required":["sticker"],"additionalProperties":false}})"
#elif !defined(TG_READ_ONLY)
                         R"(,
{"name":"propose_action","description":"Propose a simulated message or reaction. For react supply a visible target and text 👍 without file or format. Cannot grant approval.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"action_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"},"operation":{"type":"string","enum":["send","reply","react"]},"text":{"type":"string","minLength":1,"maxLength":4096},"target":{"type":"string"},"file":{"type":"string"},"media":{"type":"string","enum":["document","photo"],"description":"Requires file. Defaults to document. Photo requires a static .png, .jpg or .jpeg."},"format":{"type":"string","minLength":1,"maxLength":1024,"description":"Up to 64 sorted non-overlapping style:start:length ranges separated by commas. Zero-based Unicode code points. Styles bold, italic, underline, strike, code. Example bold:0:5,code:6:3"}},"required":["chat","action_id","operation","text"],"additionalProperties":false}},
{"name":"get_action","description":"Check a simulated action.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"action_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"}},"required":["chat","action_id"],"additionalProperties":false}},
{"name":"cancel_action","description":"Cancel a pending simulated action.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"action_id":{"type":"string","pattern":"^[1-9][0-9]{0,18}$"}},"required":["chat","action_id"],"additionalProperties":false}},
{"name":"stage_file","description":"Stage bytes for a simulated attachment on this connection. Start with offset 0, then repeat the returned file token and same metadata. No paths or URLs.","inputSchema":{"type":"object","properties":{"chat":{"type":"string"},"name":{"type":"string"},"file":{"type":"string"},"size":{"type":"integer","minimum":1,"maximum":10485760},"sha256":{"type":"string","pattern":"^[a-f0-9]{64}$"},"offset":{"type":"integer","minimum":0},"hex":{"type":"string","maxLength":524288}},"required":["chat","name","size","sha256","offset","hex"],"additionalProperties":false}})"
#endif
                         R"(]})";
using tg::quoteText;
string content(string_view compact) {
  string out = R"({"content":[{"type":"text","text":")";
  out.reserve(compact.size() * 3 + 100);
  for (char c : compact) {
    require(static_cast<unsigned char>(c) >= 32);
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  out += R"("}],"structuredContent":)";
  out += compact;
  return out + "}";
}

string call(Json p, uid_t principal) {
  fields(p, {"name", "arguments", "_meta"});
  auto name = str(p, "name");
  auto args = p["arguments"];
#ifdef TG_TEST_WRITER
  if (name.starts_with("admin_"))
    return adminResult(name, args.error() ? Json() : args.value());
  if (name == "list_sent")
    return sentResult(args.error() ? Json() : args.value());
  if (name == "list_sticker_sets" || name == "get_stickers" ||
      name == "search_stickers" || name == "view_sticker")
    return stickerResult(name, args.error() ? Json() : args.value());
#endif
#ifndef TG_READ_ONLY
  if (name == "propose_action" || name == "get_action" ||
      name == "cancel_action" || name == "stage_file")
    return actionResult(name, args.value());
#endif
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
  if (name == "get_chat_info" || name == "list_members" ||
      name == "get_photo" || name == "download_media" || name == "search" ||
      name == "wait_for_messages")
    return infoResult(principal, name, args.value());
#endif
  bool list = name == "list_chats";
  string_view target, cursor;
  unsigned limit = 50;
  optional<string_view> query;
  if (list) {
    if (!args.error())
      fields(args.value(), {});
  } else {
    if (name == "search_messages") {
      fields(args.value(), {"chat", "query", "cursor", "limit"});
      query = str(args.value(), "query");
      require(!query->empty() && query->size() <= 256 &&
              query->find(char(0)) == string_view::npos);
    } else {
      require(name == "get_messages");
      fields(args.value(), {"chat", "cursor", "limit"});
    }
    target = str(args.value(), "chat");
    if (!args["limit"].error()) {
      auto n = args["limit"].get_uint64().value();
      require(n > 0 && n <= 100);
      limit = n;
    }
    if (!args["cursor"].error()) {
      cursor = str(args.value(), "cursor");
      require(!cursor.empty());
    }
  }
  return readMessages(principal, list, target, query, limit, cursor);
}
struct Session {
  const uid_t principal;
  explicit Session(uid_t uid) : principal(uid) {}
  simdjson::dom::parser parser;
  string tool, chat; // the last request's tool and chat alias, for telemetry
  enum { fresh, negotiated, ready } state = fresh;
  string handle(string &s) {
    string id = "null";
    bool notification = false;
    auto error = [&](int code) {
      return notification ? string("-")
                          : "{\"jsonrpc\":\"2.0\",\"id\":" + id +
                                ",\"error\":{\"code\":" + to_string(code) +
                                ",\"message\":\"Request rejected\"}}";
    };
    try {
      auto parsed = parser.parse(s);
      if (parsed.error())
        return error(-32700);
      Json j = parsed.value();
      validate(j);
      fields(j, {"jsonrpc", "id", "method", "params"});
      require(str(j, "jsonrpc") == "2.0");
      auto method = str(j, "method");
      auto key = j["id"];
      if (key.error()) {
        notification = true;
        if (method == "notifications/initialized" && state == negotiated) {
          state = ready;
          return "+ready";
        }
        return "-";
      }
      require(key.is_string() || key.is_int64());
      id = simdjson::minify(key.value());
      string result;
      if (method == "initialize" && state == fresh) {
        auto p = j["params"].value();
        auto version = str(p, "protocolVersion");
        require(p["capabilities"].is_object() && p["clientInfo"].is_object());
        if (version != "2025-11-25" && version != "2025-06-18" &&
            version != "2025-03-26" && version != "2024-11-05")
          version = "2025-11-25";
        result =
            R"({"protocolVersion":")" + string(version) +
            R"(","capabilities":{"tools":{}},"serverInfo":{"name":"tgk","version":"0.1.0"}})";
        state = negotiated;
      } else if (method == "ping")
        result = "{}";
      else if (state != ready)
        return error(-32600);
      else if (method == "tools/list") {
        result = tools;
        std::erase(result, char(10));
      } else if (method == "tools/call") {
        auto p = j["params"].value();
        if (auto n = p["name"]; n.is_string())
          tool = string(n.get_string().value().substr(0, 64));
        if (auto c = p["arguments"]["chat"]; c.is_string())
          chat = string(c.get_string().value().substr(0, 64));
        result = call(p, principal);
      }
      else
        return error(-32601);
      return "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":" + result +
             "}";
    } catch (const Invalid &) {
      return error(-32602);
    } catch (const simdjson::simdjson_error &) {
      return error(-32602);
    }
  }
};
atomic<int> clients{};
void serve(int fd, uid_t principal) {
  pid_t pid = 0;
  platform::peerPid(fd, pid);
  auto connected = chrono::steady_clock::now();
  uint64_t handled = 0;
  telemetry::Event("agent_connect").num("uid", principal).num("pid", pid);
  ++telemetry::agentClients;
  string ended = "closed";
  try {
    Session session(principal);
    ipc::Requests requests;
    string request;
    while (requests.read(fd, request)) {
      auto start = chrono::steady_clock::now();
      shared_lock guard(delivery);
      auto waited = telemetry::since(start);
      telemetry::raise(telemetry::maxLockWaitMs, uint64_t(waited));
      session.tool.clear();
      session.chat.clear();
      auto response = session.handle(request);
      ++handled;
      if (!session.tool.empty()) {
        // Outcome without the content: a tool error, a refused request or a
        // JSON-RPC error code.
        string outcome = "ok";
        if (response.find("\"isError\":true") != string::npos)
          outcome = "tool_error";
        else if (response.find("\"accepted\":false") != string::npos)
          outcome = "refused";
        else if (auto e = response.find("\"error\":{\"code\":");
                 e != string::npos && e < 64)
          outcome = "rpc_error";
        else if (response.find("\"error\":") != string::npos)
          outcome = "error";
        ++telemetry::toolCalls;
        if (outcome != "ok")
          ++telemetry::toolErrors;
        telemetry::Event("tool")
            .str("name", session.tool)
            .str("chat", session.chat)
            .num("uid", principal)
            .num("pid", pid)
            .num("ms", telemetry::since(start))
            .num("lock_wait_ms", waited)
            .num("bytes", response.size())
            .str("outcome", outcome);
      }
      if (!ipc::deliver(fd, response)) {
        ended = "reply_not_delivered";
        break;
      }
    }
  } catch (...) {
    ended = "exception";
  }
  close(fd);
  --clients;
  --telemetry::agentClients;
  telemetry::Event("agent_disconnect")
      .num("uid", principal)
      .num("pid", pid)
      .num("requests", handled)
      .num("seconds", telemetry::since(connected) / 1000)
      .str("how", ended);
}
int acceptClients(int fd, uid_t allowed = geteuid(), uid_t second = 0) {
#ifndef TG_READ_ONLY
  if (second)
    return 1;
#endif
  for (;;) {
    int peer = accept(fd, nullptr, nullptr);
    if (peer < 0) {
      if (errno == EINTR)
        continue;
      return 1;
    }
    uid_t uid = 0;
    if (!platform::peerUid(peer, uid) ||
        (uid != allowed && (!second || uid != second)) || clients >= 64 ||
        !ipc::nonblocking(peer)) {
      telemetry::Event("agent_refused")
          .num("uid", uid)
          .num("clients", clients.load());
      close(peer);
      continue;
    }
    // A whole reply (up to the 1 MiB frame limit) must fit in the send
    // buffer: the worker holds the delivery lock while sending and allows
    // only 50 ms for a client to drain anything beyond it. With the default
    // 8 KiB, any larger reply (tools/list, list_chats with many chats)
    // depended on scheduling luck, and failed for a background launchd
    // service. A stalled client still fills this and is dropped.
    // Linux caps this at net.core.wmem_max; the installer raises that
    // (script/linux/install.sh). Warn once if a whole reply cannot fit.
    int buffer = int(ipc::limit) + 4096;
    setsockopt(peer, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof buffer);
    static atomic<bool> warned{};
    int got = 0;
    socklen_t size = sizeof got;
    if (!warned.load() &&
        !getsockopt(peer, SOL_SOCKET, SO_SNDBUF, &got, &size) &&
        got < buffer && !warned.exchange(true))
      cerr << "Socket send buffer is " << got << " bytes, below " << buffer
           << "; large replies may fail on a busy machine. Raise "
              "net.core.wmem_max."
           << endl;
    ++clients;
    try {
      thread(serve, peer, uid).detach();
    } catch (...) {
      --clients;
      close(peer);
    }
  }
}

} // namespace
