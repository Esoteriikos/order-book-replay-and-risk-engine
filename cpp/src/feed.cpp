#include "obr/feed.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <stdexcept>

namespace obr {

namespace {

struct Fields {
  static constexpr int kMax = 256;
  const char* b[kMax];
  const char* e[kMax];
  int n = 0;
};

void split(const char* b, const char* e, Fields& f) {
  f.n = 0;
  while (f.n < Fields::kMax) {
    const char* c = static_cast<const char*>(memchr(b, ',', static_cast<size_t>(e - b)));
    f.b[f.n] = b;
    f.e[f.n++] = c ? c : e;
    if (!c) return;
    b = c + 1;
  }
}

std::string quoted(const char* b, const char* e) {
  std::string s = "'";
  for (; b < e && s.size() < 40; ++b) s += *b >= 32 && *b < 127 ? *b : '?';
  return s + "'";
}

[[noreturn]] void bad(const std::string& what, uint64_t line, const std::string& path) {
  throw std::runtime_error(what + " on line " + std::to_string(line) + " of " + path);
}

template <class T>
T to_int(const char* b, const char* e, const char* what) {
  while (b < e && *b == ' ') ++b;
  while (e > b && e[-1] == ' ') --e;
  T v{};
  auto [p, ec] = std::from_chars(b, e, v);
  if (ec != std::errc{} || p != e) throw std::runtime_error(std::string("bad ") + what + " " + quoted(b, e));
  return v;
}

bool is_header(const char* b, const char* e) {
  // A data row starts with a number; anything else on line 1 is a header.
  while (b < e && *b == ' ') ++b;
  return b < e && *b != '-' && (*b < '0' || *b > '9');
}

void need(const Fields& f, int n) {
  if (f.n < n) throw std::runtime_error("expected " + std::to_string(n) + " columns");
}

Message parse_message(const Fields& f) {
  need(f, 6);
  Message m{};
  m.ts_ns = parse_time_ns(f.b[0], f.e[0]);
  const int type = to_int<int>(f.b[1], f.e[1], "type");
  if (type < kAdd || type > kHalt) throw std::runtime_error("unknown type " + std::to_string(type));
  m.type = static_cast<uint8_t>(type);
  m.order_id = to_int<uint64_t>(f.b[2], f.e[2], "order id");
  m.size = to_int<int32_t>(f.b[3], f.e[3], "size");
  // Cancels, deletes and executions may leave price and direction empty.
  if (!(f.b[4] == f.e[4] && type >= kCancel && type <= kExecute)) {
    m.price = to_int<int32_t>(f.b[4], f.e[4], "price");
    const int side = to_int<int>(f.b[5], f.e[5], "direction");
    if (type <= kExecute && side != 1 && side != -1) throw std::runtime_error("bad direction " + std::to_string(side));
    m.side = static_cast<int8_t>(side > 0 ? 1 : side < 0 ? -1 : 0);
  }
  if (type <= kExecute && m.size < 0) throw std::runtime_error("negative size");
  return m;
}

}  // namespace

int64_t parse_time_ns(const char* b, const char* e) {
  const char* dot = static_cast<const char*>(memchr(b, '.', static_cast<size_t>(e - b)));
  const int64_t secs = to_int<int64_t>(b, dot ? dot : e, "time");
  if (secs < 0 || secs > 1'000'000'000) throw std::runtime_error("bad time " + quoted(b, e));
  int64_t frac = 0;
  int digits = 0;
  if (dot) {
    for (const char* q = dot + 1; q < e; ++q) {
      if (*q < '0' || *q > '9') throw std::runtime_error("bad time " + quoted(b, e));
      if (digits < 9) frac = frac * 10 + (*q - '0'), ++digits;
    }
  }
  for (; digits < 9; ++digits) frac *= 10;
  return secs * 1'000'000'000 + frac;
}

std::string sibling_path(const std::string& message_path, const std::string& kind) {
  const auto pos = message_path.rfind("_message_");
  if (pos == std::string::npos) return "";
  return message_path.substr(0, pos) + "_" + kind + "_" + message_path.substr(pos + 9);
}

std::string instrument_name(const std::string& message_path) {
  const std::string base = std::filesystem::path(message_path).filename().string();
  return base.substr(0, base.find('_'));
}

BookRow parse_book_row(const char* b, const char* e, int levels, uint64_t line) {
  Fields f;
  split(b, e, f);
  if (levels <= 0) levels = f.n / 4;
  if (levels <= 0 || f.n < 4 * levels)
    throw std::runtime_error("expected " + std::to_string(4 * std::max(levels, 1)) + " columns on line " +
                             std::to_string(line) + " of the orderbook file");
  BookRow r;
  for (auto* v : {&r.ask_px, &r.ask_sz, &r.bid_px, &r.bid_sz}) v->assign(static_cast<size_t>(levels), 0);
  for (int i = 0; i < levels; ++i) {
    int64_t v[4];
    for (int k = 0; k < 4; ++k) v[k] = to_int<int64_t>(f.b[4 * i + k], f.e[4 * i + k], "orderbook value");
    // LOBSTER marks an empty level with price +-9999999999 and size 0.
    auto real = [](int64_t px, int64_t sz) { return sz > 0 && sz <= INT32_MAX && px > 0 && px <= 2'000'000'000; };
    const auto at = static_cast<size_t>(i);
    if (real(v[0], v[1])) r.ask_px[at] = static_cast<int32_t>(v[0]), r.ask_sz[at] = static_cast<int32_t>(v[1]);
    if (real(v[2], v[3])) r.bid_px[at] = static_cast<int32_t>(v[2]), r.bid_sz[at] = static_cast<int32_t>(v[3]);
  }
  return r;
}

LineReader::LineReader(const std::string& path) : path_(path), f_(std::fopen(path.c_str(), "rb")), buf_(kBuffer) {
  if (!f_) throw std::runtime_error("cannot open " + path);
  std::setvbuf(f_, nullptr, _IONBF, 0);
}

LineReader::~LineReader() { std::fclose(f_); }

bool LineReader::fill() {
  if (eof_) return false;
  std::memmove(buf_.data(), buf_.data() + pos_, end_ - pos_);
  end_ -= pos_;
  pos_ = 0;
  const size_t n = std::fread(buf_.data() + end_, 1, buf_.size() - end_, f_);
  end_ += n;
  eof_ = n == 0;
  return n > 0;
}

bool LineReader::next(const char*& b, const char*& e) {
  while (true) {
    too_long_ = false;
    const char* nl = nullptr;
    size_t from = 0;
    while (true) {
      nl = static_cast<const char*>(memchr(buf_.data() + pos_ + from, '\n', end_ - pos_ - from));
      if (nl || end_ - pos_ > kMaxLine) break;
      from = end_ - pos_;
      if (!fill()) break;
    }
    const size_t have = end_ - pos_;
    if (!nl && have == 0) return false;
    size_t len = nl ? static_cast<size_t>(nl - (buf_.data() + pos_)) : have;
    b = buf_.data() + pos_;
    ++line_;
    if (len > kMaxLine) {
      // Drop the rest of the line without keeping it.
      too_long_ = true;
      pos_ += len + (nl ? 1 : 0);
      while (!nl) {
        if (pos_ == end_ && !fill()) break;
        nl = static_cast<const char*>(memchr(buf_.data() + pos_, '\n', end_ - pos_));
        pos_ = nl ? static_cast<size_t>(nl - buf_.data()) + 1 : end_;
      }
      b = e = buf_.data();
      return true;
    }
    pos_ += len + (nl ? 1 : 0);
    e = b + len;
    while (e > b && (e[-1] == '\r' || e[-1] == ' ')) --e;
    if (e > b) return true;
  }
}

MessageReader::MessageReader(const std::string& path, bool skip_bad_lines, FeedStats& stats)
    : in_(path), skip_(skip_bad_lines), stats_(stats) {}

bool MessageReader::next(Message& m) {
  const char *b, *e;
  Fields f;
  while (in_.next(b, e)) {
    try {
      if (in_.too_long()) throw std::runtime_error("line is too long");
      if (in_.line() == 1 && is_header(b, e)) continue;
      split(b, e, f);
      m = parse_message(f);
      if (first_) sequenced_ = f.n >= 7;  // decided by the first sound line
      first_ = false;
      if (sequenced_) {
        need(f, 7);
        m.row = to_int<uint32_t>(f.b[6], f.e[6], "sequence number");
      } else {
        m.row = row_++;
      }
      return true;
    } catch (const std::runtime_error& err) {
      const std::string text = std::string(err.what()) + " on line " + std::to_string(in_.line()) + " of " + in_.path();
      if (!skip_) throw std::runtime_error(text);
      if (stats_.bad_lines++ == 0) stats_.first_error = text;
      ++row_;  // the line held a message, so later rows keep their numbers
    }
  }
  return false;
}

Sequencer::Sequencer(uint32_t capacity, FeedStats& stats)
    : ring_(std::bit_ceil(std::clamp(capacity, 1U, 1U << 20))),
      full_(ring_.size(), 0),
      mask_(static_cast<uint32_t>(ring_.size()) - 1),
      stats_(stats) {}

void Sequencer::deliver(std::vector<Message>& out) {
  while (full_[next_ & mask_]) {
    full_[next_ & mask_] = 0;
    out.push_back(ring_[next_ & mask_]);
    ++next_;
    --held_;
  }
}

// Give up on the whole run of missing messages at next_: up to the first one
// held, or up to `row` if none is.
void Sequencer::give_up(uint32_t row, std::vector<Message>& out) {
  uint32_t to = row;
  if (held_ > 0) {
    to = next_;
    while (!full_[to & mask_]) ++to;
  }
  Message gap{};
  gap.type = kGap;
  gap.row = to - 1;  // last missing message
  out.push_back(gap);
  ++stats_.gaps;
  stats_.lost += to - next_;
  next_ = to;
  deliver(out);
}

void Sequencer::place(const Message& m) {
  if (m.row < next_ || full_[m.row & mask_]) {
    ++stats_.repeated;
    return;
  }
  if (m.row != next_) ++stats_.reordered;
  ring_[m.row & mask_] = m;
  full_[m.row & mask_] = 1;
  ++held_;
}

void Sequencer::push(const Message& m, std::vector<Message>& out) {
  if (m.row == next_ && held_ == 0 && !have_far_) {  // the usual case
    out.push_back(m);
    ++next_;
    return;
  }
  if (m.row > next_ && m.row - next_ > mask_) {
    if (!have_far_) {
      far_ = m;
      have_far_ = true;
      return;
    }
    const auto [lo, hi] = std::minmax(m.row, far_.row);
    if (hi - lo > mask_) {  // they do not support each other: keep the newer
      ++stats_.strays;
      far_ = m;
      return;
    }
    have_far_ = false;
    while (hi > next_ && hi - next_ > mask_) give_up(lo, out);
    place(far_);
    place(m);
  } else {
    place(m);
  }
  deliver(out);
  if (have_far_ && far_.row - next_ <= mask_) {  // back in reach
    have_far_ = false;
    place(far_);
    deliver(out);
  }
}

void Sequencer::finish(std::vector<Message>& out) {
  if (have_far_) {
    // No second message will come to confirm it, so go by distance.
    if ((far_.row - next_) / 2 <= mask_) {
      while (far_.row > next_ && far_.row - next_ > mask_) give_up(far_.row, out);
      place(far_);
      deliver(out);
    } else {
      ++stats_.strays;
    }
    have_far_ = false;
  }
  while (held_ > 0) give_up(0, out);
}

const BookRow* RowReader::at(uint32_t row) {
  const char *b, *e;
  while (row_ < static_cast<int64_t>(row)) {
    if (!in_.next(b, e)) return nullptr;
    if (in_.line() == 1 && is_header(b, e)) continue;
    if (++row_ == static_cast<int64_t>(row)) current_ = parse_book_row(b, e, levels_, in_.line());
  }
  return row_ == static_cast<int64_t>(row) ? &current_ : nullptr;
}

struct EventSource::Files {
  Files(const std::string& path, const FeedOptions& opt, FeedStats& stats) : messages(path, opt.skip_bad_lines, stats) {
    auto open = [&](const char* kind) -> std::unique_ptr<LineReader> {
      const std::string p = sibling_path(path, kind);
      if (p.empty() || !std::filesystem::exists(p)) return nullptr;
      return std::make_unique<LineReader>(p);
    };
    fills = open("fills");
    window = open("window");
    const std::string p = sibling_path(path, "orderbook");
    if (!p.empty() && std::filesystem::exists(p)) rows = std::make_unique<RowReader>(p, 0);
  }
  MessageReader messages;
  std::unique_ptr<LineReader> fills, window;
  std::unique_ptr<RowReader> rows;
};

EventSource::EventSource(const std::string& message_path, const FeedOptions& opt)
    : opt_(opt), files_(std::make_unique<Files>(message_path, opt, stats_)), sequencer_(opt.reorder, stats_) {
  if (files_->rows) {
    if (const BookRow* r = files_->rows->at(0)) {
      for (size_t i = 0; i < r->ask_px.size(); ++i) {
        if (r->ask_sz[i] > 0) seed_.push_back({-1, r->ask_px[i], r->ask_sz[i]});
        if (r->bid_sz[i] > 0) seed_.push_back({1, r->bid_px[i], r->bid_sz[i]});
      }
    }
  }
  if (opt.resync && !files_->rows) throw std::runtime_error("resync needs the orderbook file next to " + message_path);
  read_fill();
  read_window_row();
}

EventSource::~EventSource() = default;

bool EventSource::read_fill() {
  have_fill_ = false;
  const char *b, *e;
  while (files_->fills && files_->fills->next(b, e)) {
    LineReader& in = *files_->fills;
    if (in.line() == 1 && is_header(b, e)) continue;
    Fields f;
    split(b, e, f);
    try {
      need(f, 4);
      fill_ = Message{};
      fill_.type = kOwnFill;
      fill_.ts_ns = parse_time_ns(f.b[0], f.e[0]);
      fill_.size = to_int<int32_t>(f.b[1], f.e[1], "size");
      fill_.price = to_int<int32_t>(f.b[2], f.e[2], "price");
      const int side = to_int<int>(f.b[3], f.e[3], "direction");
      if (side != 1 && side != -1) throw std::runtime_error("bad direction " + std::to_string(side));
      fill_.side = static_cast<int8_t>(side);
    } catch (const std::runtime_error& err) {
      bad(err.what(), in.line(), in.path());  // our own trades: never skipped
    }
    return have_fill_ = true;
  }
  return false;
}

void EventSource::read_window_row() {
  const uint32_t before = window_row_;
  window_row_ = 0;
  const char *b, *e;
  while (files_->window && files_->window->next(b, e)) {
    LineReader& in = *files_->window;
    if (in.line() == 1 && is_header(b, e)) continue;
    Fields f;
    split(b, e, f);
    try {
      need(f, 4);
      window_row_ = to_int<uint32_t>(f.b[0], f.e[0], "row");
      window_ = {to_int<int32_t>(f.b[2], f.e[2], "price"), to_int<int32_t>(f.b[3], f.e[3], "size"),
                 static_cast<int8_t>(to_int<int>(f.b[1], f.e[1], "side") > 0 ? 1 : -1)};
      if (window_row_ == 0 || window_row_ < before) throw std::runtime_error("rows out of order");
    } catch (const std::runtime_error& err) {
      bad(err.what(), in.line(), in.path());
    }
    return;
  }
}

// Attach window updates to a feed message, or snapshot levels to a gap.
void EventSource::emit(Message m, Batch& out) {
  last_row_ = m.row;
  if (m.type == kGap) {
    m.ts_ns = last_ts_ == INT64_MIN ? 0 : last_ts_;
    while (window_row_ != 0 && window_row_ <= m.row) read_window_row();
    if (opt_.resync) {
      if (const BookRow* r = files_->rows->at(m.row)) {
        m.type = kResync;
        ++stats_.resyncs;
        for (size_t i = 0; i < r->ask_px.size(); ++i) {
          if (r->ask_sz[i] > 0) out.window.push_back({r->ask_px[i], r->ask_sz[i], -1}), ++m.window_n;
          if (r->bid_sz[i] > 0) out.window.push_back({r->bid_px[i], r->bid_sz[i], 1}), ++m.window_n;
        }
      }
    }
    out.messages.push_back(m);
    return;
  }
  if (m.ts_ns < last_ts_) ++stats_.time_regressions;
  last_ts_ = m.ts_ns;
  while (window_row_ != 0 && window_row_ < m.row) read_window_row();
  while (window_row_ == m.row && window_row_ != 0) {
    if (m.window_n == UINT16_MAX) throw std::runtime_error("too many window updates for one message");
    ++m.window_n;
    out.window.push_back(window_);
    read_window_row();
  }
  out.messages.push_back(m);
}

bool EventSource::next(Batch& out, size_t max) {
  out.messages.clear();
  out.window.clear();
  while (out.messages.size() < max && !done_) {
    ready_.clear();
    Message m;
    if (files_->messages.next(m)) {
      ++feed_count_;
      sequencer_.push(m, ready_);
    } else {
      done_ = true;
      sequencer_.finish(ready_);
      if (window_row_ > last_row_ && stats_.lost == 0 && stats_.bad_lines == 0)
        throw std::runtime_error("the window file goes past the end of the feed; run `obr prepare` again");
    }
    for (const Message& r : ready_) {
      // Row 0 of the orderbook file is the book after message 0, so with a
      // seed that message has already been applied.
      if (r.row == 0 && has_seed()) {
        if (r.type != kGap) seed_message_ = r;
        last_ts_ = std::max(last_ts_, r.ts_ns);
        continue;
      }
      while (have_fill_ && r.type != kGap && fill_.ts_ns < r.ts_ns) {
        ++fill_count_;
        out.messages.push_back(fill_);
        read_fill();
      }
      emit(r, out);
    }
    if (done_)
      while (have_fill_) {
        ++fill_count_;
        out.messages.push_back(fill_);
        read_fill();
      }
  }
  return !out.messages.empty();
}

}  // namespace obr
