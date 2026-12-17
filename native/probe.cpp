#include <iostream>
#include <td/telegram/Client.h>
#include <td/telegram/td_api.h>
int main() {
  namespace api = td::td_api;
  auto output = td::ClientManager::execute(
      api::make_object<api::getTextEntities>("See https://example.org"));
  if (!output || output->get_id() != api::textEntities::ID)
    return 1;
  auto &matches = static_cast<api::textEntities &>(*output).entities_;
  if (matches.size() != 1 ||
      matches.front()->type_->get_id() != api::textEntityTypeUrl::ID)
    return 1;
  std::cout << "TDLib native entity extraction passed\n";
}
