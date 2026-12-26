// Plasticity documents: a small header, JSON and one binary block, much like GLB.
// The solids are Parasolid data, but the triangles Plasticity last drew are stored next to them.
#include "Model.h"
#include <cctype>
#include <cstdlib>
#include <string_view>

namespace {
[[noreturn]] void damaged() { throw std::runtime_error("This Plasticity file is damaged."); }

struct Json {
  enum Kind { null, boolean, number, string, array, object } kind = null;
  double n = 0;
  std::string s;
  std::vector<Json> items;
  std::vector<std::string> keys;  // objects: keys[i] belongs to items[i]

  const Json *find(std::string_view key) const {
    for (size_t i = 0; i < keys.size(); i++) if (keys[i] == key) return &items[i];
    return nullptr;
  }
  const Json &operator[](std::string_view key) const { static const Json none; const Json *j = find(key); return j ? *j : none; }
  const Json &operator[](size_t i) const { static const Json none; return i < items.size() ? items[i] : none; }
  double num(double fallback) const { return kind == number ? n : fallback; }
  // Position in another list, or -1.
  long index() const { return kind == number && n >= 0 && n < 1e9 ? long(n) : -1; }
  bool yes() const { return kind == boolean && n != 0; }
};

struct Parser {
  const char *p, *end;
  int depth = 0;
  void space() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
  bool take(char c) { space(); if (p < end && *p == c) { p++; return true; } return false; }
  std::string text() {
    std::string o;
    while (p < end && *p != '"') {
      if (*p != '\\') { o += *p++; continue; }
      if (++p >= end) damaged();
      char c = *p++;
      if (c != 'u') { o += c == 'n' || c == 't' || c == 'r' ? ' ' : c; continue; }
      if (end - p < 4) damaged();
      unsigned u = unsigned(strtoul(std::string(p, 4).c_str(), nullptr, 16));
      p += 4;
      if (u < 0x80) o += char(u);
      else if (u < 0x800) { o += char(0xC0 | u >> 6); o += char(0x80 | (u & 63)); }
      else if (u < 0xD800 || u > 0xDFFF) { o += char(0xE0 | u >> 12); o += char(0x80 | (u >> 6 & 63)); o += char(0x80 | (u & 63)); }
    }
    if (p++ >= end) damaged();
    return o;
  }
  Json value() {
    if (++depth > 64) damaged();
    Json j;
    space();
    if (p >= end) damaged();
    if (take('{')) {
      j.kind = Json::object;
      if (!take('}')) do {
        if (!take('"')) damaged();
        j.keys.push_back(text());
        if (!take(':')) damaged();
        j.items.push_back(value());
      } while (take(','));
      else { depth--; return j; }
      if (!take('}')) damaged();
    } else if (take('[')) {
      j.kind = Json::array;
      if (take(']')) { depth--; return j; }
      do j.items.push_back(value()); while (take(','));
      if (!take(']')) damaged();
    } else if (take('"')) {
      j.kind = Json::string;
      j.s = text();
    } else {
      std::string word;
      while (p < end && (isalnum(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.')) word += *p++;
      if (word == "true" || word == "false") { j.kind = Json::boolean; j.n = word == "true"; }
      else if (word != "null") {
        char *stop;
        j.kind = Json::number;
        j.n = strtod(word.c_str(), &stop);
        if (word.empty() || *stop) damaged();
      }
    }
    depth--;
    return j;
  }
};

struct View { const uint8_t *data; size_t size; };
}  // namespace

Model loadPlasticity(const std::string &path) {
  Mapped f(path);
  uint32_t length;
  if (f.size < 34 || memcmp(f.data, "plasticity", 10) || memcmp(f.data + 22, "JSON", 4)) throw std::runtime_error("This is not a valid Plasticity file.");
  memcpy(&length, f.data + 18, 4);
  if (length > f.size - 34) damaged();
  const char *text = reinterpret_cast<const char *>(f.data) + 26;
  const Json doc = Parser{text, text + length}.value();
  const uint8_t *bin = f.data + 34 + length;
  const size_t binSize = f.size - 34 - length;
  progress(0.1);

  auto view = [&](const Json &ref) -> View {
    const Json &v = doc["bufferViews"][size_t(ref.index())];
    double at = v["byteOffset"].num(0), size = v["byteLength"].num(-1);
    if (at < 0 || size < 0 || at + size > double(binSize)) damaged();
    return {bin + size_t(at), size_t(size)};
  };

  Model m;
  m.up = "z";
  m.metersPerUnit = 1;
  for (const Json &g : doc["materials"].items) {
    const Json &pbr = g["pbrMetallicRoughness"];
    Material x;
    x.name = g["name"].s;
    for (size_t k = 0; k < 4; k++) x.base[k] = float(pbr["baseColorFactor"][k].num(k == 3 ? 1 : 0.8));
    x.metallic = float(pbr["metallicFactor"].num(0));
    x.roughness = float(pbr["roughnessFactor"].num(0.5));
    // Glass: approximated with plain transparency.
    double glass = g["transmissionFactor"].num(0);
    if (glass > 0) x.base[3] *= float(1 - 0.75 * std::min(glass, 1.0));
    if (x.base[3] < 0.999f) x.alpha = "blend";
    m.materials.push_back(x);
  }
  const int plain = int(m.materials.size());
  m.materials.push_back({});

  // Each solid is read once. Instances only place it again.
  std::vector<Mesh> meshes;
  for (const Json &g : doc["meshes"].items) {
    Mesh x;
    for (const Json &p : g["primitives"].items) {
      if (p["mode"].num(4) != 4) continue;
      const Json &a = p["attributes"];
      View pos = view(a["POSITION"]), idx = view(p["indices"]);
      const bool wide = doc["bufferViews"][size_t(p["indices"].index())]["type"].s != "uint16";
      const size_t n = pos.size / 12, count = idx.size / (wide ? 4 : 2) / 3 * 3, base = x.pos.size();
      x.pos.resize(base + n);
      memcpy(static_cast<void *>(x.pos.data() + base), pos.data, n * 12);
      if (a.find("NORMAL")) {
        View nrm = view(a["NORMAL"]);
        const size_t each = n ? nrm.size / (n * 3) : 0;  // bytes per number
        x.nrm.resize(base + n);
        for (size_t i = 0; i < n * 3; i++) {
          float v = 0;
          if (each == 4) memcpy(&v, nrm.data + i * 4, 4);
          else if (each == 2) { int16_t s; memcpy(&s, nrm.data + i * 2, 2); v = float(s) / 32767; }
          else if (each == 1) v = float(int8_t(nrm.data[i])) / 127;
          reinterpret_cast<float *>(x.nrm.data() + base)[i] = v;
        }
        if (each != 4 && each != 2 && each != 1) x.nrm.clear();
      }
      for (size_t i = 0; i < count; i++) {
        uint32_t k = 0;
        memcpy(&k, idx.data + i * (wide ? 4 : 2), wide ? 4 : 2);
        if (k >= n) damaged();
        x.idx.push_back(uint32_t(base) + k);
      }
    }
    meshes.push_back(std::move(x));
  }
  progress(0.4);

  const Json &nodes = doc["nodes"];
  std::vector<char> child(nodes.items.size());
  for (const Json &g : doc["groups"].items)
    for (const Json &c : g["children"].items) if (size_t(c.index()) < child.size()) child[size_t(c.index())] = 1;

  size_t visits = 0;
  auto place = [&](auto &self, long at, Mat4 t, long material, int layer, bool target, int depth) -> void {
    const Json &node = nodes[size_t(at)];
    if (at < 0 || depth > 32 || ++visits > 1000000) return;
    if (const Json &x = node["transform"]; x.items.size() == 16) {
      Mat4 local;
      for (size_t i = 0; i < 16; i++) local.m[i] = x[i].num(0);
      t = t * local;
    }
    // An instance is one row, named after itself and not after its source.
    if (!target) { m.layers.push_back({node["name"].s, layer, node["hidden"].yes() || node["invisible"].yes()}); layer = int(m.layers.size()) - 1; }
    if (material < 0) material = node["material"].index();
    if (long i = node["item"].index(); i >= 0) {
      for (const Json &lod : doc["items"][size_t(i)]["lods"].items) {
        size_t k = size_t(lod["mesh"].index());
        if (k >= meshes.size() || meshes[k].idx.empty()) continue;
        Mesh copy;
        copy.layer = layer;
        copy.material = material >= 0 && material < plain ? int(material) : plain;
        m.original |= copy.material != plain;
        append(copy, meshes[k], t);
        m.meshes.push_back(std::move(copy));
        break;  // the first level has the most detail
      }
    }
    if (long g = node["group"].index(); g >= 0)
      for (const Json &c : doc["groups"][size_t(g)]["children"].items) self(self, c.index(), t, material, layer, false, depth + 1);
    if (long e = node["empty"].index(); e >= 0)
      if (const Json &x = doc["empties"][size_t(e)]; x["type"].s == "Instance") self(self, x["node"].index(), t, material, layer, true, depth + 1);
  };
  for (size_t i = 0; i < nodes.items.size(); i++) if (!child[i]) place(place, long(i), {}, -1, -1, false, 0);
  progress(0.7);
  if (m.meshes.empty()) throw std::runtime_error("This Plasticity file has no solids.");
  return m;
}
