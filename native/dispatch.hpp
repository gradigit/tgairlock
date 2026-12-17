#pragma once
#include "format.hpp"
#include "outbox.hpp"
#include "photo.hpp"
#include "staging.hpp"
#include "upload.hpp"
#include <climits>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <td/telegram/td_api.h>
#include <unistd.h>

namespace tg {
// Owned by the worker until TDLib has finished consuming the upload.
// Only a worker-selected directory and an immutable approved byte snapshot
// reach this layer. No remote URL, existing file reference or caller path.
class Dispatch {
  StagedFile staged;
  static void require(bool condition) {
    if (!condition)
      throw std::runtime_error("invalid Telegram dispatch");
  }

public:
  td::td_api::object_ptr<td::td_api::Function> request;
  void verifyAttachment(const std::string &root, const Action &a) const {
    if (a.task.upload)
      staged.verify(root, a.bytes);
  }
  Dispatch(const Dispatch &) = delete;
  Dispatch &operator=(const Dispatch &) = delete;

  // `caption`: an edit's target carries a caption rather than text (from
  // the pre-send check), so the edit uses editMessageCaption.
  Dispatch(const Action &a, const std::string &approvedDigest,
           const std::string &privateRoot, bool caption = false) {
    namespace api = td::td_api;
    const auto &t = a.task;
    auto &s = t.scope;
    require(a.bytes.size() <= 10485760 && a.text.size() <= 4096 &&
            a.text.find(char(0)) == std::string::npos && s.account &&
            s.principal && s.revision && s.peer && s.peer <= INT64_MAX &&
            s.topic <= INT32_MAX && t.id && t.target <= INT64_MAX);
    require((s.kind == Kind::group) ||
            (s.kind == Kind::user && !s.topic && s.peer != s.account &&
             s.peer != 777000));
    require(t.upload == !a.bytes.empty() && t.upload == !a.file_name.empty() &&
            (!t.upload || Upload::validName(a.file_name)));
    require(!t.photo || t.upload);
    require(t.media == Media::document || (t.upload && !t.photo));
    require(fingerprint(a) == approvedDigest);
    auto chat = api::int53(s.peer) * (s.kind == Kind::group ? -1 : 1);
    auto formatted = [&] {
      auto body = api::make_object<api::formattedText>();
      body->text_ = a.text;
      require(parseFormat(
          a.text, a.format, [&](auto style, int offset, int length) {
            api::object_ptr<api::TextEntityType> type;
            if (style == "bold")
              type = api::make_object<api::textEntityTypeBold>();
            else if (style == "italic")
              type = api::make_object<api::textEntityTypeItalic>();
            else if (style == "underline")
              type = api::make_object<api::textEntityTypeUnderline>();
            else if (style == "strike")
              type = api::make_object<api::textEntityTypeStrikethrough>();
            else if (style == "code")
              type = api::make_object<api::textEntityTypeCode>();
            else
              require(false);
            body->entities_.push_back(api::make_object<api::textEntity>(
                offset, length, std::move(type)));
          }));
      return body;
    };
    auto plain = [](api::object_ptr<api::formattedText> body) {
      auto preview = api::make_object<api::linkPreviewOptions>();
      preview->is_disabled_ = true;
      return api::make_object<api::inputMessageText>(std::move(body),
                                                     std::move(preview), false);
    };
    switch (t.op) {
    case Op::react:
      require(a.format.empty() && !t.upload && t.target &&
              validReaction(a.text) && a.sticker.empty() && !a.scheduleAt);
      request = api::make_object<api::addMessageReaction>(
          chat, t.target, api::make_object<api::reactionTypeEmoji>(a.text),
          false, false);
      return;
    case Op::edit:
      require(t.target && !t.upload && !a.text.empty() && a.sticker.empty() &&
              !a.scheduleAt);
      if (caption)
        request = api::make_object<api::editMessageCaption>(
            chat, t.target, nullptr, formatted(), false);
      else
        request = api::make_object<api::editMessageText>(
            chat, t.target, nullptr, plain(formatted()));
      return;
    case Op::remove:
      require(t.target && !t.upload && a.text.empty() && a.format.empty() &&
              a.sticker.empty() && !a.scheduleAt);
      request = api::make_object<api::deleteMessages>(
          chat, std::vector<api::int53>{api::int53(t.target)}, true);
      return;
    case Op::forward: {
      auto &f = t.source;
      require(t.target && !t.upload && a.text.empty() && a.format.empty() &&
              a.sticker.empty() && !a.scheduleAt && f.account == s.account &&
              f.peer && f.peer <= INT64_MAX &&
              (f.kind == Kind::group || f.kind == Kind::user));
      auto from = api::int53(f.peer) * (f.kind == Kind::group ? -1 : 1);
      auto forward = api::make_object<api::forwardMessages>();
      forward->chat_id_ = chat;
      if (s.topic)
        forward->topic_id_ = api::make_object<api::messageTopicForum>(s.topic);
      forward->from_chat_id_ = from;
      forward->message_ids_ = {api::int53(t.target)};
      forward->options_ = options(a);
      request = std::move(forward);
      return;
    }
    case Op::send:
    case Op::reply:
      break;
    default:
      require(false);
    }
    require((t.op == Op::reply && t.target) || (t.op == Op::send && !t.target));
    require(!a.text.empty() || t.upload || !a.sticker.empty());
    auto message = api::make_object<api::sendMessage>();
    message->chat_id_ = chat;
    message->options_ = options(a);
    if (s.topic)
      message->topic_id_ = api::make_object<api::messageTopicForum>(s.topic);
    if (t.target)
      message->reply_to_ = api::make_object<api::inputMessageReplyToMessage>(
          t.target, nullptr, 0, "");
    if (!a.sticker.empty()) {
      // Only a sticker the worker looked up: its remote file ID.
      require(!t.upload && a.text.empty() && a.format.empty() &&
              a.sticker.size() <= 256);
      message->input_message_content_ =
          api::make_object<api::inputMessageSticker>(
              api::make_object<api::inputSticker>(
                  api::make_object<api::inputFileRemote>(a.sticker), nullptr,
                  0, 0),
              a.stickerEmoji);
      request = std::move(message);
      return;
    }
    auto body = formatted();
    auto local = [&] {
      staged.writeBytes(privateRoot, a.file_name, a.bytes);
      return api::make_object<api::inputFileLocal>(staged.path);
    };
    if (t.photo) {
      auto dims = photoSize(a.file_name, a.bytes);
      require(dims.has_value());
      auto photo = api::make_object<api::inputPhoto>();
      photo->photo_ = local();
      photo->width_ = dims->width;
      photo->height_ = dims->height;
      message->input_message_content_ =
          api::make_object<api::inputMessagePhoto>(
              std::move(photo), std::move(body), false, nullptr, false);
    } else if (t.upload && t.media == Media::video) {
      auto video = api::make_object<api::inputVideo>();
      video->video_ = local();
      video->supports_streaming_ = true;
      message->input_message_content_ =
          api::make_object<api::inputMessageVideo>(
              std::move(video), std::move(body), false, nullptr, false);
    } else if (t.upload && t.media == Media::voice) {
      auto voice = api::make_object<api::inputVoiceNote>();
      voice->voice_note_ = local();
      message->input_message_content_ =
          api::make_object<api::inputMessageVoiceNote>(
              std::move(voice), std::move(body), nullptr);
    } else if (t.upload && t.media == Media::audio) {
      auto audio = api::make_object<api::inputAudio>();
      audio->audio_ = local();
      message->input_message_content_ =
          api::make_object<api::inputMessageAudio>(std::move(audio),
                                                   std::move(body));
    } else if (t.upload && t.media == Media::animation) {
      auto animation = api::make_object<api::inputAnimation>();
      animation->animation_ = local();
      message->input_message_content_ =
          api::make_object<api::inputMessageAnimation>(
              std::move(animation), std::move(body), false, false);
    } else if (t.upload) {
      auto doc = api::make_object<api::inputDocument>(local(), nullptr, true);
      message->input_message_content_ =
          api::make_object<api::inputMessageDocument>(std::move(doc),
                                                      std::move(body));
    } else
      message->input_message_content_ = plain(std::move(body));
    request = std::move(message);
  }
  // Whether this request reports a new message (send, reply, forward).
  bool createsMessage() const {
    auto id = request->get_id();
    return id == td::td_api::sendMessage::ID ||
           id == td::td_api::forwardMessages::ID;
  }
  void setSendingId(int value) {
    namespace api = td::td_api;
    if (request->get_id() == api::sendMessage::ID)
      static_cast<api::sendMessage &>(*request).options_->sending_id_ = value;
    else if (request->get_id() == api::forwardMessages::ID)
      static_cast<api::forwardMessages &>(*request).options_->sending_id_ =
          value;
  }

private:
  static td::td_api::object_ptr<td::td_api::messageSendOptions>
  options(const Action &a) {
    namespace api = td::td_api;
    auto o = api::make_object<api::messageSendOptions>();
    o->allow_paid_broadcast_ = false;
    o->paid_message_star_count_ = 0;
    if (a.scheduleAt) {
      require(a.scheduleAt <= INT32_MAX);
      o->scheduling_state_ =
          api::make_object<api::messageSchedulingStateSendAtDate>(
              api::int32(a.scheduleAt), 0);
    }
    return o;
  }
};
} // namespace tg
