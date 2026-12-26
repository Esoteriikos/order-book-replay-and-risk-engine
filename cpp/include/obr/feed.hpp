#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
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
  std::vector<int32_t> ask_px, ask_sz, bid_px, bid_sz;  // size N each; empty levels are 0, 0
};

struct FeedOptions {
  int32_t tick = 100;
  bool skip_bad_lines = false;  // count and skip instead of stopping
  uint32_t reorder = 1024;      // messages held back while waiting for a missing one
  bool resync = false;          // after a gap, reload the book from the orderbook file
};

// What the reader had to deal with. All zero on a clean feed.
struct FeedStats {
  uint64_t bad_lines = 0;
  std::string first_error;
  uint64_t reordered = 0;  // arrived ahead of an earlier message
  uint64_t repeated = 0;   // sequence number already delivered or given up on
  uint64_t strays = 0;     // sequence number far from every other message
  uint64_t gaps = 0;       // runs of missing messages
  uint64_t lost = 0;       // messages in those runs
  uint64_t resyncs = 0;
  uint64_t time_regressions = 0;  // timestamp before the previous message's
};

// Reads lines through one fixed buffer, so memory does not grow with the file.
class LineReader {
 public:
  static constexpr size_t kBuffer = 1 << 20;
  static constexpr size_t kMaxLine = 1 << 16;

  explicit LineReader(const std::string& path);
  ~LineReader();
  LineReader(const LineReader&) = delete;
  LineReader& operator=(const LineReader&) = delete;

  // Next non-empty line without its line ending. A line longer than kMaxLine
  // is returned cut short with too_long() set.
  bool next(const char*& b, const char*& e);
  bool too_long() const { return too_long_; }
  uint64_t line() const { return line_; }
  const std::string& path() const { return path_; }

 private:
  bool fill();
  std::string path_;
  std::FILE* f_;
  std::vector<char> buf_;
  size_t pos_ = 0, end_ = 0;
  bool eof_ = false, too_long_ = false;
  uint64_t line_ = 0;
};

// Message file, one message per line: `time,type,id,size,price,direction` and
// optionally a seventh column with the 0-based sequence number. Without it the
// row number is the sequence number.
class MessageReader {
 public:
  MessageReader(const std::string& path, bool skip_bad_lines, FeedStats& stats);
  bool next(Message& m);  // m.row is the sequence number
  bool sequenced() const { return sequenced_; }

 private:
  LineReader in_;
  bool skip_;
  FeedStats& stats_;
  bool first_ = true, sequenced_ = false;
  uint32_t row_ = 0;
};

// Puts messages back in sequence order using a ring of `capacity` slots. A
// missing message is given up on once two messages have arrived that are
// `capacity` or more ahead of it. One alone may just have a garbled number, and
// believing it would throw away everything up to that number.
class Sequencer {
 public:
  Sequencer(uint32_t capacity, FeedStats& stats);
  void push(const Message& m, std::vector<Message>& out);
  void finish(std::vector<Message>& out);

 private:
  void place(const Message& m);
  void deliver(std::vector<Message>& out);
  void give_up(uint32_t row, std::vector<Message>& out);
  std::vector<Message> ring_;
  std::vector<uint8_t> full_;
  uint32_t mask_;
  uint32_t next_ = 0;
  uint32_t held_ = 0;
  Message far_{};  // one message beyond the ring, waiting for a second
  bool have_far_ = false;
  FeedStats& stats_;
};

// Rows of an orderbook file, in increasing order.
class RowReader {
 public:
  RowReader(const std::string& path, int levels) : in_(path), levels_(levels) {}
  // The given row, or null if the file ends first.
  const BookRow* at(uint32_t row);

 private:
  LineReader in_;
  int levels_;
  int64_t row_ = -1;
  BookRow current_;
};

struct Batch {
  std::vector<Message> messages;
  std::vector<WindowUpdate> window;  // consumed in order through Message::window_n
};

// All events of one instrument in replay order: the feed in sequence, own
// fills merged by time, window updates attached, and gap or resync events
// where messages are missing.
class EventSource {
 public:
  EventSource(const std::string& message_path, const FeedOptions& opt);
  ~EventSource();

  // Replaces the batch with about `max` more events. False at the end.
  bool next(Batch& out, size_t max);

  const FeedStats& stats() const { return stats_; }
  bool strict() const { return !opt_.skip_bad_lines; }
  uint64_t feed_count() const { return feed_count_; }
  uint64_t fill_count() const { return fill_count_; }
  bool has_seed() const { return !seed_.empty(); }
  const std::vector<SeedLevel>& seed() const { return seed_; }
  const Message& seed_message() const { return seed_message_; }

 private:
  struct Files;
  bool read_fill();
  void read_window_row();
  void emit(Message m, Batch& out);

  FeedOptions opt_;
  FeedStats stats_;
  std::unique_ptr<Files> files_;
  Sequencer sequencer_;
  std::vector<SeedLevel> seed_;
  Message seed_message_{};
  std::vector<Message> ready_;
  Message fill_{};
  bool have_fill_ = false, done_ = false;
  uint32_t window_row_ = 0;  // row of window_, 0 when the file has ended
  WindowUpdate window_{};
  int64_t last_ts_ = INT64_MIN;
  uint32_t last_row_ = 0;
  uint64_t feed_count_ = 0, fill_count_ = 0;
};

// "X_message_10.csv" -> "X_orderbook_10.csv"; "" if the name has no "_message_".
std::string sibling_path(const std::string& message_path, const std::string& kind);
std::string instrument_name(const std::string& message_path);

// Parse "34200.123456789" into ns after midnight.
int64_t parse_time_ns(const char* b, const char* e);

// levels <= 0 takes the level count from the row itself.
BookRow parse_book_row(const char* b, const char* e, int levels, uint64_t line);

}  // namespace obr
