#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "obr/message.hpp"

namespace obr {

struct SeedLevel {
  int8_t side;
  int32_t price;
  int32_t size;
};

// One row of a LOBSTER orderbook file: top-N levels after a message.
struct BookRow {
  std::vector<int32_t> ask_px, ask_sz, bid_px, bid_sz;  // size N each; empty levels skipped (size 0)
};

// Everything the replay needs for one instrument.
struct InstrumentInput {
  std::string name;                // e.g. AMZN
  std::string message_path;
  std::string orderbook_path;      // may be empty
  std::string fills_path;          // may be empty
  std::vector<Message> messages;   // feed and own fills merged by time, without the seed message
  Message seed_message{};          // message 0, already in the seed, when first_seq is 1
  bool id_only = false;            // some cancels or executions give only the order id
  std::vector<SeedLevel> seed;     // orderbook row 0, if any
  std::vector<WindowUpdate> window;  // consumed in order through Message::window_n
  int32_t tick = 100;
  int32_t seed_mid = 0;            // mid of row 0, or of the first message
  uint64_t first_seq = 0;          // sequence number of messages[0]: 1 when seeded, else 0
  uint64_t feed_count = 0;
  uint64_t fill_count = 0;
};

// "X_message_10.csv" -> "X_orderbook_10.csv" / "X_fills_10.csv"; "" if the
// name does not contain "_message_".
std::string sibling_path(const std::string& message_path, const std::string& kind);
std::string instrument_name(const std::string& message_path);

// Parse "34200.123456789" into ns after midnight.
int64_t parse_time_ns(const char* b, const char* e);

std::vector<Message> load_messages(const std::string& path);
std::vector<Message> load_fills(const std::string& path);
// levels <= 0 infers the level count from the first row.
std::vector<BookRow> parse_orderbook(const std::string& text, int levels);
// Rows of `row,side,price,size`, sorted by row. Sets window_n on feed[row] and
// returns the updates in order.
std::vector<WindowUpdate> load_window(const std::string& path, std::vector<Message>& feed);
std::vector<BookRow> load_orderbook(const std::string& path, int levels);
std::vector<SeedLevel> seed_from_row(const BookRow& row);

// Load an instrument from its message file, with orderbook and fills if the
// sibling files exist. Throws std::runtime_error on a parse failure.
InstrumentInput load_instrument(const std::string& message_path, int32_t tick);

// Stable merge: feed first at equal timestamps.
std::vector<Message> merge_by_time(const std::vector<Message>& feed, const std::vector<Message>& fills);

}  // namespace obr
