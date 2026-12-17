#pragma once
#include <span>
#include "frames.hpp"
#include <osea/vocabulary.hpp>

namespace osea {
namespace {
// Definite CBOR only. Borrow pool strings while the frame buffer lives.
// Charge repeated references as expanded strings before allocating a copy.
struct PublicCursor : Cursor {
  std::vector<std::string_view> pool;
  uint64_t remaining;
  PublicCursor(const Bytes &bytes, uint64_t limit)
      : Cursor{bytes}, remaining(limit) {}
  void spend(uint64_t size) {
    require(size <= remaining && budget, "expanded metadata limit");
    remaining -= size;
    --budget;
  }
  uint32_t number() {
    auto [kind, n] = header();
    require(kind == 0 && n <= UINT32_MAX, "unsigned integer required");
    return n;
  }
  std::string_view text() {
    auto [kind, n] = header();
    require(kind == 3 && n <= b.size() - pos, "bad text");
    auto start = pos;
    pos += n;
    return {reinterpret_cast<const char *>(b.data() + start), size_t(n)};
  }
  std::string copy(std::string_view s) {
    spend(s.size());
    return std::string(s);
  }
  std::string local() {
    auto i = number();
    require(i < pool.size(), "bad local string reference");
    return copy(pool[i]);
  }
  bool take(uint8_t byte) {
    if (pos == b.size() || b[pos] != byte)
      return false;
    ++pos;
    return true;
  }
  template <auto &entries, class Id = decltype(entries[0].id)>
  std::string symbol(const auto &table, Id *code = nullptr) {
    if (take(0x82)) {
      require(!number(), "invalid literal escape");
      auto name = local();
      if (code)
        *code = vocabulary::lookup<entries>(name);
      return name;
    }
    auto i = number();
    require(i && i < table.size() && !table[i].empty(),
            "unknown vocabulary code");
    if (code)
      *code = static_cast<Id>(i);
    return copy(table[i]);
  }
  std::string coded(std::string_view domain) {
    auto [kind, n] = header();
    if (kind == 1) {
      require(n < pool.size(), "invalid literal value");
      return copy(pool[n]);
    }
    require(kind == 0 && n <= UINT32_MAX, "invalid value code");
    auto s = vocabulary::valueSpelling(domain, unsigned(n));
    require(!s.empty(), "unknown value code");
    return copy(s);
  }
  std::string objectId() {
    auto [kind, n] = header();
    require(kind == 0 && n % 4 < 3, "invalid OSM identity");
    spend(21);
    return "nwr"[n % 4] + std::to_string(n / 4);
  }
  std::string identity() {
    if (!take(0x82)) return copy(text());
    auto id = objectId();
    auto suffix = local();
    require(suffix.starts_with('/'), "missing identity suffix");
    return id + suffix;
  }
  Json provenance() {
    auto fields = array();
    if (!fields) return Json::array();
    require(fields == 4, "bad origin tuple");
    auto revision = number(), input = number();
    Json time = take(0xf6) ? Json(nullptr) : Json(number());
    Json members = Json::array();
    for (auto n = pairs(); n; --n) {
      spend(3 * sizeof(Json));
      auto id = objectId();
      members.push_back(Json::array({std::move(id), coded("@member")}));
    }
    return Json::array({revision, input, time, std::move(members)});
  }
  // Only arbitrary attribute values and revision tuples need a JSON value.
  Json value(unsigned depth = 3) {
    require(depth < 32 && pos < b.size(), "invalid value");
    spend(sizeof(Json));
    const auto tag = b[pos];
    if (tag < 0x40) {
      auto [kind, n] = header();
      if (!kind)
        return n;
      require(n <= INT64_MAX, "integer overflow");
      return -1 - int64_t(n);
    }
    if ((tag >> 5) == 3)
      return copy(text());
    if ((tag >> 5) == 4) {
      auto n = array();
      require(n <= budget && n <= remaining / sizeof(Json), "array limit");
      Json a = Json::array();
      a.get_ref<Json::array_t &>().reserve(n);
      while (n--)
        a.push_back(value(depth + 1));
      return a;
    }
    if ((tag >> 5) == 5) {
      auto n = header().second;
      require(n <= budget, "map limit");
      auto m = Json::object();
      while (n--) {
        auto k = copy(text());
        require(m.emplace(std::move(k), value(depth + 1)).second,
                "duplicate field");
      }
      return m;
    }
    if (take(0xf4))
      return false;
    if (take(0xf5))
      return true;
    if (take(0xf6))
      return nullptr;
    require(tag == 0xfa || tag == 0xfb, "invalid typed value");
    auto n = header().second;
    return tag == 0xfa ? double(std::bit_cast<float>(uint32_t(n)))
                       : std::bit_cast<double>(n);
  }
  uint64_t pairs() {
    auto n = array();
    require(!(n % 2) && n <= budget, "invalid key/value pairs");
    return n / 2;
  }
  std::span<const uint8_t> binary() {
    auto [kind, n] = header(true);
    require(kind == 2 && n <= b.size() - pos, "invalid byte string");
    auto bytes = std::span(b).subspan(pos, n);
    pos += n;
    return bytes;
  }
  void start(unsigned fields, size_t rows) {
    require(array() == fields && number() == 5, "unsupported public frame");
    auto count = array();
    require(count <= budget, "excessive string pool");
    spend(count * sizeof(std::string_view));
    pool.reserve(count);
    while (count--)
      pool.push_back(text());
    require(array() == rows, "row count mismatch");
  }
  void tags(Feature &f) {
    for (auto n = pairs(); n; --n) {
      auto key = symbol<vocabulary::sourceNames>(vocabulary::sourceById);
      auto val = coded(key);
      require(f.source.emplace(std::move(key), std::move(val)).second,
              "duplicate source key");
    }
  }
};

// A run can reuse only earlier literal E7 points in this frame. Copies
// cannot recursively reference other copies or grow beyond the path count.
struct Coordinates {
  std::vector<Point> literals;
  size_t left = 4000000;
  std::stop_token stop;
  static uint64_t var(std::span<const uint8_t> &s) {
    uint64_t value = 0;
    for (unsigned shift = 0; shift <= 28; shift += 7) {
      require(!s.empty(), "short path integer");
      unsigned byte = s.front();
      s = s.subspan(1);
      value |= uint64_t(byte & 127) << shift;
      if (!(byte & 128)) {
        require(!shift || byte, "noncanonical path integer");
        return value;
      }
    }
    throw std::runtime_error("oversized path integer");
  }
  static int64_t delta(uint64_t n) {
    return n & 1 ? -1 - int64_t(n >> 1) : int64_t(n >> 1);
  }
  std::vector<Path> paths(PublicCursor &c, bool edges) {
    auto s = c.binary();
    auto count = var(s);
    require(count <= c.budget && count <= s.size(), "path count");
    c.budget -= count;
    std::vector<Path> paths;
    bool exterior = false;
    while (count--) {
      poll(stop);
      auto tag = var(s);
      auto kind = Path::Kind(tag & 3);
      size_t n = tag >> 2;
      require(n <= left && (!edges || kind == Path::line) &&
                  (kind != Path::hole || exterior) &&
                  (kind == Path::point  ? n == 1
                   : kind == Path::line ? n >= 2
                                        : n >= 4),
              "invalid path");
      left -= n;
      exterior = kind >= Path::exterior;
      auto &path = paths.emplace_back(Path{kind, {}});
      auto &points = path.points;
      Point last{};
      while (points.size() < n) {
        if ((points.size() & 4095) == 0)
          poll(stop);
        auto cmd = var(s);
        if (!(cmd & 1)) {
          auto x = last.lonE7 + delta(cmd >> 1);
          last = point(x, last.latE7 + delta(var(s)));
          literals.push_back(last);
          points.push_back(last);
        } else {
          size_t index = cmd >> 1;
          auto code = var(s);
          size_t run = code >> 1;
          bool reverse = code & 1;
          require(index < literals.size() && run >= 2 &&
                      run <= n - points.size() &&
                      run <= (reverse ? index + 1 : literals.size() - index),
                  "bad point run");
          for (size_t i = 0; i < run; ++i) {
            if ((i & 4095) == 0)
              poll(stop);
            points.push_back(literals[reverse ? index - i : index + i]);
          }
          last = points.back();
        }
      }
      require(!exterior || points.front() == points.back(), "open ring");
    }
    require(s.empty(), "trailing path bytes");
    return paths;
  }
};

void applyApproach(std::span<const uint8_t> mask, std::vector<Feature> &rows,
                   bool apply, std::stop_token stop) {
  if (mask.empty())
    return;
  size_t index = 0;
  for (auto &f : rows)
    for (auto paths : {&f.geometry, &f.realEdges})
      for (auto &path : *paths) {
        size_t n = 0;
        auto &v = path.points;
        for (size_t i = 0; i < v.size(); ++i, ++index) {
          if ((i & 4095) == 0)
            poll(stop);
          require(index / 8 < mask.size(), "short shoreline mask");
          bool keep = mask[index / 8] & (1u << (index % 8));
          require(keep || (i && i + 1 < v.size()),
                  "missing shoreline endpoint");
          if (keep) {
            if (apply)
              v[n] = v[i];
            ++n;
          }
        }
        const size_t minimum = path.kind == Path::point ? 1 :
                               path.kind == Path::line ? 2 : 4;
        require(n >= minimum, "collapsed shoreline");
        if (apply)
          v.resize(n);
      }
  require(mask.size() == (index + 7) / 8 &&
              (!(index % 8) || !(mask.back() >> (index % 8))),
          "invalid shoreline mask");
}

uint64_t decodePublic(const Bytes &bytes, std::vector<Feature> &features,
                      unsigned kind, unsigned scale, std::stop_token cancel,
                      Limits limits, bool approach = false) {
  using namespace vocabulary;
  PublicCursor c(bytes, limits.metadataBytes);
  c.start(4, features.size());
  Coordinates coordinates{{}, 4000000, cancel};
  for (auto &f : features) {
    poll(cancel);
    require(c.array() == 9, "bad public row");
    f.id = c.identity();
    f.type = c.symbol<classNames>(classById, &f.classCode);
    f.attributes = Json::object();
    if (kind)
      f.attributes["scaleMinimum"] = scale;
    for (auto n = c.pairs(); n; --n) {
      auto key = c.symbol<attributeNames>(attributeById);
      require(f.attributes.emplace(std::move(key), c.value()).second,
              "duplicate attribute");
    }
    f.source = Json::object();
    c.tags(f);
    for (auto n = c.pairs(); n; --n) {
      auto &link = f.associations.emplace_back();
      link.type = c.symbol<associationNames>(associationById, &link.code);
      link.target = c.identity();
    }
    if (!c.take(0xf6)) {
      require(c.array() == 2, "bad anchor");
      auto x = c.delta();
      f.anchor = point(x, c.delta());
    }
    if (c.take(0xf5))
      f.ownsSymbol = true;
    else
      require(c.take(0xf4), "invalid owner");
    f.geometry = coordinates.paths(c, false);
    f.realEdges = coordinates.paths(c, true);
  }
  auto mask = c.binary();
  require(!kind || mask.empty(), "unexpected shoreline mask");
  applyApproach(mask, features, approach, cancel);
  require(c.pos == bytes.size(), "trailing public data");
  return c.remaining;
}
void decodeInspection(const Bytes &bytes, std::vector<Feature> &features,
                      std::stop_token cancel, uint64_t remaining) {
  PublicCursor c(bytes, remaining);
  c.start(3, features.size());
  for (auto &f : features) {
    poll(cancel);
    require(c.array() == 2, "bad inspection row");
    c.tags(f);
    f.provenance = c.provenance();
  }
  require(c.pos == bytes.size(), "trailing inspection data");
}
} // namespace
} // namespace osea
