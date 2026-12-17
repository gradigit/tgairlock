#pragma once
#include "outbox.hpp"
#include "quote.hpp"
#include "upload.hpp"
#include <charconv>
namespace tg::attachments {
using namespace std;
inline string attachmentFields(const Outbox::Review &r) {
  const auto &a = *r.action;
  if (!a.task.upload)
    return {};
  constexpr const char *kinds[] = {"document", "video", "voice", "audio",
                                   "animation"};
  return ",\"media\":" +
         quoteText(a.task.photo ? "photo" : kinds[size_t(a.task.media) % 5]) +
         ",\"fileName\":" + quoteText(a.file_name) +
         ",\"byteCount\":" + to_string(a.bytes.size()) + ",\"digest\":\"" +
         r.fileHash + "\",\"prefixHex\":\"" +
         hexString(reinterpret_cast<const unsigned char *>(a.bytes.data()),
                   min<size_t>(64, a.bytes.size())) +
         "\"";
}
inline string attachmentPreview(const Outbox::Review &r, string_view line) {
  if (!r.action->task.upload)
    return {};
  auto prefix = "preview " + r.fingerprint + " ";
  if (!line.starts_with(prefix))
    return {};
  line.remove_prefix(prefix.size());
  size_t offset = 0;
  auto parsed = from_chars(line.data(), line.data() + line.size(), offset);
  auto &bytes = r.action->bytes;
  if (parsed.ec != errc{} || parsed.ptr != line.end() || offset >= bytes.size())
    return {};
  auto chunk =
      hexString(reinterpret_cast<const unsigned char *>(bytes.data() + offset),
                min<size_t>(4096, bytes.size() - offset));
  return ",\"preview\":{\"id\":\"" + r.fingerprint +
         "\",\"offset\":" + to_string(offset) + ",\"hex\":\"" + chunk + "\"}";
}
} // namespace tg::attachments
