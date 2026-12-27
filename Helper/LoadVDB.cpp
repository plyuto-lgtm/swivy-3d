// OpenVDB: volumes made of small blocks. The surface inside is shown as a mesh.
#include "Parallel.h"
#include "Zip.h"
#include <arm_neon.h>
#include <bit>
#include <compression.h>
#include <unordered_map>

namespace {
std::runtime_error damaged() { return std::runtime_error("This OpenVDB file is damaged."); }

struct In {
  const uint8_t *start, *p, *end;
  const uint8_t *take(size_t n) { if (n > size_t(end - p)) throw damaged(); p += n; return p - n; }
  template <class T> T get() { T v; memcpy(&v, take(sizeof v), sizeof v); return v; }
  std::string text() { const uint32_t n = get<uint32_t>(); return std::string(reinterpret_cast<const char *>(take(n)), n); }
  void go(int64_t at) { if (at < 0 || at > end - start) throw damaged(); p = start + at; }
};

/// Blosc, as OpenVDB writes it: LZ4 with the bytes of every number sorted by place.
void unblosc(const uint8_t *p, size_t n, uint8_t *out, size_t size) {
  auto at = [&](size_t i) { int32_t v; if (i + 4 > n) throw damaged(); memcpy(&v, p + i, 4); return v; };
  if (n < 16 || size_t(uint32_t(at(4))) != size) throw damaged();
  const uint8_t flags = p[2];
  const size_t type = std::max<size_t>(p[3], 1), block = size_t(uint32_t(at(8)));
  if (flags & 2) { if (n - 16 < size) throw damaged(); memcpy(out, p + 16, size); return; }
  if (!block || flags >> 5 != 1 || flags & 4) throw std::runtime_error("This OpenVDB file is packed in a way that can’t be read.");
  std::vector<uint8_t> room(std::min(block, size));
  for (size_t b = 0; b * block < size; b++) {
    const size_t len = std::min(block, size - b * block);
    const size_t parts = !(flags & 16) && len == block && type <= 16 && block / type >= 128 ? type : 1;
    uint8_t *to = out + b * block, *raw = flags & 1 && type > 1 ? room.data() : to;
    size_t from = size_t(uint32_t(at(16 + 4 * b)));
    for (size_t k = 0; k < parts; k++) {
      const size_t packed = size_t(uint32_t(at(from))), part = len / parts;
      from += 4;
      if (packed > n - from) throw damaged();
      if (packed == part) memcpy(raw + k * part, p + from, part);
      else if (compression_decode_buffer(raw + k * part, part, p + from, packed, nullptr, COMPRESSION_LZ4_RAW) != part) throw damaged();
      from += packed;
    }
    if (raw == to) continue;
    const size_t items = len / type;
    for (size_t t = 0; t < type; t++) for (size_t i = 0; i < items; i++) to[i * type + t] = raw[t * items + i];
    memcpy(to + items * type, raw + items * type, len - items * type);
  }
}

enum { kZip = 1, kActive = 2, kBlosc = 4 };
enum class Number { f32, f64, i32, i64 };
struct Kind { Number number; size_t size; bool half; uint32_t packing; float background; };

float one(In &in, Number t) {
  switch (t) {
    case Number::f32: return in.get<float>();
    case Number::f64: return float(in.get<double>());
    case Number::i32: return float(in.get<int32_t>());
    default: return float(in.get<int64_t>());
  }
}

/// The values of one node. Without `out` it only moves on.
void values(In &in, const Kind &k, const uint64_t *active, size_t n, float *out) {
  const int how = in.get<int8_t>();
  float a = how == 0 ? k.background : -k.background, b = k.background;
  if (how == 2 || how == 4 || how == 5) a = one(in, k.number);
  if (how == 5) b = one(in, k.number);
  std::vector<uint64_t> choice(n / 64);
  if (how >= 3 && how <= 5) memcpy(choice.data(), in.take(n / 8), n / 8);
  size_t stored = n;
  if (k.packing & kActive && how != 6) { stored = 0; for (size_t i = 0; i < n / 64; i++) stored += size_t(std::popcount(active[i])); }
  const size_t size = k.half ? 2 : k.size, bytes = stored * size;
  std::vector<uint8_t> room;
  const uint8_t *from = nullptr;
  if (stored || !k.half) {
    if (k.packing & (kZip | kBlosc)) {
      const int64_t packed = in.get<int64_t>();
      if (packed <= 0) { from = in.take(size_t(-packed)); if (out && size_t(-packed) < bytes) throw damaged(); }
      else {
        const uint8_t *p = in.take(size_t(packed));
        if (out) {
          room.resize(bytes);
          mz_ulong made = bytes;
          if (k.packing & kBlosc) unblosc(p, size_t(packed), room.data(), bytes);
          else if (mz_uncompress(room.data(), &made, p, mz_ulong(packed)) != MZ_OK || made != bytes) throw damaged();
          from = room.data();
        }
      }
    } else from = in.take(bytes);
  }
  if (!out) return;
  std::vector<float> part(stored == n ? 0 : stored);
  float *to = stored == n ? out : part.data();
  auto as = [&]<class T>(T v) { for (size_t i = 0; i < stored; i++) { memcpy(&v, from + i * sizeof v, sizeof v); to[i] = float(v); } };
  if (k.half) as(__fp16());
  else if (k.number == Number::f32) { if (stored) memcpy(to, from, bytes); }
  else if (k.number == Number::f64) as(double());
  else if (k.number == Number::i32) as(int32_t());
  else as(int64_t());
  if (stored == n) return;
  for (size_t i = 0, j = 0; i < n; i++) out[i] = active[i / 64] >> (i % 64) & 1 ? to[j++] : choice[i / 64] >> (i % 64) & 1 ? b : a;
}

struct At { int32_t x, y, z; bool operator==(const At &) const = default; };
struct Hash { size_t operator()(const At &a) const { return (uint64_t(uint32_t(a.x)) * 0x9E3779B97F4A7C15ull ^ uint64_t(uint32_t(a.y)) * 0xC2B2AE3D27D4EB4Full ^ uint64_t(uint32_t(a.z)) * 0x165667B19E3779F9ull) >> 7; } };

/// A node of blocks. `kid` is the number of the child, or -1 for one value everywhere.
struct Node { At at; std::vector<int32_t> kid; std::vector<float> flat; std::vector<uint64_t> active; };
constexpr int kLeaf = 8, kLow = 16, kHigh = 32;

struct Tree {
  float background = 0;
  std::vector<Node> high, low;
  std::vector<At> leaf;       // counted in leaves
  Array<float> value;         // 512 for every leaf
  std::unordered_map<At, int32_t, Hash> root;

  struct Block { const float *all; float flat; };
  /// The 8 x 8 x 8 values at this place, counted in leaves.
  Block block(At b) const {
    constexpr int kSpan = kLow * kHigh;
    const auto r = root.find({b.x & ~(kSpan - 1), b.y & ~(kSpan - 1), b.z & ~(kSpan - 1)});
    if (r == root.end()) return {nullptr, background};
    const Node &h = high[size_t(r->second)];
    const size_t i = size_t((b.x & (kSpan - 1)) / kLow * kHigh * kHigh + (b.y & (kSpan - 1)) / kLow * kHigh + (b.z & (kSpan - 1)) / kLow);
    if (h.kid[i] < 0) return {nullptr, h.flat[i]};
    const Node &l = low[size_t(h.kid[i])];
    const size_t j = size_t((b.x & 15) * 256 + (b.y & 15) * 16 + (b.z & 15));
    if (l.kid[j] < 0) return {nullptr, l.flat[j]};
    return {&value[size_t(l.kid[j]) * 512], 0};
  }
};

Tree readTree(In &in, Kind k) {
  Tree t;
  if (in.get<int32_t>() != 1) throw damaged();
  t.background = k.background = one(in, k.number);
  const uint32_t tiles = in.get<uint32_t>(), kids = in.get<uint32_t>();
  in.take(size_t(tiles) * (12 + k.size + 1));
  auto node = [&](size_t side, At at, std::vector<uint64_t> &child) {
    const size_t n = side * side * side;
    Node x{at, std::vector<int32_t>(n, -1), std::vector<float>(n), std::vector<uint64_t>(n / 64)};
    child.resize(n / 64);
    memcpy(child.data(), in.take(n / 8), n / 8);
    memcpy(x.active.data(), in.take(n / 8), n / 8);
    values(in, k, x.active.data(), n, x.flat.data());
    return x;
  };
  std::vector<uint64_t> a, b;
  for (uint32_t r = 0; r < kids; r++) {
    At o{in.get<int32_t>() >> 3, in.get<int32_t>() >> 3, in.get<int32_t>() >> 3};
    Node h = node(kHigh, o, a);
    for (int i = 0; i < kHigh * kHigh * kHigh; i++) {
      if (!(a[size_t(i) / 64] >> (i % 64) & 1)) continue;
      const At c{o.x + i / (kHigh * kHigh) * kLow, o.y + i / kHigh % kHigh * kLow, o.z + i % kHigh * kLow};
      Node l = node(kLow, c, b);
      for (int j = 0; j < kLow * kLow * kLow; j++) {
        if (!(b[size_t(j) / 64] >> (j % 64) & 1)) continue;
        in.take(64);
        l.kid[size_t(j)] = int32_t(t.leaf.size());
        t.leaf.push_back({c.x + j / 256, c.y + j / 16 % 16, c.z + j % 16});
      }
      h.kid[size_t(i)] = int32_t(t.low.size());
      t.low.push_back(std::move(l));
    }
    t.root[o] = int32_t(t.high.size());
    t.high.push_back(std::move(h));
  }
  // The values follow in the same order. Finding where each leaf starts is quick, so all cores can unpack them.
  std::vector<const uint8_t *> place(t.leaf.size());
  uint64_t mask[8];
  for (auto &p : place) { p = in.p; memcpy(mask, in.take(64), 64); values(in, k, mask, 512, nullptr); }
  t.value.resize(t.leaf.size() * 512);
  std::atomic<bool> bad{false};
  par(place.size(), 256, [&](size_t, size_t b, size_t e) {
    try {
      for (size_t i = b; i < e && !bad; i++) {
        In x{in.start, place[i], in.end};
        uint64_t mask[8];
        memcpy(mask, x.take(64), 64);
        values(x, k, mask, 512, &t.value[i * 512]);
      }
    } catch (...) { bad = true; }
  });
  if (bad) throw damaged();
  return t;
}

/// Where the values become points in space.
Mat4 readTransform(In &in) {
  const std::string kind = in.text();
  Mat4 m;
  auto vec = [&](double *v) { for (int i = 0; i < 3; i++) v[i] = in.get<double>(); };
  double move[3] = {}, scale[3] = {1, 1, 1};
  if (kind == "AffineMap" || kind == "UnitaryMap") for (double &v : m.m) v = in.get<double>();
  else if (kind == "TranslationMap") vec(move);
  else if (kind == "ScaleMap" || kind == "UniformScaleMap" || kind == "ScaleTranslateMap" || kind == "UniformScaleTranslateMap") {
    if (kind.find("Translate") != std::string::npos) vec(move);
    vec(scale);
    in.take(4 * 24);
  } else throw std::runtime_error("This OpenVDB file uses a camera-shaped volume, which can’t be shown.");
  if (kind != "AffineMap" && kind != "UnitaryMap") for (int i = 0; i < 3; i++) { m.m[i * 5] = scale[i]; m.m[12 + i] = move[i]; }
  for (double v : m.m) if (!std::isfinite(v)) throw damaged();
  return m;
}

/// Surface nets: one point in every cube of 8 values that the surface passes, and one square for every edge that crosses it.
/// The points are measured from the value `zero`, so far away places stay exact.
Mesh surface(const Tree &t, float level, bool solidAbove, const Mat4 &world, At &zero) {
  const float sign = solidAbove ? -1 : 1;
  auto inside = [&](float v) { return (v - level) * sign < 0; };
  // Every cube with a crossing touches a block with something inside.
  struct Group { uint64_t bits[64] = {}; };
  std::unordered_map<At, Group, Hash> groups;
  auto add = [&](At b) {
    for (int k = 0; k < 8; k++) {
      const At c{b.x - (k & 1), b.y - (k >> 1 & 1), b.z - (k >> 2)};
      const size_t i = size_t((c.x & 15) * 256 + (c.y & 15) * 16 + (c.z & 15));
      groups[{c.x & ~15, c.y & ~15, c.z & ~15}].bits[i / 64] |= 1ull << (i % 64);
    }
  };
  std::vector<uint8_t> filled(t.leaf.size());
  par(filled.size(), 512, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++) { const float *v = &t.value[i * 512]; bool any = false; for (int k = 0; k < 512; k++) any |= inside(v[k]); filled[i] = any; }
  });
  for (size_t i = 0; i < filled.size(); i++) if (filled[i]) add(t.leaf[i]);
  if (solidAbove) {  // smoke can also be solid in big blocks. Level sets always have leaves at the surface.
    auto on = [](const Node &n, size_t i) { return n.kid[i] < 0 && n.active[i / 64] >> (i % 64) & 1; };
    for (const Node &l : t.low) for (int i = 0; i < 4096; i++) if (on(l, size_t(i)) && inside(l.flat[size_t(i)])) add({l.at.x + i / 256, l.at.y + i / 16 % 16, l.at.z + i % 16});
    for (const Node &h : t.high) for (int i = 0; i < 32768; i++) if (on(h, size_t(i)) && inside(h.flat[size_t(i)]))
      for (int j = 0; j < 4096; j++) {
        const int x = j / 256, y = j / 16 % 16, z = j % 16;
        if (x % 15 == 0 || y % 15 == 0 || z % 15 == 0) add({h.at.x + i / 1024 * 16 + x, h.at.y + i / 32 % 32 * 16 + y, h.at.z + i % 32 * 16 + z});
      }
  }
  std::vector<At> blocks;
  for (const auto &[o, g] : groups) for (int i = 0; i < 4096; i++) if (g.bits[i / 64] >> (i % 64) & 1) blocks.push_back({o.x + i / 256, o.y + i / 16 % 16, o.z + i % 16});
  groups.clear();
  std::sort(blocks.begin(), blocks.end(), [](At a, At b) { return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.z < b.z; });
  progress(0.5);

  struct Piece {
    std::vector<uint16_t> id;           // the point of every cube, + 1
    uint64_t in[8], edge[3][8];
    uint32_t base = 0, count = 0, quads = 0;
  };
  std::vector<Piece> pieces(blocks.size());
  constexpr size_t kChunk = 128;
  struct Part { std::vector<Vec3> pos, nrm; };
  std::vector<Part> parts(blocks.size() / kChunk + 1);
  const Mat4 local = [&] { Mat4 m = world; m.m[12] = m.m[13] = m.m[14] = 0; return m; }();
  const At middle = blocks.empty() ? At{} : blocks[blocks.size() / 2];
  zero = {middle.x * 8, middle.y * 8, middle.z * 8};
  Steps steps(0.5, 0.75, blocks.size() / kChunk + 1);
  par(blocks.size(), kChunk, [&](size_t c, size_t b, size_t e) {
    float v[9][9][9];
    Part &out = parts[c];
    for (size_t i = b; i < e; i++) {
      const At o = blocks[i];
      bool any = false, all = true;
      for (int k = 0; k < 8; k++) {
        const int dx = k & 1, dy = k >> 1 & 1, dz = k >> 2;
        const Tree::Block q = t.block({o.x + dx, o.y + dy, o.z + dz});
        for (int x = 0; x < (dx ? 1 : 8); x++) for (int y = 0; y < (dy ? 1 : 8); y++) for (int z = 0; z < (dz ? 1 : 8); z++) {
          const float f = ((q.all ? q.all[x * 64 + y * 8 + z] : q.flat) - level) * sign;
          v[x + 8 * dx][y + 8 * dy][z + 8 * dz] = f;
          any |= f < 0; all &= f < 0;
        }
      }
      if (!any || all) continue;
      Piece &p = pieces[i];
      p.id.assign(512, 0);
      memset(p.in, 0, sizeof p.in);
      memset(p.edge, 0, sizeof p.edge);
      for (int n = 0; n < 512; n++) {
        const int x = n / 64, y = n / 8 % 8, z = n % 8;
        float q[8];
        int mask = 0;
        for (int k = 0; k < 8; k++) { q[k] = v[x + (k & 1)][y + (k >> 1 & 1)][z + (k >> 2)]; mask |= (q[k] < 0) << k; }
        if (mask == 0 || mask == 255) continue;
        if (mask & 1) p.in[n / 64] |= 1ull << (n % 64);
        for (int a = 0; a < 3; a++) if ((mask & 1) != (mask >> (1 << a) & 1)) { p.edge[a][n / 64] |= 1ull << (n % 64); p.quads++; }
        float s[3] = {};
        int crossings = 0;
        for (int a = 0; a < 3; a++) for (int k = 0; k < 8; k++) {
          const int j = k | 1 << a;
          if (k == j || (q[k] < 0) == (q[j] < 0)) continue;
          float w = q[k] / (q[k] - q[j]);
          if (!(w >= 0 && w <= 1)) w = 0.5f;
          for (int d = 0; d < 3; d++) s[d] += d == a ? w : float(k >> d & 1);
          crossings++;
        }
        for (float &d : s) d /= float(crossings);
        // The slope of the values at this point is the direction of the surface.
        float g[3] = {};
        for (int a = 0; a < 3; a++) for (int k = 0; k < 8; k++) {
          if (k >> a & 1) continue;
          float w = 1;
          for (int d = 0; d < 3; d++) if (d != a) w *= k >> d & 1 ? s[d] : 1 - s[d];
          g[a] += w * (q[k | 1 << a] - q[k]);
        }
        p.id[size_t(n)] = uint16_t(++p.count);
        out.pos.push_back(local.point({float(o.x * 8 - zero.x + x) + s[0], float(o.y * 8 - zero.y + y) + s[1], float(o.z * 8 - zero.z + z) + s[2]}));
        out.nrm.push_back(local.normal({g[0], g[1], g[2]}));
      }
    }
    steps.next();
  });

  size_t points = 0, quads = 0;
  std::vector<size_t> first(blocks.size());
  for (size_t i = 0; i < pieces.size(); i++) { pieces[i].base = uint32_t(points); first[i] = quads; points += pieces[i].count; quads += pieces[i].quads; }
  if (points > UINT32_MAX - 1 || quads * 6 > UINT32_MAX) throw std::runtime_error("This model is too large to show.");
  Mesh m;
  m.pos.resize(points);
  m.nrm.resize(points);
  m.idx.resize(quads * 6);
  std::vector<size_t> from(parts.size());
  for (size_t c = 1; c < parts.size(); c++) from[c] = from[c - 1] + parts[c - 1].pos.size();
  par(parts.size(), 1, [&](size_t c, size_t, size_t) {
    std::copy(parts[c].pos.begin(), parts[c].pos.end(), m.pos.begin() + ptrdiff_t(from[c]));
    std::copy(parts[c].nrm.begin(), parts[c].nrm.end(), m.nrm.begin() + ptrdiff_t(from[c]));
    parts[c] = {};
  });
  std::unordered_map<At, uint32_t, Hash> where;
  where.reserve(blocks.size());
  for (size_t i = 0; i < blocks.size(); i++) if (pieces[i].count) where[blocks[i]] = uint32_t(i);
  const bool flip = world.det() < 0;
  par(blocks.size(), kChunk, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++) {
      const Piece &p = pieces[i];
      if (!p.quads) continue;
      const At o = blocks[i];
      const Piece *near[8];  // this block and the ones before it
      for (int k = 0; k < 8; k++) {
        const auto f = k ? where.find({o.x - (k & 1), o.y - (k >> 1 & 1), o.z - (k >> 2)}) : where.end();
        near[k] = !k ? &p : f == where.end() ? nullptr : &pieces[f->second];
      }
      uint32_t *to = m.idx.data() + first[i] * 6;
      for (int a = 0; a < 3; a++) for (int n = 0; n < 512; n++) {
        if (!(p.edge[a][n / 64] >> (n % 64) & 1)) continue;
        const int at[3] = {n / 64, n / 8 % 8, n % 8}, u = (a + 1) % 3, w = (a + 2) % 3;
        uint32_t c[4];
        for (int k = 0; k < 4; k++) {
          int q[3] = {at[0], at[1], at[2]}, side = 0;
          q[u] -= k == 1 || k == 2; q[w] -= k >= 2;
          for (int d = 0; d < 3; d++) if (q[d] < 0) { q[d] = 7; side |= 1 << d; }
          const Piece *s = near[side];
          const uint16_t id = s ? s->id[size_t(q[0] * 64 + q[1] * 8 + q[2])] : 0;
          c[k] = id ? s->base + id - 1 : UINT32_MAX;
        }
        if (c[0] == UINT32_MAX || c[1] == UINT32_MAX || c[2] == UINT32_MAX || c[3] == UINT32_MAX) { std::fill(to, to + 6, 0u); to += 6; continue; }
        if ((p.in[n / 64] >> (n % 64) & 1) == flip) std::swap(c[1], c[3]);
        auto far = [&](uint32_t x, uint32_t y) { const Vec3 d = m.pos[x] - m.pos[y]; return dot(d, d); };
        const int s = far(c[0], c[2]) <= far(c[1], c[3]) ? 0 : 1;
        for (int k : {0, 1, 2, 0, 2, 3}) *to++ = c[(k + s) % 4];
      }
    }
  });
  return m;
}
}  // namespace

Model loadVDB(const std::string &path) {
  Mapped f(path);
  In in{f.data, f.data, f.data + f.size};
  if (f.size < 20 || in.get<int64_t>() != 0x56444220) throw std::runtime_error("This is not a valid OpenVDB file.");
  const uint32_t version = in.get<uint32_t>();
  if (version < 222) throw std::runtime_error("This OpenVDB file is too old to be read.");
  in.take(8);
  if (!in.get<uint8_t>()) throw std::runtime_error("This OpenVDB file has no list of its parts, so it can’t be read.");
  in.take(36);
  using Notes = std::map<std::string, std::string>;
  auto notes = [&] {
    Notes out;
    for (uint32_t n = in.get<uint32_t>(); n--;) { const std::string name = in.text(), kind = in.text(), value = in.text(); out[name] = value; }
    return out;
  };
  const Notes about = notes();
  struct Grid { std::string name, kind, parent; int64_t at, blocks, end; Notes notes; bool level = false; };
  std::vector<Grid> grids;
  bool points = false, vectors = false;
  for (int32_t n = in.get<int32_t>(); n-- > 0;) {
    Grid g;
    g.name = in.text(); g.kind = in.text(); g.parent = in.text();
    g.at = in.get<int64_t>(); g.blocks = in.get<int64_t>(); g.end = in.get<int64_t>();
    grids.push_back(g);
    // An instance only has its own place in space.
    in.go(g.end);
  }
  auto kindOf = [](const Grid &g, Kind &k) {
    std::string s = g.kind;
    const std::string half = "_HalfFloat";
    k = {};
    if (s.size() > half.size() && !s.compare(s.size() - half.size(), half.size(), half)) { k.half = true; s.resize(s.size() - half.size()); }
    if (s == "Tree_float_5_4_3") { k.number = Number::f32; k.size = 4; }
    else if (s == "Tree_double_5_4_3") { k.number = Number::f64; k.size = 8; }
    else if (s == "Tree_int32_5_4_3") { k.number = Number::i32; k.size = 4; }
    else if (s == "Tree_int64_5_4_3") { k.number = Number::i64; k.size = 8; }
    else return false;
    return true;
  };
  std::vector<Grid *> usable;
  for (Grid &g : grids) {
    Kind k;
    points |= g.kind.find("pt") != std::string::npos;
    vectors |= g.kind.find("vec3") != std::string::npos;
    if (!kindOf(g, k)) continue;
    in.go(g.at);
    in.take(4);
    g.notes = notes();
    g.level = g.notes["class"] == "level set";
    usable.push_back(&g);
  }
  if (usable.empty()) throw std::runtime_error(points ? "This OpenVDB file only has points, which can’t be shown yet." : vectors ? "This OpenVDB file only has directions, and no shape to show." : "This OpenVDB file has no volume to show.");
  // Simulations store many values for the same place. The shape is in the level sets, or else in the density.
  auto plain = [](const Grid *g) { return g->name.substr(0, g->name.find('\x1e')); };
  const bool levels = std::any_of(usable.begin(), usable.end(), [](Grid *g) { return g->level; });
  const bool density = std::any_of(usable.begin(), usable.end(), [&](Grid *g) { return plain(g) == "density"; });
  std::vector<Grid *> show;
  for (Grid *g : usable) if (levels ? g->level : density ? plain(g) == "density" : true) show.push_back(g);

  Model m;
  m.up = "y";
  for (const auto &[name, value] : about) if (name == "creator" && value.find("Blender") != std::string::npos) m.up = "z";
  m.materials.emplace_back();
  Origin origin;
  bool smoke = false;
  for (Grid *g : show) {
    if (!m.meshes.empty() && !levels && !density) break;  // any value will do, and one is enough
    in.go(g->at);
    Kind k;
    kindOf(*g, k);
    k.packing = in.get<uint32_t>();
    notes();
    const Mat4 world = readTransform(in);
    if (!g->parent.empty()) {
      const auto p = std::find_if(grids.begin(), grids.end(), [&](const Grid &x) { return x.name == g->parent; });
      if (p == grids.end() || !p->parent.empty() || !kindOf(*p, k)) throw damaged();
      in.go(p->at);
      k.packing = in.get<uint32_t>();
      notes();
      readTransform(in);
    }
    if (k.packing > 7) throw std::runtime_error("This OpenVDB file is packed in a way that can’t be read.");
    const Tree t = readTree(in, k);
    progress(0.4);
    float level = 0;
    bool solid = !g->level;
    if (solid) {
      float lo = INFINITY, hi = -INFINITY;
      for (float v : t.value) if (std::isfinite(v)) { lo = std::min(lo, v); hi = std::max(hi, v); }
      for (const std::vector<Node> *list : {&t.high, &t.low}) for (const Node &n : *list) for (size_t i = 0; i < n.flat.size(); i++)
        if (n.active[i / 64] >> (i % 64) & 1 && std::isfinite(n.flat[i])) hi = std::max(hi, n.flat[i]);
      if (t.background > 0 && lo < 0) solid = false;  // a level set without its name
      else level = std::max(0.f, t.background) + 0.1f * (hi - std::max(0.f, t.background));
      if (solid && !(hi > t.background)) continue;
    }
    At zero;
    Mesh x = surface(t, level, solid, world, zero);
    if (x.idx.empty()) continue;
    double p[3];
    for (int i = 0; i < 3; i++) p[i] = world.m[i] * zero.x + world.m[4 + i] * zero.y + world.m[8 + i] * zero.z + world.m[12 + i];
    origin.first(p[0], p[1], p[2]);
    const Vec3 move = origin(p[0], p[1], p[2]);
    if (dot(move, move) > 0) for (Vec3 &v : x.pos) v = v + move;
    smoke |= solid;
    x.layer = int(m.layers.size());
    m.layers.push_back({plain(g)});
    m.meshes.push_back(std::move(x));
  }
  if (m.meshes.empty()) throw std::runtime_error("This OpenVDB file has no volume to show.");
  if (smoke) m.notice = "Smoke is shown as a solid shape.";
  return m;
}
