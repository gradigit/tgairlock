#pragma once
#include "agent_jobs.hpp"
#include <mutex>
namespace tg {
// Stickers agents have looked up through the sticker tools. A proposal can
// only name a sticker from here (by its token), so the worker, not the
// agent, supplies the Telegram file reference that is sent.
class StickerCatalog {
public:
  struct Entry {
    std::string remote, emoji, set, format;
    api::int32 file = 0, thumbnail = 0; // TDLib file IDs for previews
    bool thumbnailImage = false;        // the thumbnail is an image
  };

private:
  mutable std::mutex m;
  std::map<std::string, Entry> entries;

public:
  // Loop thread. Returns the token for a sticker, or "" if unusable.
  std::string add(const api::sticker &s) {
    if (!s.sticker_ || !s.sticker_->remote_ ||
        s.sticker_->remote_->id_.empty() ||
        s.sticker_->remote_->unique_id_.empty() ||
        s.sticker_->remote_->id_.size() > 256)
      return {};
    Entry e;
    e.remote = s.sticker_->remote_->id_;
    e.emoji = s.emoji_.substr(0, 64);
    e.set = std::to_string(s.set_id_);
    e.file = s.sticker_->id_;
    auto f = s.format_ ? s.format_->get_id() : 0;
    e.format = f == api::stickerFormatWebp::ID   ? "webp"
               : f == api::stickerFormatWebm::ID ? "webm"
                                                 : "tgs";
    if (s.thumbnail_ && s.thumbnail_->file_) {
      e.thumbnail = s.thumbnail_->file_->id_;
      auto t = s.thumbnail_->format_ ? s.thumbnail_->format_->get_id() : 0;
      e.thumbnailImage = t == api::thumbnailFormatWebp::ID ||
                         t == api::thumbnailFormatJpeg::ID ||
                         t == api::thumbnailFormatPng::ID;
    }
    // Telegram's unique ID is stable across sessions; keep it short and
    // free of characters that need quoting.
    std::string token;
    for (char c : s.sticker_->remote_->unique_id_)
      if (std::isalnum((unsigned char)c) || c == '-' || c == '_')
        token += c;
    if (token.empty() || token.size() > 64)
      return {};
    std::lock_guard g(m);
    if (entries.size() >= 5000 && !entries.contains(token))
      entries.erase(entries.begin());
    entries[token] = e;
    return token;
  }
  std::optional<Entry> findRemote(const std::string &remote) const {
    std::lock_guard g(m);
    for (auto &[token, e] : entries)
      if (e.remote == remote)
        return e;
    return std::nullopt;
  }
  std::optional<Entry> find(const std::string &token) const {
    std::lock_guard g(m);
    auto it = entries.find(token);
    if (it == entries.end())
      return std::nullopt;
    return it->second;
  }
  // Agent JSON for one sticker.
  std::string describe(const api::sticker &s) {
    auto token = add(s);
    if (token.empty())
      return {};
    auto e = *find(token);
    return "{\"sticker\":" + quoteText(token) + ",\"emoji\":" +
           quoteText(e.emoji) + ",\"set_id\":" + quoteText(e.set) +
           ",\"format\":" + quoteText(e.format) + "}";
  }
};
} // namespace tg
namespace tg::jobs {
// Installed sticker sets, recent stickers, one set's stickers, or a search
// by emoji and keywords. Every sticker returned is registered in the
// catalog so a proposal can name it.
class Stickers : public Broker::Job {
public:
  enum class Kind { sets, recent, set, search };

private:
  Kind kind;
  std::int64_t setId;
  std::string emoji, query;
  int limit;
  StickerCatalog &catalog;

public:
  Stickers(Kind k, StickerCatalog &c, std::int64_t set = 0,
           std::string emojis = {}, std::string words = {}, int n = 50)
      : kind(k), setId(set), emoji(std::move(emojis)), query(std::move(words)),
        limit(n), catalog(c) {}
  void start(const Send &send) override {
    switch (kind) {
    case Kind::sets:
      send(0, api::make_object<api::getInstalledStickerSets>(
                  api::make_object<api::stickerTypeRegular>()));
      break;
    case Kind::recent:
      send(0, api::make_object<api::getRecentStickers>(false));
      break;
    case Kind::set:
      send(0, api::make_object<api::getStickerSet>(setId));
      break;
    case Kind::search:
      send(0, api::make_object<api::searchStickers>(
                  api::make_object<api::stickerTypeRegular>(), emoji, query,
                  std::vector<std::string>{"en", "ko"}, 0, limit));
      break;
    }
  }
  bool reply(size_t, const api::Object &o, const Send &) override {
    auto list = [&](const std::vector<api::object_ptr<api::sticker>> &all) {
      std::string out;
      int n = 0;
      for (auto &s : all) {
        if (!s || n >= limit)
          continue;
        auto row = catalog.describe(*s);
        if (row.empty())
          continue;
        out += (out.empty() ? "" : ",") + row;
        ++n;
      }
      return "[" + out + "]";
    };
    switch (o.get_id()) {
    case api::stickerSets::ID: {
      std::string out;
      for (auto &set : static_cast<const api::stickerSets &>(o).sets_)
        if (set)
          out += std::string(out.empty() ? "" : ",") +
                 "{\"set_id\":" + quoteText(std::to_string(set->id_)) +
                 ",\"title\":" + quoteText(set->title_) +
                 ",\"name\":" + quoteText(set->name_) +
                 ",\"count\":" + std::to_string(set->size_) + "}";
      result = "{\"sets\":[" + out + "]}";
      return true;
    }
    case api::stickerSet::ID: {
      auto &set = static_cast<const api::stickerSet &>(o);
      result = "{\"set_id\":" + quoteText(std::to_string(set.id_)) +
               ",\"title\":" + quoteText(set.title_) +
               ",\"stickers\":" + list(set.stickers_) + "}";
      return true;
    }
    case api::stickers::ID:
      result = "{\"stickers\":" +
               list(static_cast<const api::stickers &>(o).stickers_) + "}";
      return true;
    default:
      result = "{\"error\":\"Telegram did not return stickers\"}";
      return true;
    }
  }
};

// A sticker's preview image for an agent (or the owner's review): the
// thumbnail, or the sticker itself when it is a static WEBP.
class StickerImage : public Broker::Job {
  StickerCatalog::Entry entry;
  std::string mime;

public:
  explicit StickerImage(StickerCatalog::Entry e) : entry(std::move(e)) {}
  void start(const Send &send) override {
    api::int32 file = 0;
    if (entry.format == "webp") {
      file = entry.file;
      mime = "image/webp";
    } else if (entry.thumbnail && entry.thumbnailImage) {
      file = entry.thumbnail;
      mime = "image/webp";
    }
    if (!file) {
      result = "{\"error\":\"animated sticker without a still preview\"}";
      send(0, api::make_object<api::getOption>("version"));
      return;
    }
    send(1, api::make_object<api::downloadFile>(file, 1, 0, 0, true));
  }
  bool reply(size_t tag, const api::Object &o, const Send &) override {
    if (tag == 0)
      return true;
    if (o.get_id() != api::file::ID) {
      result = "{\"error\":\"download failed\"}";
      return true;
    }
    auto bytes = readDownload(static_cast<const api::file &>(o), 1 << 20);
    if (!bytes) {
      result = "{\"error\":\"download failed\"}";
      return true;
    }
    // Detect the real image type from its first bytes.
    auto &b = *bytes;
    if (b.size() > 3 && (unsigned char)b[0] == 0xff &&
        (unsigned char)b[1] == 0xd8)
      mime = "image/jpeg";
    else if (b.size() > 8 && b.compare(1, 3, "PNG") == 0)
      mime = "image/png";
    else if (b.size() > 12 && b.compare(0, 4, "RIFF") == 0 &&
             b.compare(8, 4, "WEBP") == 0)
      mime = "image/webp";
    else {
      result = "{\"error\":\"no still preview\"}";
      return true;
    }
    result = "{\"mime\":" + quoteText(mime) + ",\"data\":\"" + base64(b) +
             "\"}";
    return true;
  }
};
} // namespace tg::jobs
