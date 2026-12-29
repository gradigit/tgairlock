#include "platform.hpp"
#include "dispatch.hpp"
#include "photo_fixture.hpp"
#include <filesystem>
#include <fstream>
using namespace tg;
namespace api = td::td_api;
int main() {
  char dir[] = TG_TMP "/tgairlock-bytes-XXXXXX";
  CHECK(mkdtemp(dir));
  auto test = pdf;
  test.bytes += std::string("\0raw", 4);
  test.text = "👍보고서🎉";
  test.format = "bold:1:3,code:4:1";
  auto hash = fingerprint(test);
  {
    Dispatch d(test, hash, dir);
    CHECK(d.request->get_id() == api::sendMessage::ID);
    auto &m = static_cast<api::sendMessage &>(*d.request);
    CHECK(m.chat_id_ == -3 && !m.options_->allow_paid_broadcast_ &&
          !m.options_->paid_message_star_count_);
    CHECK(static_cast<api::messageTopicForum &>(*m.topic_id_).forum_topic_id_ ==
          4);
    CHECK(static_cast<api::inputMessageReplyToMessage &>(*m.reply_to_)
              .message_id_ == 17);
    auto &doc =
        static_cast<api::inputMessageDocument &>(*m.input_message_content_);
    auto path =
        static_cast<api::inputFileLocal &>(*doc.document_->document_).path_;
    CHECK(std::filesystem::path(path).filename() == test.file_name);
    std::ifstream data(path, std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(data), {}) == test.bytes);
    CHECK(doc.caption_->text_ == test.text);
    auto &entities = doc.caption_->entities_;
    CHECK(entities.size() == 2);
    CHECK(entities[0]->type_->get_id() == api::textEntityTypeBold::ID &&
          entities[0]->offset_ == 2 && entities[0]->length_ == 3);
    CHECK(entities[1]->type_->get_id() == api::textEntityTypeCode::ID &&
          entities[1]->offset_ == 5 && entities[1]->length_ == 2);
  }
  CHECK(std::filesystem::is_empty(dir));
  {
    auto pic = test;
    pic.file_name = "demo.png";
    pic.bytes = photoFixture().bytes;
    auto docHash = fingerprint(pic);
    pic.task.photo = true;
    CHECK(docHash != fingerprint(pic));
    Dispatch d(pic, fingerprint(pic), dir);
    auto &m = static_cast<api::sendMessage &>(*d.request);
    CHECK(m.input_message_content_->get_id() == api::inputMessagePhoto::ID);
    auto &p = static_cast<api::inputMessagePhoto &>(*m.input_message_content_);
    CHECK(p.photo_->width_ == 1 && p.photo_->height_ == 1 &&
          p.caption_->text_ == pic.text && p.caption_->entities_.size() == 2);
    CHECK(!p.has_spoiler_ && !p.self_destruct_type_);
    for (size_t i = 0; i < pic.bytes.size(); i++)
      CHECK(
          !photoSize(pic.file_name, std::string_view(pic.bytes).substr(0, i)));
    CHECK(!photoSize("demo.jpg", pic.bytes));
    for (int i : {8, 16, 19, 33}) {
      auto malformed = pic.bytes;
      malformed[i] = char(255);
      CHECK(!photoSize(pic.file_name, malformed));
    }
  }
  for (int i = 0; i < 5; ++i) {
    auto changed = test;
    if (i == 0)
      changed.bytes.back() = 'x';
    if (i == 1)
      changed.task.target++;
    if (i == 2)
      changed.task.scope.peer++;
    if (i == 3)
      changed.file_name = "../foreign";
    if (i == 4)
      changed.format = "italic:1:3";
    bool rejected = false;
    try {
      Dispatch bad(changed, i == 3 ? fingerprint(changed) : hash, dir);
    } catch (const std::runtime_error &) {
      rejected = true;
    }
    CHECK(rejected);
  }
  // Synthetic JPEG segments exercise the header parser without decoding pixels.
  using namespace std::literals;
  auto jpeg =
      "\xff\xd8\xff\xe0\x00\x02\xff\xc0\x00\x0b\x08\x00\x18\x00\x20\x01\x01\x11\x00\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00\x12\xff\xd9"s;
  auto dims = photoSize("demo.jpg", jpeg);
  CHECK(dims && dims->width == 32 && dims->height == 24);
  for (size_t i = 0; i < jpeg.size(); i++)
    CHECK(!photoSize("demo.jpg", std::string_view(jpeg).substr(0, i)));
  jpeg[7] = char(0xc2);
  CHECK(photoSize("demo.jpeg", jpeg));
  jpeg[8] = char(255);
  CHECK(!photoSize("demo.jpeg", jpeg));
  Dispatch plain(reply, fingerprint(reply), dir);
  auto &m = static_cast<api::sendMessage &>(*plain.request);
  auto &text = static_cast<api::inputMessageText &>(*m.input_message_content_);
  CHECK(!text.clear_draft_ && text.link_preview_options_->is_disabled_);
  Dispatch ack(reaction, fingerprint(reaction), dir);
  CHECK(ack.request->get_id() == api::addMessageReaction::ID);
  CHECK(rmdir(dir) == 0);
  std::cout << "TDLib document, reply, free reaction mapping and byte "
               "integrity passed without network\n";
}
