#include "fixtures.hpp"
#include "projection.hpp"
using namespace tg;
int main() {
  api::chat c;
  c.id_ = -3;
  c.type_ = api::make_object<api::chatTypeSupergroup>();
  Projection feed(rules, 1, c);
  api::updateNewMessage event;
  event.message_ = api::make_object<api::message>();
  auto &m = *event.message_;
  m.id_ = 17;
  m.date_ = History::unixSeconds();
  m.chat_id_ = c.id_;
  m.can_be_saved_ = true;
  m.topic_id_ = api::make_object<api::messageTopicForum>(4);
  auto text = api::make_object<api::messageText>();
  text->text_ = api::make_object<api::formattedText>();
  text->text_->text_ = "test BTC";
  m.content_ = std::move(text);
  feed.apply(event, 1);
  CHECK(feed.read(support, "BTC")->contains("test"));
  // Forwards are readable but never name their origin.
  m.forward_info_ = api::make_object<api::messageForwardInfo>();
  feed.apply(event, 2);
  CHECK(feed.read(support)->contains("\"forwarded\":true"));
  m.forward_info_ = nullptr;
  m.topic_id_ = api::make_object<api::messageTopicForum>(5);
  feed.apply(event, 3);
  CHECK(!feed.read(support)->contains("test"));
  m.topic_id_ = api::make_object<api::messageTopicForum>(4);
  m.auto_delete_in_ = 100;
  feed.apply(event, 4);
  CHECK(!feed.read(support)->contains("test"));
  m.auto_delete_in_ = 0;
  feed.apply(event, 5);
  CHECK(feed.read(support)->contains("test"));
  api::updateDeleteMessages del;
  del.chat_id_ = c.id_;
  del.message_ids_ = {17};
  feed.apply(del, 6);
  feed.apply(event, 5);
  CHECK(!feed.read(support)->contains("test"));
  api::updateChatHasProtectedContent protect;
  protect.chat_id_ = c.id_;
  protect.has_protected_content_ = true;
  feed.apply(protect, 7);
  CHECK(!feed.read(support));
  // Sender names, dates, replies, quotes and captions reach agents; a reply
  // into another chat keeps its text but drops the foreign reference.
  {
    Names names;
    names.users[42] = "Jamie Lee";
    api::chat g;
    g.id_ = -3;
    g.type_ = api::make_object<api::chatTypeSupergroup>();
    Projection rich(rules, 1, g, 86400, &names);
    api::updateNewMessage e2;
    e2.message_ = api::make_object<api::message>();
    auto &r = *e2.message_;
    r.id_ = 30;
    r.date_ = History::unixSeconds();
    r.chat_id_ = g.id_;
    r.can_be_saved_ = true;
    r.topic_id_ = api::make_object<api::messageTopicForum>(4);
    r.sender_id_ = api::make_object<api::messageSenderUser>(42);
    auto quote = api::make_object<api::textQuote>();
    quote->text_ = api::make_object<api::formattedText>();
    quote->text_->text_ = "quoted bit";
    {
      auto reply = api::make_object<api::messageReplyToMessage>();
      reply->chat_id_ = g.id_;
      reply->message_id_ = 29;
      reply->quote_ = std::move(quote);
      r.reply_to_ = std::move(reply);
    }
    auto photo = api::make_object<api::messagePhoto>();
    photo->caption_ = api::make_object<api::formattedText>();
    photo->caption_->text_ = "chart caption";
    r.content_ = std::move(photo);
    rich.apply(e2, 1);
    auto page = *rich.read(support);
    CHECK(
        page.contains("\"sender\":\"Jamie Lee\"") &&
        page.contains("\"sender_id\":\"42\"") && page.contains("\"date\":\"") &&
        page.contains("\"reply_to\":\"29\"") &&
        page.contains("\"quote\":\"quoted bit\"") &&
        page.contains("\"media\":\"photo\"") && page.contains("chart caption"));
    r.id_ = 31;
    {
      auto reply = api::make_object<api::messageReplyToMessage>();
      reply->chat_id_ = -999;
      reply->message_id_ = 5;
      r.reply_to_ = std::move(reply);
    }
    rich.apply(e2, 2);
    page = *rich.read(support);
    CHECK(!page.contains("\"reply_to\":\"5\"") && !page.contains("-999"));
    // A completed own send enters history with its final ID.
    {
      api::updateMessageSendSucceeded done;
      done.message_ = api::make_object<api::message>();
      auto &own = *done.message_;
      own.id_ = 40;
      own.date_ = History::unixSeconds();
      own.chat_id_ = g.id_;
      own.can_be_saved_ = true;
      own.is_outgoing_ = true;
      own.topic_id_ = api::make_object<api::messageTopicForum>(4);
      auto t = api::make_object<api::messageText>();
      t->text_ = api::make_object<api::formattedText>();
      t->text_->text_ = "agent hello";
      own.content_ = std::move(t);
      done.old_message_id_ = 39;
      names.agent = [](api::int53, api::int53 id) { return id == 40; };
      rich.apply(done, 3);
      auto mine = *rich.read(support);
      CHECK(mine.contains("agent hello") &&
            mine.contains("\"outgoing\":true") &&
            mine.contains("\"sent_by\":\"agent\""));
    }
    r.id_ = 32;
    r.reply_to_ = nullptr;
    {
      auto poll = api::make_object<api::poll>();
      poll->question_ = api::make_object<api::formattedText>();
      poll->question_->text_ = "Lunch?";
      auto yes = api::make_object<api::pollOption>();
      yes->text_ = api::make_object<api::formattedText>();
      yes->text_->text_ = "Yes";
      yes->voter_count_ = 3;
      poll->options_.push_back(std::move(yes));
      poll->total_voter_count_ = 3;
      auto content = api::make_object<api::messagePoll>();
      content->poll_ = std::move(poll);
      r.content_ = std::move(content);
    }
    r.interaction_info_ = api::make_object<api::messageInteractionInfo>();
    r.interaction_info_->reactions_ = api::make_object<api::messageReactions>();
    {
      auto like = api::make_object<api::messageReaction>();
      like->type_ = api::make_object<api::reactionTypeEmoji>("👍");
      like->total_count_ = 2;
      r.interaction_info_->reactions_->reactions_.push_back(std::move(like));
    }
    rich.apply(e2, 4);
    page = *rich.read(support);
    CHECK(page.contains("Lunch?") && page.contains("\"media\":\"poll\"") &&
          page.contains("{\"text\":\"Yes\",\"votes\":3}") &&
          page.contains("{\"emoji\":\"👍\",\"count\":2}"));
    // Stickers carry their emoji; formatting arrives as entities.
    r.id_ = 33;
    r.interaction_info_ = nullptr;
    {
      auto st = api::make_object<api::sticker>();
      st->emoji_ = "😂";
      st->set_id_ = 77;
      r.content_ = api::make_object<api::messageSticker>();
      static_cast<api::messageSticker &>(*r.content_).sticker_ = std::move(st);
    }
    rich.apply(e2, 5);
    CHECK(rich.read(support)->contains(
        "\"sticker\":{\"emoji\":\"😂\",\"set_id\":\"77\"}"));
    r.id_ = 34;
    {
      auto t = api::make_object<api::messageText>();
      t->text_ = api::make_object<api::formattedText>();
      t->text_->text_ = "bold link";
      auto b = api::make_object<api::textEntity>(
          0, 4, api::make_object<api::textEntityTypeBold>());
      auto l = api::make_object<api::textEntity>(
          5, 4, api::make_object<api::textEntityTypeTextUrl>("https://x.test"));
      t->text_->entities_.push_back(std::move(b));
      t->text_->entities_.push_back(std::move(l));
      r.content_ = std::move(t);
    }
    rich.apply(e2, 6);
    CHECK(rich.read(support)->contains(
        "{\"type\":\"link\",\"offset\":5,\"length\":4,\"target\":\"https://"
        "x.test\"}"));
    // Unsupported content such as a call stays out.
    r.id_ = 35;
    r.content_ = api::make_object<api::messageCall>();
    rich.apply(e2, 7);
    CHECK(!rich.read(support)->contains("\"id\":\"35\""));
  }
  Projection other(rules, 2, c);
  CHECK(!other.read(support));
  c.type_ = api::make_object<api::chatTypeSecret>();
  Projection secret(rules, 1, c);
  CHECK(!secret.read(support));
  std::cout << "Native TDLib update projection passed\n";
}
