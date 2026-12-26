// Point clouds: PCD, LAS, plain text and packed Gaussian splats.
#include "Parse.h"
#include "Parallel.h"
#include "Zip.h"

namespace {
/// Colors and gray values can be 0 to 1, 0 to 255 or 0 to 65535, and only the largest one tells which.
void light(Mesh &x, float top, bool curve = true) {
  const float scale = top <= 1 ? 1 : top <= 255 ? 255 : 65535;
  par(x.col.size(), 1 << 16, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++) for (size_t k = 0; k < 3; k++) { const float v = std::clamp(x.col[i][k] / scale, 0.f, 1.f); x.col[i][k] = curve ? srgbToLinear(v) : v; }
  });
}
/// Strength of the laser as gray. The range differs from scanner to scanner.
void gray(Mesh &x, float top) {
  par(x.col.size(), 1 << 16, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++) { const float v = srgbToLinear(0.25f + 0.75f * std::sqrt(std::clamp(x.col[i][0] / top, 0.f, 1.f))); x.col[i] = {v, v, v, 1}; }
  });
}
Model finish(Mesh &&x, const char *up) {
  if (x.pos.empty()) throw std::runtime_error("This file has no points to show.");
  if (x.pos.size() > UINT32_MAX - 1) throw std::runtime_error("This model is too large to show.");
  Model m;
  m.up = up;
  Material mat;
  mat.unlit = true;
  if (!x.col.empty()) { mat.base = {1, 1, 1, 1}; m.original = true; }
  m.materials.push_back(mat);
  x.points = true;
  x.idx.resize(x.pos.size());
  par(x.idx.size(), 1 << 16, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) x.idx[i] = uint32_t(i); });
  m.meshes.push_back(std::move(x));
  return m;
}
bool finite(double x, double y, double z) { return std::isfinite(x + y + z); }

/// LZF, the small packer that PCD uses.
std::vector<uint8_t> unpack(const uint8_t *p, size_t n, size_t size) {
  std::vector<uint8_t> out(size);
  size_t i = 0, o = 0;
  auto bad = [] { return std::runtime_error("This PCD file is damaged."); };
  while (i < n) {
    size_t c = p[i++];
    if (c < 32) {
      c++;
      if (i + c > n || o + c > size) throw bad();
      memcpy(&out[o], p + i, c);
      i += c; o += c;
      continue;
    }
    size_t len = c >> 5;
    if (len == 7) { if (i >= n) throw bad(); len += p[i++]; }
    if (i >= n) throw bad();
    const size_t back = ((c & 31) << 8 | p[i++]) + 1;
    len += 2;
    if (back > o || o + len > size) throw bad();
    for (; len--; o++) out[o] = out[o - back];
  }
  if (o != size) throw bad();
  return out;
}
}  // namespace

// MARK: PCD

Model loadPCD(const std::string &path) {
  Mapped f(path);
  const char *p = reinterpret_cast<const char *>(f.data), *end = p + f.size;
  struct Field { std::string name; size_t size = 4, count = 1, at = 0; char type = 'F'; };
  std::vector<Field> fields;
  double width = 0, height = 1, points = -1;
  std::string kind;
  while (p < end && kind.empty()) {
    const char *e = static_cast<const char *>(memchr(p, '\n', size_t(end - p)));
    if (!e || e - p > 100000) break;
    std::vector<std::string> w;
    for (const char *q = p; q < e;) {
      while (q < e && isspace(static_cast<unsigned char>(*q))) q++;
      const char *a = q;
      while (q < e && !isspace(static_cast<unsigned char>(*q))) q++;
      if (q > a) w.emplace_back(a, q);
    }
    p = e + 1;
    if (w.size() < 2) continue;
    if (w[0] == "FIELDS" || w[0] == "COLUMNS") for (size_t i = 1; i < w.size(); i++) { fields.emplace_back(); fields.back().name = w[i]; }
    for (size_t i = 0; i < fields.size() && i + 1 < w.size(); i++) {
      if (w[0] == "SIZE") fields[i].size = size_t(atoi(w[i + 1].c_str()));
      if (w[0] == "TYPE") fields[i].type = w[i + 1][0];
      if (w[0] == "COUNT") fields[i].count = size_t(std::max(0, atoi(w[i + 1].c_str())));
    }
    if (w[0] == "WIDTH") width = atof(w[1].c_str());
    if (w[0] == "HEIGHT") height = atof(w[1].c_str());
    if (w[0] == "POINTS") points = atof(w[1].c_str());
    if (w[0] == "DATA") kind = w[1];
  }
  if (points < 0) points = width * height;
  auto bad = [] { return std::runtime_error("This PCD file is damaged."); };
  if (kind.empty() || fields.empty() || !(points >= 1) || points > double(f.size) * 300) throw bad();
  const size_t n = size_t(points);
  size_t stride = 0;
  const Field *xyz[3] = {}, *rgb = nullptr, *strength = nullptr;
  for (Field &q : fields) {
    if ((q.size != 1 && q.size != 2 && q.size != 4 && q.size != 8) || q.count > 10000) throw bad();
    q.at = stride;
    stride += q.size * q.count;
    if (!q.count) continue;  // named in the file, but without a value
    for (int k = 0; k < 3; k++) if (q.name == std::string(1, "xyz"[k])) xyz[k] = &q;
    if ((q.name == "rgb" || q.name == "rgba") && q.size == 4) rgb = &q;
    if (q.name == "intensity") strength = &q;
  }
  if (!xyz[0] || !xyz[1] || !xyz[2]) throw std::runtime_error("This PCD file has no positions.");
  auto read = [](const uint8_t *b, const Field &q) -> double {
    auto as = [&]<class T>(T v) { memcpy(&v, b, sizeof v); return double(v); };
    if (q.type == 'F') return q.size == 8 ? as(double()) : q.size == 4 ? as(float()) : 0;
    if (q.type == 'U') return q.size == 1 ? as(uint8_t()) : q.size == 2 ? as(uint16_t()) : q.size == 4 ? as(uint32_t()) : as(uint64_t());
    return q.size == 1 ? as(int8_t()) : q.size == 2 ? as(int16_t()) : q.size == 4 ? as(int32_t()) : as(int64_t());
  };
  Mesh x;
  Origin origin;
  float top = 0;
  auto add = [&](double a, double b, double c, uint32_t packed, double s) {
    if (!finite(a, b, c)) return;
    origin.first(a, b, c);
    x.pos.push_back(origin(a, b, c));
    if (rgb) x.col.push_back({float(packed >> 16 & 255), float(packed >> 8 & 255), float(packed & 255), 1});
    else if (strength) { x.col.push_back({float(s), 0, 0, 1}); top = std::max(top, float(s)); }
  };
  if (kind == "ascii") {
    const std::string text(p, end);
    const char *q = text.c_str(), *stop = q + text.size();
    std::vector<double> row;
    std::vector<size_t> column;
    size_t total = 0;
    for (const Field &k : fields) { column.push_back(total); total += k.count; }
    auto of = [&](const Field *k) { return row[column[size_t(k - fields.data())]]; };
    for (size_t i = 0; i < n && q < stop; i++) {
      row.clear();
      while (q < stop && row.size() < total) {
        while (q < stop && isspace(static_cast<unsigned char>(*q))) q++;
        if (q >= stop) break;
        const char *from = q;
        row.push_back(digit(*q) || *q == '-' || *q == '.' ? number(q) : NAN);
        if (q == from || isalpha(static_cast<unsigned char>(*q))) while (q < stop && !isspace(static_cast<unsigned char>(*q))) q++;
      }
      if (row.size() < total) break;
      uint32_t packed = 0;
      if (rgb) { const double v = of(rgb); if (rgb->type == 'F') { const float w = float(v); memcpy(&packed, &w, 4); } else packed = uint32_t(int64_t(std::isfinite(v) ? v : 0)); }
      add(of(xyz[0]), of(xyz[1]), of(xyz[2]), packed, strength ? of(strength) : 0);
      if (i % 65536 == 0) progress(0.7 * double(i) / double(n));
    }
  } else {
    std::vector<uint8_t> unpacked;
    const uint8_t *data = reinterpret_cast<const uint8_t *>(p);
    size_t size = size_t(end - p);
    const bool columns = kind == "binary_compressed";
    if (columns) {
      Bytes b(data, size);
      const uint32_t in = b.le<uint32_t>(), out = b.le<uint32_t>();
      unpacked = unpack(b.take(in), in, out);
      data = unpacked.data();
      size = unpacked.size();
    } else if (kind != "binary") throw bad();
    if (size / stride < n) throw std::runtime_error("This PCD file is cut off.");
    auto at = [&](const Field &q, size_t i) { return data + (columns ? q.at * n + i * q.size * q.count : i * stride + q.at); };
    for (size_t i = 0; i < n; i++) {
      uint32_t packed = 0;
      if (rgb) memcpy(&packed, at(*rgb, i), 4);
      add(read(at(*xyz[0], i), *xyz[0]), read(at(*xyz[1], i), *xyz[1]), read(at(*xyz[2], i), *xyz[2]), packed, strength ? read(at(*strength, i), *strength) : 0);
      if (i % 65536 == 0) progress(0.7 * double(i) / double(n));
    }
  }
  if (rgb) light(x, 255);
  else if (strength && top > 0) gray(x, top);
  else x.col.clear();
  return finish(std::move(x), "z");
}

// MARK: LAS

Model loadLAS(const std::string &path) {
  Mapped f(path);
  auto bad = [] { return std::runtime_error("This LAS file is damaged."); };
  if (f.size < 227 || memcmp(f.data, "LASF", 4)) throw bad();
  auto get = [&]<class T>(size_t at, T v) { memcpy(&v, f.data + at, sizeof v); return v; };
  if (f.data[104] & 0xC0) throw std::runtime_error("Packed LAS files (LAZ) can’t be shown.");
  const size_t start = get(96, uint32_t()), record = get(105, uint16_t()), format = f.data[104];
  size_t n = get(107, uint32_t());
  if (f.data[25] >= 4 && f.size >= 375) if (const uint64_t more = get(247, uint64_t())) n = size_t(more);
  const double sx = get(131, double()), sy = get(139, double()), sz = get(147, double()), ox = get(155, double()), oy = get(163, double()), oz = get(171, double());
  static const size_t colorAt[] = {0, 0, 20, 28, 0, 28, 0, 30, 30, 0, 30};
  if (format > 10 || record < 20 || start >= f.size || !finite(sx, sy, sz)) throw bad();
  const size_t rgb = colorAt[format];
  if (rgb && record < rgb + 6) throw bad();
  if ((f.size - start) / record < n) throw std::runtime_error("This LAS file is cut off.");
  if (!n) throw std::runtime_error("This file has no points to show.");
  if (n > UINT32_MAX - 1) throw std::runtime_error("This model is too large to show.");
  Origin origin;
  origin.first(get(start, int32_t()) * sx + ox, get(start + 4, int32_t()) * sy + oy, get(start + 8, int32_t()) * sz + oz);
  // Straight into the final form: three floats and a color of four half floats. First that color holds the numbers of the file.
  struct Point { float x, y, z; uint16_t color[4]; };
  static_assert(sizeof(Point) == 20);
  Mesh x;
  x.points = true;
  { memory::Result here; x.packed.bytes.resize(n * sizeof(Point)); }
  Point *P = reinterpret_cast<Point *>(x.packed.bytes.data());
  constexpr size_t kChunk = 1 << 14;
  struct Sum { uint16_t top = 0; Vec3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY}; };
  std::vector<Sum> sums((n + kChunk - 1) / kChunk);
  std::atomic<bool> failed{false};
  Steps steps(0, 0.8, sums.size());
  par(n, kChunk, [&](size_t c, size_t b, size_t e) {
    static thread_local std::vector<uint8_t> room;
    room.resize((e - b) * record);
    try { f.copy(start + b * record, room.size(), room.data()); } catch (...) { failed = true; return; }
    const uint8_t *r = room.data();
    Sum s;
    for (size_t i = b; i < e; i++, r += record) {
      int32_t p[3];
      uint16_t k[3] = {};
      memcpy(p, r, 12);
      memcpy(k, rgb ? r + rgb : r + 12, rgb ? 6 : 2);
      const Vec3 v = origin(p[0] * sx + ox, p[1] * sy + oy, p[2] * sz + oz);
      P[i] = {v.x, v.y, v.z, {k[0], k[1], k[2], 0}};
      s.top = std::max({s.top, k[0], k[1], k[2]});
      s.lo = {std::min(s.lo.x, v.x), std::min(s.lo.y, v.y), std::min(s.lo.z, v.z)};
      s.hi = {std::max(s.hi.x, v.x), std::max(s.hi.y, v.y), std::max(s.hi.z, v.z)};
    }
    sums[c] = s;
    steps.next();
  });
  if (failed) throw std::runtime_error("The file can’t be read.");
  uint16_t top = 0;
  Packed &out = x.packed;
  for (const Sum &s : sums) {
    top = std::max(top, s.top);
    out.lo = {std::min(out.lo.x, s.lo.x), std::min(out.lo.y, s.lo.y), std::min(out.lo.z, s.lo.z)};
    out.hi = {std::max(out.hi.x, s.hi.x), std::max(out.hi.y, s.hi.y), std::max(out.hi.z, s.hi.z)};
  }
  // Every possible number of the file has its color ready.
  std::vector<_Float16> table(65536);
  par(table.size(), 4096, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++)
      table[i] = _Float16(rgb ? srgbToLinear(std::min(1.f, float(i) / (top <= 255 ? 255.f : 65535.f))) : srgbToLinear(0.25f + 0.75f * std::sqrt(std::min(1.f, float(i) / float(std::max<uint16_t>(top, 1))))));
  });
  if (top) par(n, kChunk, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++) {
      uint16_t *c = P[i].color;
      const _Float16 k[4] = {table[c[0]], table[c[rgb ? 1 : 0]], table[c[rgb ? 2 : 0]], 1};
      memcpy(c, k, 8);
    }
  });
  out.count = n;
  out.stride = sizeof(Point);
  out.col = top > 0 ? 12 : 0;
  out.half = true;
  Model m;
  m.up = "z";
  Material mat;
  mat.unlit = true;
  if (top) { mat.base = {1, 1, 1, 1}; m.original = true; }
  m.materials.push_back(mat);
  m.meshes.push_back(std::move(x));
  return m;
}

// MARK: Text

/// XYZ, PTS and PTX: one point per line, then the strength, the color or both.
Model loadXYZ(const std::string &path) {
  Mapped f(path);
  const std::string text(reinterpret_cast<const char *>(f.data), f.size);
  const char *p = text.c_str(), *end = p + text.size();
  std::string kind = path.substr(path.find_last_of('.') + 1);
  for (char &c : kind) c = char(tolower(c));
  double row[16];
  size_t n = 0, lines = 0;
  auto read = [&] {  // numbers at the start of the next line
    n = 0;
    while (p < end && *p != '\n') {
      while (p < end && (*p == ' ' || *p == '\t' || *p == ',' || *p == ';' || *p == '\r')) p++;
      const char *q = p;
      if (p < end && (digit(*p) || *p == '-' || *p == '+' || *p == '.')) { const double v = number(p); if (p > q && n < 16) row[n++] = v; }
      if (p == q) { while (p < end && *p != '\n') p++; break; }
    }
    if (p < end) p++;
    if (++lines % 65536 == 0) progress(0.7 * double(p - text.c_str()) / double(text.size()));
  };
  Mesh x;
  Origin origin;
  float top = 0;
  bool below = false;
  size_t layout = 0;
  Mat4 t;
  auto add = [&] {
    if (!layout) layout = n;
    if (n < layout) return;  // every point has the same numbers
    const double a = t.m[0] * row[0] + t.m[4] * row[1] + t.m[8] * row[2] + t.m[12], b = t.m[1] * row[0] + t.m[5] * row[1] + t.m[9] * row[2] + t.m[13],
                 c = t.m[2] * row[0] + t.m[6] * row[1] + t.m[10] * row[2] + t.m[14];
    if (!finite(a, b, c)) return;
    origin.first(a, b, c);
    x.pos.push_back(origin(a, b, c));
    const size_t at = layout == 6 || layout == 9 ? 3 : layout >= 7 ? 4 : 0;
    if (at) x.col.push_back({float(row[at]), float(row[at + 1]), float(row[at + 2]), 1});
    else if (layout >= 4) x.col.push_back({float(row[3]), 0, 0, 1});
    if (!x.col.empty()) for (size_t k = 0; k < 3; k++) { top = std::max(top, x.col.back()[k]); below |= x.col.back()[k] < 0; }
  };
  if (kind == "ptx") {
    // Every scan starts with its size and its place.
    while (p < end) {
      read();
      const double across = n == 1 ? row[0] : 0;
      read();
      const double along = n == 1 ? row[0] : 0;
      if (across < 1 || along < 1) break;
      for (int i = 0; i < 4; i++) read();
      for (int i = 0; i < 4; i++) { read(); if (n < 4) throw std::runtime_error("This PTX file is damaged."); std::copy_n(row, 4, t.m + i * 4); }
      for (double left = across * along; left > 0 && p < end; left--) { read(); if (n >= 3 && (row[0] || row[1] || row[2])) add(); }  // zero: the laser hit nothing
    }
  } else while (p < end) { read(); if (n >= 3) add(); }
  const bool shades = layout >= 6;
  if (x.col.size() != x.pos.size() || below || !(top > 0)) x.col.clear();  // negative numbers are directions and not colors
  else if (shades) light(x, top);
  else gray(x, top);
  return finish(std::move(x), "z");
}

// MARK: Splats

Model loadSplat(const std::string &path) {
  Mapped f(path);
  Mesh x;
  if (isGzip(f.data, f.size)) {  // SPZ
    const std::vector<uint8_t> all = gunzip(f.data, f.size);
    Bytes b(all.data(), all.size());
    const uint32_t magic = b.le<uint32_t>(), version = b.le<uint32_t>(), n = b.le<uint32_t>();
    b.le<uint8_t>();
    const int bits = b.le<uint8_t>();
    b.take(2);
    if (magic != 0x5053474E || version < 1 || bits > 24) throw std::runtime_error("This SPZ file is damaged.");
    if (version > 3) throw std::runtime_error("This SPZ file is newer than this app.");
    const uint8_t *pos = b.take(size_t(n) * (version == 1 ? 6 : 9)), *alpha = b.take(n), *color = b.take(size_t(n) * 3);
    for (size_t i = 0; i < n; i++) {
      if (alpha[i] < 13) continue;
      float v[3];
      for (size_t k = 0; k < 3; k++) {
        if (version == 1) { __fp16 h; memcpy(&h, pos + (i * 3 + k) * 2, 2); v[k] = h; continue; }
        const uint8_t *q = pos + (i * 3 + k) * 3;
        v[k] = float(int32_t(uint32_t(q[0]) << 8 | uint32_t(q[1]) << 16 | uint32_t(q[2]) << 24) >> 8) / float(1 << bits);
      }
      x.pos.push_back({v[0], v[1], v[2]});
      std::array<float, 4> c{0, 0, 0, 1};
      for (size_t k = 0; k < 3; k++) c[k] = 0.5f + 0.28209479f * (color[i * 3 + k] / 255.f - 0.5f) / 0.15f;
      x.col.push_back(c);
    }
    light(x, 1);
  } else {
    if (f.size % 32) throw std::runtime_error("This splat file is damaged.");
    for (size_t i = 0; i < f.size; i += 32) {
      const uint8_t *r = f.data + i;
      float v[3];
      memcpy(v, r, 12);
      if (r[27] < 13 || !finite(v[0], v[1], v[2])) continue;
      x.pos.push_back({v[0], v[1], v[2]});
      x.col.push_back({float(r[24]), float(r[25]), float(r[26]), 1});
    }
    light(x, 255);
  }
  Model m = finish(std::move(x), "y");
  m.notice = "Gaussian splat shown as points.";
  return m;
}
