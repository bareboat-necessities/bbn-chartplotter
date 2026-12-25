#include "frame.hpp"
#include <osea/columns.hpp>
#include <unordered_set>
namespace osea::source {
namespace {
using namespace vocabulary;
using Buffer = std::vector<uint8_t>;
void var(Buffer &out, uint64_t n) {
  while (n >= 128) {
    out.push_back(uint8_t(n) | 128);
    n >>= 7;
  }
  out.push_back(uint8_t(n));
}
uint64_t zigzag(int64_t n) { return n < 0 ? uint64_t(-(n + 1)) * 2 + 1 : uint64_t(n) * 2; }
uint64_t key(Point p) { return uint64_t(uint32_t(p.lonE7)) << 32 | uint32_t(p.latE7); }

struct FrameWriter {
  std::array<Buffer, ColumnCount> column;
  std::unordered_map<std::string, uint32_t> index;
  uint32_t intern(std::string_view s) {
    auto [i, fresh] = index.emplace(s, index.size());
    if (fresh) {
      var(column[Strings], s.size());
      column[Strings].insert(column[Strings].end(), s.begin(), s.end());
    }
    return i->second;
  }
  void number(Column id, uint64_t n) { var(column[id], n); }
  template <auto &entries> void symbol(Column id, std::string_view name) {
    const auto code = uint16_t(lookup<entries>(name));
    number(id, code);
    if (!code) number(id, intern(name));
  }
  void value(const Json &v) {
    auto tag = [&](ValueTag kind, uint64_t n) { number(AttributeValues, n << 3 | kind); };
    switch (v.type()) {
    case Json::value_t::number_unsigned: return tag(Unsigned, v.get<uint64_t>());
    case Json::value_t::number_integer: {
      const auto n = v.get<int64_t>();
      return n < 0 ? tag(Negative, uint64_t(-(n + 1))) : tag(Unsigned, uint64_t(n));
    }
    case Json::value_t::string: return tag(String, intern(v.get_ref<const std::string &>()));
    case Json::value_t::array:
      tag(Array, v.size());
      for (auto &item : v) value(item);
      return;
    case Json::value_t::object:
      tag(Object, v.size());
      for (auto &[name, item] : v.items()) {
        // Nested names stay in the value column, next to what they describe.
        const auto code = uint16_t(lookup<attributeNames>(name));
        number(AttributeValues, code);
        if (!code) number(AttributeValues, intern(name));
        value(item);
      }
      return;
    case Json::value_t::boolean: return tag(Simple, v.get<bool>());
    case Json::value_t::null: return tag(Simple, 2);
    case Json::value_t::number_float: {
      const auto x = v.get<double>();
      require(std::isfinite(x), "invalid attribute number");
      double scale = 1;
      for (unsigned digits = 0; digits < 10; ++digits, scale *= 10) {
        const auto m = std::round(x * scale);
        if (std::abs(m) < 9e15 && m / scale == x && !(m == 0 && std::signbit(x))) {
          tag(Decimal, digits);
          return number(AttributeValues, zigzag(int64_t(m)));
        }
      }
      tag(Double, 0);
      auto bits = std::bit_cast<uint64_t>(x);
      for (int i = 0; i < 8; ++i, bits >>= 8) column[AttributeValues].push_back(uint8_t(bits));
      return;
    }
    default: throw std::runtime_error("unsupported attribute value");
    }
  }
  void tags(const Feature &f, bool render) {
    auto core = [](const std::string &k) {
      return k == "name" || k.starts_with("name:") || k.starts_with("seamark:");
    };
    unsigned n = 0;
    for (auto &[k, v] : f.source.items()) n += core(k) == render;
    number(TagCounts, n);
    for (auto &[k, v] : f.source.items()) {
      if (core(k) != render) continue;
      symbol<sourceNames>(TagKeys, k);
      const auto &text = v.get_ref<const std::string &>();
      const auto code = valueCode(k, text);
      number(TagValues, code ? uint64_t(code) << 1 : uint64_t(intern(text)) << 1 | 1);
    }
  }
  uint64_t held = 0;
  unsigned bits = 0;
  void step(Column id, int64_t delta) {
    const auto n = zigzag(delta);
    require(n < 1ull << 33, "vertex step is too long");
    if (n < 16) return column[id].push_back(uint8_t(n));
    const unsigned extra = std::bit_width(n) - 4;
    column[id].push_back(uint8_t((extra + 1) << 3 | (n >> extra & 7)));
    held |= (n & ((1ull << extra) - 1)) << bits;
    for (bits += extra; bits >= 8; bits -= 8, held >>= 8) column[DeltaBits].push_back(uint8_t(held));
  }
  Buffer finish(std::vector<size_t> *cuts = nullptr) {
    if (bits) column[DeltaBits].push_back(uint8_t(held));
    held = bits = 0;
    Buffer out;
    for (unsigned id = 1; id < ColumnCount; ++id) {
      if (column[id].empty()) continue;
      if (cuts && (id == DeltaX || id == DeltaBits || id == KeepMask)) cuts->push_back(out.size());
      var(out, id << 1 | 1);
      var(out, column[id].size());
      out.insert(out.end(), column[id].begin(), column[id].end());
    }
    return out;
  }
};

struct ParsedId {
  Identity id;
  std::string_view suffix;
};
ParsedId parse(std::string_view s) {
  ParsedId result{{}, s};
  const auto kind = s.empty() ? s.npos : std::string_view("nwr").find(s.front());
  if (kind == s.npos || s.size() < 2 || s[1] == '0') return result;
  uint64_t number{};
  const auto end = s.data() + s.size();
  const auto r = std::from_chars(s.data() + 1, end, number);
  if (r.ec != std::errc{} || (r.ptr != end && *r.ptr != '/') || number > (1ull << 60)) return result;
  return {{unsigned(kind), int64_t(number)}, {r.ptr, size_t(end - r.ptr)}};
}

struct PointWriter {
  FrameWriter &w;
  int32_t grid;
  Point last;
  Shoreline *shore = nullptr;
  std::vector<Point> literals{};
  std::unordered_map<uint64_t, unsigned> first{};
  std::array<int64_t, 2> next{};
  void literal(Point p, int32_t step) {
    auto at = [&](int32_t from, int32_t to) {
      require(to % step == 0, "vertex is off its grid");
      return int64_t(to) / step - gridCell(from, step);
    };
    w.step(DeltaX, at(last.lonE7, p.lonE7));
    w.step(DeltaY, at(last.latE7, p.latE7));
    first.emplace(key(p), literals.size());
    literals.push_back(p);
    last = p;
  }
  struct Match {
    size_t length = 0, at = 0;
    bool reverse = false, shared = false;
  };
  Match match(std::span<const Point> rest) {
    Match best;
    auto probe = [&](const auto &index, std::span<const Point> pool, bool shared) {
      const auto it = index.find(key(rest.front()));
      if (it == index.end()) return;
      const size_t j = it->second;
      for (bool r : {false, true}) {
        const size_t limit = std::min(rest.size(), r ? j + 1 : pool.size() - j);
        size_t n = 1;
        while (n < limit && rest[n] == pool[r ? j - n : j + n]) ++n;
        if (n > best.length) best = {n, j, r, shared};
      }
    };
    probe(first, literals, false);
    if (shore) probe(shore->first, shore->points, true);
    return best;
  }
  void path(const Path &path) {
    const bool ring = path.kind >= Path::exterior;
    std::span<const Point> points(path.points);
    if (ring) points = points.first(points.size() - 1);
    const int32_t fine = path.kind == Path::point ? pointGrid : grid;
    const bool exact = std::ranges::any_of(points, [&](Point p) { return p.lonE7 % fine || p.latE7 % fine; });
    const int32_t step = exact ? 1 : fine;
    w.number(PathHeads, uint64_t(points.size()) << 3 | uint64_t(exact) << 2 | path.kind);
    if (path.kind == Path::point) return literal(points.front(), step);
    for (size_t i = 0; i < points.size();) {
      // Count the literals before the next worthwhile run. Pairs of varints
      // cost about as much as a run of two, so ask for three.
      size_t at = i;
      Match run;
      auto from = literals.size();
      for (; at < points.size(); ++at) {
        run = match(points.subspan(at));
        if (run.length >= 3) break;
        run = {};
        const auto p = points[at];
        first.emplace(key(p), literals.size());
        literals.push_back(p);
      }
      // Rewind the lookahead, then write the same vertices for good.
      for (auto n = literals.size(); n > from; --n) {
        auto it = first.find(key(literals[n - 1]));
        if (it != first.end() && it->second == n - 1) first.erase(it);
      }
      literals.resize(from);
      w.number(Runs, points.size() - at);
      for (; i < at; ++i) literal(points[i], step);
      if (!run.length) break;
      w.number(Runs, uint64_t(run.length) << 2 | uint64_t(run.shared) << 1 | uint64_t(run.reverse));
      w.number(Runs, zigzag(int64_t(run.at) - next[run.shared]));
      next[run.shared] = run.reverse ? int64_t(run.at) - int64_t(run.length) : int64_t(run.at + run.length);
      if (run.shared) shore->used = true;
      i += run.length;
      last = points[i - 1];
    }
  }
  void paths(const std::vector<Path> &paths) {
    w.number(PathHeads, paths.size());
    for (auto &p : paths) path(p);
  }
};
// Partial sums may wrap. The result cannot, since twice the area of half the
// globe still fits.
int64_t twiceArea(const std::vector<Point> &ring) {
  uint64_t area = 0;
  auto product = [&](const Point &a, const Point &b) {
    return uint64_t(int64_t(a.lonE7) - ring[0].lonE7) * uint64_t(int64_t(b.latE7) - ring[0].latE7);
  };
  for (size_t i = 1; i < ring.size(); ++i)
    area += product(ring[i - 1], ring[i]) - product(ring[i], ring[i - 1]);
  return int64_t(area);
}
Point onGrid(Point p, int32_t grid) {
  return {int32_t(gridCell(p.lonE7, grid) * grid), int32_t(gridCell(p.latE7, grid) * grid)};
}
} // namespace

std::vector<Path> snap(const std::vector<Path> &paths, int32_t grid) {
  std::vector<Path> result;
  result.reserve(paths.size());
  for (auto &path : paths) {
    if (path.kind == Path::point) {
      result.push_back({path.kind, {onGrid(path.points.front(), pointGrid)}});
      continue;
    }
    Path moved{path.kind, {}};
    moved.points.reserve(path.points.size());
    for (auto p : path.points) {
      p = onGrid(p, grid);
      if (moved.points.empty() || moved.points.back() != p) moved.points.push_back(p);
    }
    const bool ring = path.kind >= Path::exterior;
    const bool intact = ring ? moved.points.size() >= 4 && moved.points.front() == moved.points.back() &&
                                   (twiceArea(moved.points) > 0) == (twiceArea(path.points) > 0) &&
                                   twiceArea(moved.points) != 0
                             : moved.points.size() >= 2;
    result.push_back(intact ? std::move(moved) : path);
  }
  return result;
}
void snap(Feature &f, int32_t grid, const Bounds &tile) {
  f.geometry = snap(f.geometry, grid);
  f.realEdges = snap(f.realEdges, grid);
  if (!f.anchor) return;
  auto p = onGrid(*f.anchor, pointGrid);
  // The tile that draws a label owns a half-open box. Never round the
  // anchor onto the far edge and out of it.
  const auto inside = [](int32_t from, int32_t &to, double limit) {
    const auto edge = int32_t(std::llround(limit * 1e7));
    if (from < edge && to >= edge) to = edge - pointGrid;
  };
  inside(f.anchor->lonE7, p.lonE7, tile[2]);
  inside(f.anchor->latE7, p.latE7, tile[3]);
  f.anchor = p;
}

uint16_t layerMask(const std::vector<Feature> &features) {
  uint32_t mask = 0;
  for (auto &f : features) mask |= layerBit(layerOf(f.classCode));
  return uint16_t(mask);
}

PublicFrame encodeFrame(const std::vector<Feature> &features, const FrameSpec &spec,
                        const std::vector<uint8_t> &mask, Shoreline *shore) {
  FrameWriter w, info;
  std::array<int64_t, 3> previous{};
  std::unordered_map<std::string_view, size_t> rows;
  std::vector<Identity> identities;
  for (auto &f : features) {
    rows.emplace(f.id, identities.size());
    w.symbol<classNames>(Classes, f.type);
    const auto [id, suffix] = parse(f.id);
    identities.push_back(id);
    if (id.kind == 3) {
      w.number(Identities, uint64_t(w.intern(f.id)) << 2 | 3);
      continue;
    }
    const auto code = suffix.empty() ? 1 : suffix.substr(1) == f.type ? 0 : uint64_t(w.intern(suffix)) + 2;
    w.number(Identities, code << 2 | id.kind);
    w.number(Numbers, zigzag(id.number - previous[id.kind]));
    previous[id.kind] = id.number;
  }
  PointWriter points{w, spec.grid, spec.origin, spec.kind ? shore : nullptr};
  int64_t time = 0;
  for (size_t row = 0; row < features.size(); ++row) {
    auto &f = features[row];
    w.number(AttributeCounts, f.attributes.size() - spec.kind);
    for (auto &[k, v] : f.attributes.items()) {
      if (spec.kind && k == "scaleMinimum") {
        require(v.is_number_unsigned() && v == spec.scale, "inexact SCAMIN");
        continue;
      }
      w.symbol<attributeNames>(AttributeKeys, k);
      w.value(v);
    }
    w.tags(f, true);
    w.number(Links, f.associations.size());
    for (auto &link : f.associations) {
      w.symbol<associationNames>(Links, link.type);
      if (auto it = rows.find(link.target); it != rows.end()) {
        w.number(Links, it->second + 1);
        continue;
      }
      w.number(Links, 0);
      const auto [id, suffix] = parse(link.target);
      if (id.kind == 3) {
        w.number(Links, uint64_t(w.intern(link.target)) << 2 | 3);
      } else {
        w.number(Links, (suffix.empty() ? 1 : uint64_t(w.intern(suffix)) + 2) << 2 | id.kind);
        w.number(Links, zigzag(id.number - identities[row].number));
      }
    }
    points.paths(f.geometry);
    points.paths(f.realEdges);
    unsigned anchor = 0;
    if (f.anchor) {
      const auto first = f.geometry.front().points.front();
      anchor = *f.anchor == first ? 1 : 2;
      if (anchor == 2) {
        require(f.anchor->lonE7 % pointGrid == 0 && f.anchor->latE7 % pointGrid == 0, "anchor is off its grid");
        w.number(Anchors, zigzag(f.anchor->lonE7 / pointGrid - gridCell(first.lonE7, pointGrid)));
        w.number(Anchors, zigzag(f.anchor->latE7 / pointGrid - gridCell(first.latE7, pointGrid)));
      }
    }
    w.number(Flags, anchor << 1 | unsigned(f.ownsSymbol));
    info.tags(f, false);
    if (f.provenance.is_null()) {
      info.number(Times, 0);
    } else {
      const auto stamp = f.provenance.get<int64_t>();
      info.number(Times, 1 + zigzag(stamp - time));
      time = stamp;
    }
  }
  w.column[KeepMask] = mask;
  if (!spec.kind && shore) {
    shore->points = std::move(points.literals);
    shore->first = std::move(points.first);
  }
  PublicFrame frame;
  frame.core = w.finish(&frame.cuts);
  frame.inspection = info.finish();
  // Publish nothing that does not come back exactly as it went in.
  std::vector<Feature> check(features.size());
  std::vector<Point> pool;
  if (spec.kind && shore) pool = shore->points;
  const Limits limits;
  const FrameContext context{spec.kind, spec.scale, spec.grid, spec.origin, false, shore ? &pool : nullptr};
  const auto left = decodeCore(frame.core, check, context, limits);
  decodeInspection(frame.inspection, check, {}, left);
  require(check == features, "public frame changed ordered features");
  return frame;
}

std::vector<uint8_t> encodeDirectory(std::span<const DirectoryEntry> blocks, const Bounds &tile) {
  Buffer out;
  auto e7 = [](double x) { return std::llround(x * 1e7); };
  for (auto &b : blocks) var(out, b.count);
  for (auto &b : blocks) var(out, b.scale);
  for (auto &b : blocks) var(out, b.scale - b.local);
  for (auto &b : blocks) var(out, b.layers);
  for (int side = 0; side < 4; ++side)
    for (auto &b : blocks) var(out, zigzag(e7(b.bounds[side]) - e7(tile[side])));
  for (auto member : {&DirectoryEntry::coreBytes, &DirectoryEntry::coreRaw,
                      &DirectoryEntry::infoBytes, &DirectoryEntry::infoRaw})
    for (auto &b : blocks) var(out, b.*member);
  return out;
}

std::vector<uint8_t> compressFrame(std::span<const uint8_t> data, int level,
                                   std::span<const size_t> cuts) {
  static std::map<int, std::unique_ptr<ZSTD_CDict, decltype(&ZSTD_freeCDict)>> dictionaries;
  static std::mutex lock;
  const ZSTD_CDict *shared;
  {
    std::lock_guard guard(lock);
    auto &entry = dictionaries.try_emplace(level, nullptr, &ZSTD_freeCDict).first->second;
    if (!entry) entry.reset(ZSTD_createCDict(frameDictionary.data(), frameDictionary.size(), level));
    shared = entry.get();
  }
  std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> ctx(ZSTD_createCCtx(), &ZSTD_freeCCtx);
  require(ctx && shared, "cannot create compressor");
  ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_checksumFlag, 1);
  ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_compressionLevel, level);
  // The format fixes the dictionary, so frames need not spend bytes naming it.
  ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_dictIDFlag, 0);
  ZSTD_CCtx_refCDict(ctx.get(), shared);
  ZSTD_CCtx_setPledgedSrcSize(ctx.get(), data.size());
  Buffer out(ZSTD_compressBound(data.size()) + 64 * (cuts.size() + 1));
  ZSTD_outBuffer target{out.data(), out.size(), 0};
  // End a block where the statistics change. This is still one ordinary
  // frame, so no reader has to know about it.
  size_t from = 0;
  for (auto cut : cuts) {
    if (cut < from + 256 || data.size() < cut + 256) continue;
    ZSTD_inBuffer part{data.data(), cut, from};
    require(ZSTD_compressStream2(ctx.get(), &target, &part, ZSTD_e_flush) == 0, "cannot compress frame");
    from = cut;
  }
  ZSTD_inBuffer rest{data.data(), data.size(), from};
  require(ZSTD_compressStream2(ctx.get(), &target, &rest, ZSTD_e_end) == 0, "cannot compress frame");
  out.resize(target.pos);
  return out;
}
} // namespace osea::source
