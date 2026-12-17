#pragma once
#include "outbox.hpp"
#include "rpc.hpp"
#include "upload.hpp"
#include <charconv>
#include <mutex>
// Shared by the simulator and pilot for connection-scoped uploads.
namespace {
using namespace tg;
// Registration may run concurrently across clients under shared delivery locks.
// Sweeps hold the exclusive delivery lock, including during policy replacement.
mutex uploadLock;
vector<weak_ptr<Upload>> buffers;
shared_ptr<Upload> registerUpload() {
  auto value = make_shared<Upload>();
  lock_guard lock(uploadLock);
  erase_if(buffers, [](auto &b) { return b.expired(); });
  buffers.push_back(value);
  return value;
}
void sweepUploads(Id now, optional<Scope> revoked = {}) {
  lock_guard lock(uploadLock);
  for (auto &weak : buffers)
    if (auto b = weak.lock())
      b->sweep(now, revoked);
}

string stageBytes(Upload &upload, Scope scope, Id now, Json args) {
  fields(args, {"chat", "name", "file", "size", "sha256", "offset", "hex"});
  string_view ref;
  if (!args["file"].error()) {
    ref = str(args, "file");
    require(!ref.empty());
  }
  auto part =
      upload.append(scope, now, ref, str(args, "name"),
                    args["size"].get_uint64().value(), str(args, "sha256"),
                    args["offset"].get_uint64().value(), str(args, "hex"));
  if (!part)
    return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  return content("{\"file\":\"" + part->token +
                 "\",\"offset\":" + to_string(part->offset) +
                 ",\"complete\":" + (part->complete ? "true" : "false") + "}");
}

} // namespace
