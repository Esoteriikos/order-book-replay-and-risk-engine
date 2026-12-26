#pragma once
#include <memory>
#include <string>
#include <vector>

#include "obr/feed.hpp"
#include "obr/message.hpp"

namespace obr {

// Everything the replay needs for one instrument.
struct InstrumentInput {
  std::string name;  // e.g. AMZN
  std::string message_path;
  std::string orderbook_path;           // empty if there is none
  std::vector<Message> messages;        // all events, or the first batch when source is set
  std::vector<WindowUpdate> window;     // consumed in order through Message::window_n
  std::shared_ptr<EventSource> source;  // more events, when streaming
  Message seed_message{};               // message 0, already in the seed, when first_seq is 1
  bool id_only = false;                 // some cancels or executions give only the order id
  std::vector<SeedLevel> seed;          // orderbook row 0, if any
  int32_t tick = 100;
  int32_t seed_mid = 0;    // mid of row 0, or the first add
  uint64_t first_seq = 0;  // event number of messages[0]: 1 when seeded, else 0
  FeedStats feed;          // complete once every event has been read
};

// Load an instrument from its message file, with orderbook, window and fills
// files if they sit next to it. Throws std::runtime_error if a file is bad.
// batch = 0 reads everything; otherwise only the first batch is read and
// `source` supplies the rest, so memory does not grow with the feed.
InstrumentInput load_instrument(const std::string& message_path, const FeedOptions& opt, size_t batch = 0);

// Just the messages, without the files around them.
std::vector<Message> load_messages(const std::string& path);

}  // namespace obr
