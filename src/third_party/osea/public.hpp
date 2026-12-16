#pragma once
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
  std::string reason() {
    require(array() == 2, "invalid visibility reason");
    auto i = number();
    if (!i)
      return local();
    const auto &table = vocabulary::reasonById;
    require(i < table.size() && !table[i].empty(), "unknown visibility reason");
    spend(40);
    return copy(table[i]) + " extent " + std::to_string(number()) +
           "m range 0.000000NM";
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
};
void decodePublic(const Bytes &bytes, std::vector<Feature> &features,
                  unsigned kind, unsigned scale, std::stop_token cancel,
                  Limits limits) {
  using namespace vocabulary;
  PublicCursor c(bytes, limits.metadataBytes);
  require(c.array() == 3 && c.number() == 3, "unsupported public frame");
  auto count = c.array();
  require(count <= c.budget, "excessive string pool");
  c.spend(count * sizeof(std::string_view));
  c.pool.reserve(count);
  while (count--)
    c.pool.push_back(c.text());
  require(c.array() == features.size(), "row count mismatch");
  for (auto &f : features) {
    poll(cancel);
    require(c.array() == 11, "bad public row");
    f.id = c.copy(c.text());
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
    for (auto n = c.pairs(); n; --n) {
      auto key = c.symbol<sourceNames>(sourceById);
      require(f.source.emplace(std::move(key), c.local()).second,
              "duplicate source key");
    }
    for (auto n = c.pairs(); n; --n) {
      auto &link = f.associations.emplace_back();
      link.type = c.symbol<associationNames>(associationById, &link.code);
      link.target = c.copy(c.text());
    }
    f.provenance = c.value();
    if (!c.take(0xf6)) {
      require(c.array() == 2, "bad anchor");
      auto x = c.delta();
      f.anchor = point(x, c.delta());
    }
    if (c.take(0xf5))
      f.ownsSymbol = true;
    else
      require(c.take(0xf4), "invalid owner");
    f.geometry = parsePaths(c, false, cancel);
    f.realEdges = parsePaths(c, true, cancel);
    f.visibilityReason = c.reason();
  }
  require(c.pos == bytes.size(), "trailing public data");
}
} // namespace
} // namespace osea
