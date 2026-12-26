#include "Parallel.h"
#include <sstream>
#include <string_view>

namespace {
enum T { I8, U8, I16, U16, I32, U32, F32, F64, Bad };
const int kSize[] = {1, 1, 2, 2, 4, 4, 4, 8, 0};
T typeOf(const std::string &s) {
  if (s == "char" || s == "int8") return I8;
  if (s == "uchar" || s == "uint8") return U8;
  if (s == "short" || s == "int16") return I16;
  if (s == "ushort" || s == "uint16") return U16;
  if (s == "int" || s == "int32") return I32;
  if (s == "uint" || s == "uint32") return U32;
  if (s == "float" || s == "float32") return F32;
  if (s == "double" || s == "float64") return F64;
  return Bad;
}
struct Prop { std::string name; T type = Bad, count = Bad; };
struct Element { std::string name; size_t n = 0; std::vector<Prop> props; };
struct Reader {
  const char *p, *end;
  bool ascii, swap;
  double get(T t) {
    if (ascii) {
      while (p < end && isspace((unsigned char)*p)) p++;
      if (p >= end) throw std::runtime_error("This PLY file is cut off.");
      const char *b = p;
      double v = number(p);
      if (p == b) throw std::runtime_error("This PLY file is damaged.");
      return v;
    }
    int s = kSize[t];
    if (end - p < s) throw std::runtime_error("This PLY file is cut off.");
    uint8_t b[8];
    for (int i = 0; i < s; i++) b[i] = uint8_t(p[swap ? s - 1 - i : i]);
    p += s;
    switch (t) {
      case I8: return int8_t(b[0]);
      case U8: return b[0];
      case I16: { int16_t v; memcpy(&v, b, 2); return v; }
      case U16: { uint16_t v; memcpy(&v, b, 2); return v; }
      case I32: { int32_t v; memcpy(&v, b, 4); return v; }
      case U32: { uint32_t v; memcpy(&v, b, 4); return v; }
      case F32: { float v; memcpy(&v, b, 4); return v; }
      case F64: { double v; memcpy(&v, b, 8); return v; }
      default: return 0;
    }
  }
};

constexpr size_t kChunk = 1 << 15;

// Bytes of one item. 0 when they differ because of a list, unless it is the one list the caller asks for.
size_t fixedSize(const Element &e, const Prop *list) {
  size_t n = 0;
  for (const Prop &p : e.props) { if (p.count == Bad) n += size_t(kSize[p.type]); else if (&p != list) return 0; }
  return n;
}

// The usual faces, on all cores: a byte with the corner count, then the corners as 32-bit numbers.
// Leaves everything else to the slow way.
bool readFaces(const Element &e, Reader &r, Mesh &mesh) {
  const Prop *list = nullptr;
  size_t before = 0;
  for (const Prop &p : e.props) {
    if (p.name == "vertex_indices" || p.name == "vertex_index") { list = &p; break; }
    if (p.count != Bad) return false;
    before += size_t(kSize[p.type]);
  }
  if (!list || kSize[list->count] != 1 || kSize[list->type] != 4 || list->type == F32 || !mesh.idx.empty()) return false;
  for (const Prop &p : e.props) if (&p != list && p.count != Bad) return false;
  const size_t rest = fixedSize(e, list), room = size_t(r.end - r.p), chunks = (e.n + kChunk - 1) / kChunk;
  // Where every chunk starts, in bytes and in triangles.
  std::vector<size_t> at(chunks + 1), tri(chunks + 1);
  const size_t three = rest + 13;
  std::atomic<bool> mixed{room / three < e.n};
  if (!mixed) par(e.n, kChunk, [&](size_t, size_t b, size_t z) {
    uint8_t other = 0;
    for (size_t i = b; i < z; i++) other |= uint8_t(r.p[i * three + before]) ^ 3;
    if (other) mixed = true;
  });
  if (!mixed) for (size_t c = 0; c <= chunks; c++) { tri[c] = std::min(e.n, c * kChunk); at[c] = tri[c] * three; }
  else {
    size_t p = 0, t = 0;
    for (size_t i = 0; i < e.n; i++) {
      if (i % kChunk == 0) { at[i / kChunk] = p; tri[i / kChunk] = t; }
      if (p + before >= room) return false;
      const size_t c = uint8_t(r.p[p + before]);
      p += rest + 1 + c * 4;
      t += c > 2 ? c - 2 : 0;
      if (p > room) return false;
    }
    at[chunks] = p; tri[chunks] = t;
  }
  if (tri[chunks] > 150000000) throw std::runtime_error("This model is too large to show.");
  const size_t n = mesh.pos.size();
  { memory::Result here; mesh.idx.resize(tri[chunks] * 3); }
  std::atomic<bool> bad{false};
  Steps steps(0.4, 0.7, std::max<size_t>(chunks, 1));
  par(e.n, kChunk, [&](size_t c, size_t b, size_t z) {
    const char *p = r.p + at[c];
    uint32_t *out = mesh.idx.data() + tri[c] * 3, v[255], top = 0;
    for (size_t i = b; i < z; i++) {
      const size_t k = uint8_t(p[before]);
      memcpy(v, p + before + 1, k * 4);
      for (size_t j = 0; j < k; j++) top = std::max(top, v[j]);
      for (size_t j = 2; j < k; j++) { *out++ = v[0]; *out++ = v[j - 1]; *out++ = v[j]; }
      p += rest + 1 + k * 4;
    }
    if (top >= n) bad = true;
    steps.next();
  });
  if (bad) { mesh.idx.clear(); return false; }
  r.p += at[chunks];
  return true;
}
}  // namespace

Model loadPLY(const std::string &path) {
  Mapped f(path);
  std::string_view text(reinterpret_cast<const char *>(f.data), f.size);
  size_t h = text.find("end_header");
  if (text.compare(0, 3, "ply") != 0 || h == std::string::npos) throw std::runtime_error("This is not a valid PLY file.");
  size_t body = text.find('\n', h);
  if (body == std::string::npos) throw std::runtime_error("This PLY file is cut off.");
  std::istringstream in(std::string(text.substr(0, h)));
  std::string line, format;
  std::vector<Element> elements;
  while (std::getline(in, line)) {
    std::istringstream l(line);
    std::string w;
    l >> w;
    if (w == "format") l >> format;
    else if (w == "element") { Element e; l >> e.name >> e.n; elements.push_back(e); }
    else if (w == "property" && !elements.empty()) {
      Prop p;
      l >> w;
      if (w == "list") { std::string c, t; l >> c >> t >> p.name; p.count = typeOf(c); p.type = typeOf(t); }
      else { p.type = typeOf(w); l >> p.name; }
      if (p.type == Bad) throw std::runtime_error("This PLY file uses an unknown data type.");
      elements.back().props.push_back(p);
    }
  }
  std::string copy;
  if (format == "ascii") text = copy = text;  // numbers need an end
  Reader r{text.data() + body + 1, text.data() + text.size(), format == "ascii", format == "binary_big_endian"};
  Model m;
  m.up = "z";
  Material mat;
  Mesh mesh;
  bool splat = false;
  Origin origin;
  for (Element &e : elements) {
    if (e.props.empty()) continue;
    if (e.n > f.size) throw std::runtime_error("This PLY file is damaged.");
    if (e.name == "vertex") {
      // A second list would not fit the normals, colors and faces of the first one.
      if (!mesh.pos.empty()) throw std::runtime_error("This PLY file is damaged.");
      enum Slot { X, Y, Z, NX, NY, NZ, R, G, B, A, U, V, D0, D1, D2, None };
      std::vector<Slot> slots;
      std::vector<float> scale;
      bool has[None + 1] = {};
      for (Prop &p : e.props) {
        const std::string &n = p.name;
        Slot s = n == "x" ? X : n == "y" ? Y : n == "z" ? Z : n == "nx" ? NX : n == "ny" ? NY : n == "nz" ? NZ
               : (n == "red" || n == "r" || n == "diffuse_red") ? R : (n == "green" || n == "g" || n == "diffuse_green") ? G
               : (n == "blue" || n == "b" || n == "diffuse_blue") ? B : (n == "alpha" || n == "a") ? A
               : (n == "s" || n == "u" || n == "texture_u") ? U : (n == "t" || n == "v" || n == "texture_v") ? V
               : n == "f_dc_0" ? D0 : n == "f_dc_1" ? D1 : n == "f_dc_2" ? D2 : None;
        slots.push_back(s);
        scale.push_back(p.type == U8 ? 1 / 255.f : p.type == U16 ? 1 / 65535.f : 1);
        has[s] = true;
      }
      if (!has[X] || !has[Y] || !has[Z]) throw std::runtime_error("This PLY file has no positions.");
      splat = has[D0] && has[D1] && has[D2];
      bool color = (has[R] && has[G] && has[B]) || splat;
      mesh.pos.resize(e.n);
      if (has[NX] && has[NY] && has[NZ] && !splat) mesh.nrm.resize(e.n);
      if (has[U] && has[V]) mesh.uv[0].resize(e.n);
      if (color) { mesh.col.resize(e.n); m.original = true; }
      auto read = [&](Reader &r, size_t i) {
        float v[None + 1] = {};
        double at[3] = {};
        for (size_t k = 0; k < slots.size(); k++) {
          if (e.props[k].count != Bad) { size_t c = size_t(r.get(e.props[k].count)); while (c--) r.get(e.props[k].type); continue; }
          double d = r.get(e.props[k].type);
          if (slots[k] <= Z) at[slots[k]] = d;
          v[slots[k]] = float(d) * (slots[k] >= R && slots[k] <= A ? scale[k] : 1);
        }
        if (!origin.set && std::isfinite(at[0] + at[1] + at[2])) origin.first(at[0], at[1], at[2]);
        mesh.pos[i] = origin(at[0], at[1], at[2]);
        if (!mesh.nrm.empty()) mesh.nrm[i] = {v[NX], v[NY], v[NZ]};
        if (!mesh.uv[0].empty()) mesh.uv[0][i] = {v[U], 1 - v[V]};
        if (splat) for (int k = 0; k < 3; k++) v[R + k] = std::min(1.f, std::max(0.f, 0.5f + 0.28209479f * v[D0 + k]));
        if (color) mesh.col[i] = {srgbToLinear(v[R]), srgbToLinear(v[G]), srgbToLinear(v[B]), 1};
      };
      size_t i = 0;
      const size_t each = r.ascii ? 0 : fixedSize(e, nullptr);
      // One by one up to the first real position, which becomes the origin. Then on all cores if every vertex has the same size.
      for (; i < e.n && !(each && origin.set); i++) {
        read(r, i);
        if (i % 65536 == 0) progress(0.7 * double(i) / double(e.n));
      }
      if (i < e.n) {
        if (size_t(r.end - r.p) / each < e.n - i) throw std::runtime_error("This PLY file is cut off.");
        const size_t from = i;
        Steps steps(0, 0.4, (e.n - from) / kChunk + 1);
        par(e.n - from, kChunk, [&](size_t, size_t b, size_t z) {
          Reader mine{r.p + b * each, r.end, false, r.swap};
          for (size_t k = b; k < z; k++) read(mine, from + k);
          steps.next();
        });
        r.p += (e.n - from) * each;
      }
    } else {
      bool faces = e.name == "face" || e.name == "tristrips";
      if (e.name == "face" && !r.ascii && !r.swap && readFaces(e, r, mesh)) continue;
      std::vector<uint32_t> poly;
      for (size_t i = 0; i < e.n; i++)
        for (Prop &p : e.props) {
          if (p.count == Bad) { r.get(p.type); continue; }
          double cd = r.get(p.count);
          if (cd < 0) throw std::runtime_error("This PLY file is damaged.");
          size_t c = size_t(cd);
          bool use = faces && (p.name == "vertex_indices" || p.name == "vertex_index");
          poly.clear();
          for (size_t k = 0; k < c; k++) { double d = r.get(p.type); if (use) poly.push_back(d < 0 ? UINT32_MAX : uint32_t(d)); }
          if (!use) continue;
          auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
            size_t n = mesh.pos.size();
            if (a < n && b < n && c < n) { mesh.idx.push_back(a); mesh.idx.push_back(b); mesh.idx.push_back(c); }
          };
          if (e.name == "tristrips") {
            for (size_t k = 0, run = 0; k < poly.size(); k++, run++) {
              if (poly[k] == UINT32_MAX) { run = size_t(-1); continue; }
              if (run >= 2) run % 2 ? tri(poly[k - 1], poly[k - 2], poly[k]) : tri(poly[k - 2], poly[k - 1], poly[k]);
            }
          } else for (size_t k = 2; k < poly.size(); k++) tri(poly[0], poly[k - 1], poly[k]);
        }
    }
  }
  if (mesh.pos.empty()) throw std::runtime_error("This PLY file has no geometry.");
  if (m.original) mat.base = {1, 1, 1, 1};
  if (mesh.idx.empty()) {
    mesh.points = true;
    mesh.nrm.clear();
    mat.unlit = true;
    mesh.idx.resize(mesh.pos.size());
    for (size_t i = 0; i < mesh.idx.size(); i++) mesh.idx[i] = uint32_t(i);
    if (splat) m.notice = "Gaussian splat shown as points.";
  }
  m.materials.push_back(mat);
  m.meshes.push_back(std::move(mesh));
  return m;
}
