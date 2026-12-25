#pragma once
#include "frames.hpp"
#include <osea/vocabulary.hpp>
#include <span>

// OSEA 7 frames hold one column per field. Each column is a run of LEB128
// numbers or raw bytes. See docs/format.md for the wire layout.
namespace osea {
namespace {
enum Column : unsigned {
  Strings = 1, Identities, Numbers, Classes, Flags, Anchors,
  AttributeCounts, AttributeKeys, AttributeValues,
  TagCounts, TagKeys, TagValues, Links,
  PathHeads, Runs, DeltaX, DeltaY, DeltaBits, KeepMask, Times, ColumnCount
};
enum ValueTag : unsigned { Unsigned, Negative, String, Array, Object, Simple, Double, Decimal };
// Point positions and anchors keep 1e-6 degree in every band. An inspected
// buoy must not move when the chart changes scale.
constexpr int32_t pointGrid = 10;
constexpr int64_t gridCell(int64_t value, int64_t grid) {
  value += grid / 2;
  return value >= 0 ? value / grid : -((-value + grid - 1) / grid);
}
// Numbers of OSM objects are not negative. A sum past the range wraps below
// zero, so one check covers both ends.
inline int64_t identity(int64_t base, int64_t step) {
  const auto n = int64_t(uint64_t(base) + uint64_t(step));
  require(n >= 0, "invalid OSM identity");
  return n;
}
constexpr int64_t unzigzag(uint64_t n) {
  return n & 1 ? -1 - int64_t(n >> 1) : int64_t(n >> 1);
}

struct Stream {
  std::span<const uint8_t> data;
  uint64_t number(uint64_t limit = UINT32_MAX) {
    uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
      require(!data.empty(), "short column");
      const uint64_t byte = data.front();
      data = data.subspan(1);
      require(shift < 63 || byte < 2, "oversized number");
      value |= (byte & 127) << shift;
      if (byte < 128) {
        require((!shift || byte) && value <= limit, "invalid number");
        return value;
      }
    }
    throw std::runtime_error("oversized number");
  }
  int64_t delta(uint64_t limit = UINT32_MAX) { return unzigzag(number(limit)); }
  std::span<const uint8_t> take(uint64_t size) {
    require(size <= data.size(), "short column");
    auto part = data.first(size);
    data = data.subspan(size);
    return part;
  }
};

// A vertex step is one byte holding its size and top four bits. The rest of
// the bits are packed elsewhere: they are noise and would only spoil the
// statistics of the bytes that do compress.
struct Steps {
  Stream &x, &y, &packed;
  uint64_t held = 0;
  unsigned bits = 0;
  int64_t next(bool vertical) {
    auto &in = vertical ? y : x;
    require(!in.data.empty(), "short column");
    const unsigned code = in.data.front();
    in.data = in.data.subspan(1);
    if (code < 16) return unzigzag(code);
    const unsigned extra = (code >> 3) - 1;
    while (bits < extra) {
      require(!packed.data.empty(), "short column");
      held |= uint64_t(packed.data.front()) << bits;
      packed.data = packed.data.subspan(1);
      bits += 8;
    }
    const uint64_t low = held & ((1ull << extra) - 1);
    held >>= extra;
    bits -= extra;
    return unzigzag(uint64_t((code & 7) | 8) << extra | low);
  }
  void finish() const { require(!held, "trailing column data"); }
};

// Borrow pool strings while the frame buffer lives. Charge every expanded
// copy, so a small frame cannot fill memory through repeated references.
struct Columns {
  std::array<Stream, ColumnCount> column{};
  std::vector<std::string_view> pool;
  uint64_t remaining;
  size_t budget = 1000000;
  uint64_t unknown = 0;
  // An index has fewer columns than a chart frame.
  Columns(std::span<const uint8_t> bytes, uint64_t limit, unsigned known = ColumnCount) : remaining(limit) {
    Stream in{bytes};
    for (unsigned last = 0; !in.data.empty();) {
      const auto tag = in.number();
      const auto id = tag >> 1;
      require(id > last, "misordered column");
      last = unsigned(id);
      auto body = in.take(in.number());
      // A new optional column adds information. A critical one changes the
      // meaning of the frame, so an older reader has to stop.
      if (id < known) column[id].data = body;
      else require(!(tag & 1), "column needs a newer reader");
    }
    auto &strings = column[Strings];
    while (!strings.data.empty()) {
      spend(sizeof(std::string_view));
      auto s = strings.take(strings.number());
      pool.emplace_back(reinterpret_cast<const char *>(s.data()), s.size());
    }
  }
  Stream &operator[](Column id) { return column[id]; }
  void finish() const {
    for (auto &s : column) require(s.data.empty(), "trailing column data");
  }
  void spend(uint64_t size) {
    require(size <= remaining && budget, "expanded metadata limit");
    remaining -= size;
    --budget;
  }
  std::string copy(std::string_view s) {
    spend(s.size());
    return std::string(s);
  }
  std::string_view text(uint64_t index) const {
    require(index < pool.size(), "bad string reference");
    return pool[index];
  }
  // Empty when a newer producer uses a number this reader does not know.
  template <auto &entries, class Id = decltype(entries[0].id)>
  std::string symbol(Stream &in, const auto &table, Id *code = nullptr, uint64_t *number = nullptr) {
    const auto i = in.number();
    if (number) *number = i;
    if (!i) {
      auto name = copy(text(in.number()));
      require(!name.empty(), "empty name");
      if (code) *code = vocabulary::lookup<entries>(name);
      return name;
    }
    if (i >= table.size()) {
      ++unknown;
      return {};
    }
    if (code) *code = static_cast<Id>(i);
    return copy(table[i]);
  }
  Json value(unsigned depth = 0) {
    require(depth < 32, "value too deep");
    spend(sizeof(Json));
    auto &in = column[AttributeValues];
    const auto head = in.number(UINT64_MAX);
    const auto n = head >> 3;
    switch (head & 7) {
    case Unsigned: return n;
    case Negative: return -1 - int64_t(n);
    case String: return copy(text(n));
    case Array: {
      require(n <= budget && n <= remaining / sizeof(Json), "array limit");
      Json items = Json::array();
      for (uint64_t i = 0; i < n; ++i) items.push_back(value(depth + 1));
      return items;
    }
    case Object: {
      require(n <= budget, "object limit");
      auto fields = Json::object();
      for (uint64_t i = 0; i < n; ++i) field(fields, in, depth + 1);
      return fields;
    }
    case Simple:
      require(n < 3, "invalid value");
      return n == 2 ? Json(nullptr) : Json(n == 1);
    case Double: {
      require(!n, "invalid value");
      auto raw = in.take(8);
      uint64_t bits = 0;
      for (int i = 7; i >= 0; --i) bits = bits << 8 | raw[i];
      const auto v = std::bit_cast<double>(bits);
      require(std::isfinite(v), "invalid value");
      return v;
    }
    default: {
      require(n < 16, "invalid decimal");
      double scale = 1;
      for (uint64_t i = 0; i < n; ++i) scale *= 10;
      return double(in.delta(1ull << 54)) / scale;
    }
    }
  }
  void field(Json &fields, Stream &keys, unsigned depth) {
    auto key = symbol<vocabulary::attributeNames>(keys, vocabulary::attributeById);
    auto item = value(depth);
    if (!key.empty())
      require(fields.emplace(std::move(key), std::move(item)).second, "duplicate attribute");
  }
  void tags(Feature &f) {
    for (auto n = column[TagCounts].number(budget); n; --n) {
      auto key = symbol<vocabulary::sourceNames>(column[TagKeys], vocabulary::sourceById);
      const auto v = column[TagValues].number();
      auto val = v & 1 ? text(v >> 1) : vocabulary::valueSpelling(key, v >> 1);
      if (!(v & 1) && val.empty()) {
        ++unknown;
        continue;
      }
      if (!key.empty())
        require(f.source.emplace(std::move(key), copy(val)).second, "duplicate source key");
    }
  }
};

struct Identity {
  unsigned kind = 3; // 0 node, 1 way, 2 relation, 3 literal text
  int64_t number = 0;
};

// A run repeats earlier vertices, either from this frame or from the
// tile's surface frame. A run can never refer to another run.
struct Coordinates {
  Columns &columns;
  Point origin;
  int32_t grid;
  std::span<const Point> shore{};
  std::stop_token stop{};
  std::vector<Point> literals{};
  size_t left = 4000000;
  Point last = origin;
  std::array<int64_t, 2> next{};
  Steps steps{columns[DeltaX], columns[DeltaY], columns[DeltaBits]};
  Point literal(int32_t step) {
    const auto x = gridCell(last.lonE7, step) + steps.next(false);
    const auto y = gridCell(last.latE7, step) + steps.next(true);
    last = point(x * step, y * step);
    literals.push_back(last);
    return last;
  }
  std::vector<Path> paths(bool edges) {
    auto &heads = columns[PathHeads];
    auto &runs = columns[Runs];
    auto count = heads.number(columns.budget);
    columns.budget -= count;
    std::vector<Path> result;
    bool exterior = false;
    while (count--) {
      poll(stop);
      const auto tag = heads.number();
      const auto kind = Path::Kind(tag & 3);
      const size_t n = tag >> 3;
      const bool ring = kind >= Path::exterior;
      require(n < left && (!edges || kind == Path::line) &&
                  (kind != Path::hole || exterior) &&
                  (kind == Path::point ? n == 1 : kind == Path::line ? n >= 2 : n >= 3),
              "invalid path");
      left -= n + ring;
      exterior = ring;
      const int32_t step = tag & 4 ? 1 : kind == Path::point ? pointGrid : grid;
      auto &points = result.emplace_back(Path{kind, {}}).points;
      if (kind == Path::point) {
        points.push_back(literal(step));
        continue;
      }
      while (points.size() < n) {
        const size_t room = n - points.size();
        const size_t held = runs.number(room);
        for (size_t i = held; i < room; ++i) {
          if ((i & 4095) == 0) poll(stop);
          points.push_back(literal(step));
        }
        if (!held) break;
        const auto code = runs.number();
        const size_t run = code >> 2;
        const bool reverse = code & 1, shared = code & 2;
        const auto pool = shared ? shore : std::span<const Point>(literals);
        const auto at = next[shared] + runs.delta();
        require(at >= 0 && uint64_t(at) < pool.size() && run >= 1 && run <= held &&
                    run <= (reverse ? size_t(at) + 1 : pool.size() - size_t(at)),
                "bad vertex run");
        for (size_t i = 0; i < run; ++i) {
          if ((i & 4095) == 0) poll(stop);
          points.push_back(pool[reverse ? size_t(at) - i : size_t(at) + i]);
        }
        next[shared] = reverse ? at - int64_t(run) : at + int64_t(run);
        last = points.back();
      }
      if (ring) points.push_back(points.front());
    }
    return result;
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

struct FrameContext {
  unsigned kind{}, scale{};
  int32_t grid = 1;
  Point origin{};
  bool approach = false;           // apply the shoreline mask
  std::vector<Point> *shore{};     // written by the surface, read by the rest
};

// Returns the metadata allowance left for the inspection frame.
uint64_t decodeCore(std::span<const uint8_t> bytes, std::vector<Feature> &features,
                    const FrameContext &context, const Limits &limits,
                    std::stop_token cancel = {}, uint64_t *unknown = nullptr) {
  using namespace vocabulary;
  Columns c(bytes, limits.metadataBytes);
  std::array<int64_t, 3> previous{};
  std::vector<Identity> identities;
  identities.reserve(features.size());
  auto spelled = [&](const Identity &id, std::string_view suffix) {
    c.spend(21 + suffix.size());
    std::string text = "nwr"[id.kind] + std::to_string(id.number);
    return text.append(suffix);
  };
  for (auto &f : features) {
    poll(cancel);
    uint64_t number = 0;
    f.type = c.symbol<classNames>(c[Classes], classById, &f.classCode, &number);
    // Deliver an object whose class is newer than this reader. It may be a
    // hazard, so the client has to decide what to do with it.
    if (f.type.empty()) f.type = "osea:Unknown-" + std::to_string(number);
    const auto head = c[Identities].number();
    Identity id{unsigned(head & 3), 0};
    const auto code = head >> 2;
    if (id.kind == 3) {
      f.id = c.copy(c.text(code));
    } else {
      id.number = previous[id.kind] = identity(previous[id.kind], c[Numbers].delta(UINT64_MAX >> 1));
      f.id = spelled(id, code == 0 ? "/" + f.type : code == 1 ? std::string() : std::string(c.text(code - 2)));
    }
    identities.push_back(id);
  }
  Coordinates coordinates{c, context.origin, context.grid, {}, cancel};
  if (context.kind && context.shore)
    coordinates.shore = *context.shore;
  for (size_t row = 0; row < features.size(); ++row) {
    auto &f = features[row];
    poll(cancel);
    f.attributes = Json::object();
    if (context.kind)
      f.attributes["scaleMinimum"] = context.scale;
    for (auto n = c[AttributeCounts].number(c.budget); n; --n)
      c.field(f.attributes, c[AttributeKeys], 0);
    f.source = Json::object();
    c.tags(f);
    auto &links = c[Links];
    for (auto n = links.number(c.budget); n; --n) {
      osea::Association link;
      link.type = c.symbol<associationNames>(links, associationById, &link.code);
      if (const auto local = links.number()) {
        require(local <= features.size(), "bad link");
        link.target = c.copy(features[local - 1].id);
      } else {
        const auto head = links.number();
        Identity id{unsigned(head & 3), 0};
        const auto code = head >> 2;
        if (id.kind == 3) {
          link.target = c.copy(c.text(code));
        } else {
          require(code, "bad link");
          id.number = identity(identities[row].number, links.delta(UINT64_MAX >> 1));
          link.target = spelled(id, code == 1 ? std::string_view{} : c.text(code - 2));
        }
      }
      if (!link.type.empty()) f.associations.push_back(std::move(link));
    }
    f.geometry = coordinates.paths(false);
    f.realEdges = coordinates.paths(true);
    const auto flags = c[Flags].number();
    const auto anchor = flags >> 1;
    require(anchor < 3 && (!anchor || !f.geometry.empty()), "unsupported row flags");
    f.ownsSymbol = flags & 1;
    if (anchor) {
      const auto first = f.geometry.front().points.front();
      f.anchor = first;
      if (anchor == 2) {
        const auto x = gridCell(first.lonE7, pointGrid) + c[Anchors].delta();
        const auto y = gridCell(first.latE7, pointGrid) + c[Anchors].delta();
        f.anchor = point(x * pointGrid, y * pointGrid);
      }
    }
  }
  auto mask = c[KeepMask].take(c[KeepMask].data.size());
  require(!context.kind || mask.empty(), "unexpected shoreline mask");
  if (!context.kind && context.shore)
    *context.shore = std::move(coordinates.literals);
  applyApproach(mask, features, context.approach, cancel);
  coordinates.steps.finish();
  c.finish();
  if (unknown) *unknown += c.unknown;
  return c.remaining;
}

void decodeInspection(std::span<const uint8_t> bytes, std::vector<Feature> &features,
                      std::stop_token cancel, uint64_t remaining, uint64_t *unknown = nullptr) {
  Columns c(bytes, remaining);
  int64_t time = 0;
  for (auto &f : features) {
    poll(cancel);
    c.tags(f);
    f.provenance = nullptr;
    if (const auto n = c[Times].number(UINT64_MAX >> 1)) {
      time += unzigzag(n - 1);
      require(time >= 0 && time <= UINT32_MAX, "invalid timestamp");
      f.provenance = uint32_t(time);
    }
  }
  c.finish();
  if (unknown) *unknown += c.unknown;
}
} // namespace
} // namespace osea
