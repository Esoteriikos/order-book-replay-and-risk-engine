#include "obr/lobster.hpp"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace obr {

namespace {

struct Fields {
  static constexpr int kMax = 256;
  const char* b[kMax];
  const char* e[kMax];
  int n = 0;
};

inline void split(const char* b, const char* e, Fields& f) {
  f.n = 0;
  const char* s = b;
  while (s <= e && f.n < Fields::kMax) {
    const char* c = static_cast<const char*>(memchr(s, ',', static_cast<size_t>(e - s)));
    if (!c) c = e;
    f.b[f.n] = s;
    f.e[f.n] = c;
    ++f.n;
    s = c + 1;
    if (c == e) break;
  }
}

template <class T>
inline T to_int(const char* b, const char* e, const char* what, size_t line) {
  while (b < e && (*b == ' ' || *b == '\t')) ++b;
  while (e > b && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\t')) --e;
  T v{};
  auto [p, ec] = std::from_chars(b, e, v);
  if (ec != std::errc{} || p != e) {
    // LOBSTER writes floats like "1.0" in some exports; accept an integer part.
    const char* dot = static_cast<const char*>(memchr(b, '.', static_cast<size_t>(e - b)));
    if (dot) {
      auto [p2, ec2] = std::from_chars(b, dot, v);
      if (ec2 == std::errc{} && p2 == dot) return v;
    }
    throw std::runtime_error(std::string("bad ") + what + " on line " + std::to_string(line) + ": '" +
                             std::string(b, e) + "'");
  }
  return v;
}

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::string s(static_cast<size_t>(in.tellg()), '\0');
  in.seekg(0);
  in.read(s.data(), static_cast<std::streamsize>(s.size()));
  return s;
}

template <class F>
void for_each_line(const std::string& text, F&& fn) {
  const char* b = text.data();
  const char* end = b + text.size();
  size_t line = 0;
  while (b < end) {
    const char* nl = static_cast<const char*>(memchr(b, '\n', static_cast<size_t>(end - b)));
    if (!nl) nl = end;
    const char* e = nl;
    while (e > b && (e[-1] == '\r' || e[-1] == ' ')) --e;
    ++line;
    if (e > b) fn(b, e, line);
    b = nl + 1;
  }
}

bool is_header(const char* b, const char* e) {
  // A data row starts with a number; anything else on line 1 is a header.
  while (b < e && *b == ' ') ++b;
  return b < e && *b != '-' && (*b < '0' || *b > '9');
}

}  // namespace

int64_t parse_time_ns(const char* b, const char* e) {
  while (b < e && *b == ' ') ++b;
  const char* dot = static_cast<const char*>(memchr(b, '.', static_cast<size_t>(e - b)));
  const char* ie = dot ? dot : e;
  int64_t secs = 0;
  auto [p, ec] = std::from_chars(b, ie, secs);
  if (ec != std::errc{} || p != ie) throw std::runtime_error("bad time '" + std::string(b, e) + "'");
  int64_t frac = 0;
  if (dot) {
    int digits = 0;
    for (const char* q = dot + 1; q < e && digits < 9; ++q, ++digits) {
      if (*q < '0' || *q > '9') throw std::runtime_error("bad time '" + std::string(b, e) + "'");
      frac = frac * 10 + (*q - '0');
    }
    for (; digits < 9; ++digits) frac *= 10;
  }
  return secs * 1000000000LL + frac;
}

std::string sibling_path(const std::string& message_path, const std::string& kind) {
  auto pos = message_path.rfind("_message_");
  if (pos == std::string::npos) return "";
  return message_path.substr(0, pos) + "_" + kind + "_" + message_path.substr(pos + 9);
}

std::string instrument_name(const std::string& message_path) {
  std::string base = std::filesystem::path(message_path).filename().string();
  auto us = base.find('_');
  return us == std::string::npos ? base : base.substr(0, us);
}

std::vector<Message> load_messages(const std::string& path) {
  std::string text = read_file(path);
  std::vector<Message> out;
  out.reserve(text.size() / 40 + 1);
  Fields f;
  for_each_line(text, [&](const char* b, const char* e, size_t line) {
    split(b, e, f);
    if (line == 1 && is_header(b, e)) return;
    if (f.n < 6) throw std::runtime_error("expected 6 columns on line " + std::to_string(line) + " of " + path);
    Message m{};
    m.ts_ns = parse_time_ns(f.b[0], f.e[0]);
    m.type = static_cast<uint8_t>(to_int<int>(f.b[1], f.e[1], "type", line));
    m.order_id = to_int<uint64_t>(f.b[2], f.e[2], "order id", line);
    m.size = to_int<int32_t>(f.b[3], f.e[3], "size", line);
    // Cancels, deletes and executions may leave price and direction empty.
    const bool id_only = f.b[4] == f.e[4] && m.type >= kCancel && m.type <= kExecute;
    if (!id_only) {
      m.price = to_int<int32_t>(f.b[4], f.e[4], "price", line);
      m.side = static_cast<int8_t>(to_int<int>(f.b[5], f.e[5], "direction", line));
      if (m.type <= kExecute && m.side != 1 && m.side != -1)
        throw std::runtime_error("bad direction on line " + std::to_string(line) + " of " + path);
    }
    if (m.type <= kExecute && m.size < 0)
      throw std::runtime_error("negative size on line " + std::to_string(line) + " of " + path);
    out.push_back(m);
  });
  return out;
}

std::vector<Message> load_fills(const std::string& path) {
  std::string text = read_file(path);
  std::vector<Message> out;
  Fields f;
  for_each_line(text, [&](const char* b, const char* e, size_t line) {
    split(b, e, f);
    if (line == 1 && is_header(b, e)) return;
    if (f.n < 4) throw std::runtime_error("expected 4 columns on line " + std::to_string(line) + " of " + path);
    Message m{};
    m.ts_ns = parse_time_ns(f.b[0], f.e[0]);
    m.type = kOwnFill;
    m.size = to_int<int32_t>(f.b[1], f.e[1], "size", line);
    m.price = to_int<int32_t>(f.b[2], f.e[2], "price", line);
    m.side = static_cast<int8_t>(to_int<int>(f.b[3], f.e[3], "direction", line));
    out.push_back(m);
  });
  return out;
}

std::vector<BookRow> parse_orderbook(const std::string& text, int levels) {
  std::vector<BookRow> rows;
  rows.reserve(text.size() / 120 + 1);
  Fields f;
  for_each_line(text, [&](const char* b, const char* e, size_t line) {
    split(b, e, f);
    if (line == 1 && is_header(b, e)) return;
    if (levels <= 0) levels = f.n / 4;
    if (f.n < 4 * levels)
      throw std::runtime_error("expected " + std::to_string(4 * levels) + " columns on line " + std::to_string(line));
    BookRow r;
    r.ask_px.resize(static_cast<size_t>(levels));
    r.ask_sz.resize(static_cast<size_t>(levels));
    r.bid_px.resize(static_cast<size_t>(levels));
    r.bid_sz.resize(static_cast<size_t>(levels));
    for (int i = 0; i < levels; ++i) {
      int64_t ap = to_int<int64_t>(f.b[4 * i], f.e[4 * i], "ask price", line);
      int64_t as = to_int<int64_t>(f.b[4 * i + 1], f.e[4 * i + 1], "ask size", line);
      int64_t bp = to_int<int64_t>(f.b[4 * i + 2], f.e[4 * i + 2], "bid price", line);
      int64_t bs = to_int<int64_t>(f.b[4 * i + 3], f.e[4 * i + 3], "bid size", line);
      // LOBSTER marks an empty level with price +-9999999999 and size 0.
      bool ae = as <= 0 || ap <= 0 || ap > 2000000000LL;
      bool be = bs <= 0 || bp <= 0 || bp > 2000000000LL;
      r.ask_px[static_cast<size_t>(i)] = ae ? 0 : static_cast<int32_t>(ap);
      r.ask_sz[static_cast<size_t>(i)] = ae ? 0 : static_cast<int32_t>(as);
      r.bid_px[static_cast<size_t>(i)] = be ? 0 : static_cast<int32_t>(bp);
      r.bid_sz[static_cast<size_t>(i)] = be ? 0 : static_cast<int32_t>(bs);
    }
    rows.push_back(std::move(r));
  });
  return rows;
}

std::vector<WindowUpdate> load_window(const std::string& path, std::vector<Message>& feed) {
  std::string text = read_file(path);
  std::vector<WindowUpdate> out;
  Fields f;
  uint64_t prev = 0;
  for_each_line(text, [&](const char* b, const char* e, size_t line) {
    split(b, e, f);
    if (line == 1 && is_header(b, e)) return;
    if (f.n < 4) throw std::runtime_error("expected 4 columns on line " + std::to_string(line) + " of " + path);
    const uint64_t row = to_int<uint64_t>(f.b[0], f.e[0], "row", line);
    if (row == 0 || row >= feed.size() || row < prev || feed[row].window_n == UINT16_MAX)
      throw std::runtime_error("bad row on line " + std::to_string(line) + " of " + path);
    prev = row;
    ++feed[row].window_n;
    out.push_back({to_int<int32_t>(f.b[2], f.e[2], "price", line), to_int<int32_t>(f.b[3], f.e[3], "size", line),
                   static_cast<int8_t>(to_int<int>(f.b[1], f.e[1], "side", line))});
  });
  return out;
}

std::vector<BookRow> load_orderbook(const std::string& path, int levels) {
  return parse_orderbook(read_file(path), levels);
}

std::vector<SeedLevel> seed_from_row(const BookRow& row) {
  std::vector<SeedLevel> out;
  for (size_t i = 0; i < row.ask_px.size(); ++i) {
    if (row.ask_sz[i] > 0) out.push_back({-1, row.ask_px[i], row.ask_sz[i]});
    if (row.bid_sz[i] > 0) out.push_back({1, row.bid_px[i], row.bid_sz[i]});
  }
  return out;
}

std::vector<Message> merge_by_time(const std::vector<Message>& feed, const std::vector<Message>& fills) {
  std::vector<Message> out;
  out.reserve(feed.size() + fills.size());
  size_t i = 0, j = 0;
  while (i < feed.size() || j < fills.size()) {
    if (j >= fills.size() || (i < feed.size() && feed[i].ts_ns <= fills[j].ts_ns))
      out.push_back(feed[i++]);
    else
      out.push_back(fills[j++]);
  }
  return out;
}

InstrumentInput load_instrument(const std::string& message_path, int32_t tick) {
  InstrumentInput in;
  in.name = instrument_name(message_path);
  in.message_path = message_path;
  in.tick = tick;
  std::vector<Message> feed = load_messages(message_path);
  in.feed_count = feed.size();
  for (const Message& m : feed) in.id_only |= m.side == 0 && m.type <= kExecute;

  std::string ob = sibling_path(message_path, "orderbook");
  if (!ob.empty() && std::filesystem::exists(ob)) {
    in.orderbook_path = ob;
    // Only the first row is needed for the seed; read the whole file lazily
    // elsewhere when verifying.
    std::ifstream f(ob);
    std::string line;
    while (std::getline(f, line)) {
      if (line.empty()) continue;
      if (is_header(line.data(), line.data() + line.size())) continue;
      break;
    }
    if (!line.empty()) {
      auto rows = parse_orderbook(line + "\n", 0);
      if (!rows.empty()) in.seed = seed_from_row(rows[0]);
    }
  }

  std::string fp = sibling_path(message_path, "fills");
  std::vector<Message> fills;
  if (!fp.empty() && std::filesystem::exists(fp)) {
    in.fills_path = fp;
    fills = load_fills(fp);
  }
  in.fill_count = fills.size();
  std::string wp = sibling_path(message_path, "window");
  if (!wp.empty() && std::filesystem::exists(wp)) in.window = load_window(wp, feed);
  // Row 0 is the book after message 0, so message 0 is already in the seed.
  if (!in.seed.empty() && !feed.empty()) {
    in.first_seq = 1;
    in.seed_message = feed.front();
    feed.erase(feed.begin());
  }
  in.messages = merge_by_time(feed, fills);

  int32_t best_bid = 0, best_ask = 0;
  for (const auto& s : in.seed) {
    if (s.side > 0 && s.price > best_bid) best_bid = s.price;
    if (s.side < 0 && (best_ask == 0 || s.price < best_ask)) best_ask = s.price;
  }
  if (best_bid && best_ask)
    in.seed_mid = static_cast<int32_t>((static_cast<int64_t>(best_bid) + best_ask) / 2);
  else
    for (const auto& m : feed)
      if (m.type == kAdd) {
        in.seed_mid = m.price;
        break;
      }
  return in;
}

}  // namespace obr
