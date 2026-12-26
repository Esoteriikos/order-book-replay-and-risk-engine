#include "obr/lobster.hpp"

#include <filesystem>

namespace obr {

std::vector<Message> load_messages(const std::string& path) {
  FeedStats stats;
  MessageReader in(path, false, stats);
  std::vector<Message> out;
  Message m;
  while (in.next(m)) out.push_back(m);
  return out;
}

InstrumentInput load_instrument(const std::string& message_path, const FeedOptions& opt, size_t batch) {
  InstrumentInput in;
  in.name = instrument_name(message_path);
  in.message_path = message_path;
  in.tick = opt.tick;
  const std::string ob = sibling_path(message_path, "orderbook");
  if (!ob.empty() && std::filesystem::exists(ob)) in.orderbook_path = ob;

  auto source = std::make_shared<EventSource>(message_path, opt);
  Batch b;
  if (batch == 0) b.messages.reserve(std::filesystem::file_size(message_path) / 40);
  source->next(b, batch == 0 ? SIZE_MAX : batch);
  in.messages = std::move(b.messages);
  in.window = std::move(b.window);
  in.seed = source->seed();
  in.seed_message = source->seed_message();
  in.first_seq = source->has_seed() ? 1 : 0;
  in.feed = source->stats();
  for (const Message& m : in.messages) in.id_only |= m.side == 0 && m.type <= kExecute;

  int32_t best_bid = 0, best_ask = 0;
  for (const SeedLevel& s : in.seed) {
    if (s.side > 0 && s.price > best_bid) best_bid = s.price;
    if (s.side < 0 && (best_ask == 0 || s.price < best_ask)) best_ask = s.price;
  }
  if (best_bid && best_ask) {
    in.seed_mid = static_cast<int32_t>((static_cast<int64_t>(best_bid) + best_ask) / 2);
  } else if (best_bid || best_ask) {
    in.seed_mid = best_bid + best_ask;
  } else {
    for (const Message& m : in.messages)
      if (m.type == kAdd) {
        in.seed_mid = m.price;
        break;
      }
  }
  if (batch != 0) in.source = std::move(source);
  return in;
}

}  // namespace obr
