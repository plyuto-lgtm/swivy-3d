#include "Model.h"
#include "../Vendor/src/miniz/miniz.h"
#include "../Vendor/src/pugixml/pugixml.hpp"
#include <algorithm>
#include <memory>
#include <functional>
#include <set>
#include <unordered_map>

namespace {
struct Zip {
  mz_zip_archive z{};
  explicit Zip(const std::string &p) {
    if (!mz_zip_reader_init_file(&z, p.c_str(), 0)) throw std::runtime_error("This 3MF file is damaged.");
  }
  ~Zip() { mz_zip_reader_end(&z); }
  bool read(std::string name, std::vector<uint8_t> &out) {
    while (!name.empty() && name[0] == '/') name.erase(0, 1);
    int i = mz_zip_reader_locate_file(&z, name.c_str(), nullptr, 0);
    mz_zip_archive_file_stat st;
    if (i < 0 || !mz_zip_reader_file_stat(&z, mz_uint(i), &st)) return false;
    if (st.m_uncomp_size > (3ull << 30)) throw std::runtime_error("This model is too large to show.");
    out.resize(size_t(st.m_uncomp_size));
    return mz_zip_reader_extract_to_mem(&z, mz_uint(i), out.data(), out.size(), 0);
  }
};

// Elements may carry any namespace prefix, so compare local names.
const char *local(const char *n) { const char *c = strrchr(n, ':'); return c ? c + 1 : n; }
bool is(pugi::xml_node n, const char *name) { return !strcmp(local(n.name()), name); }
pugi::xml_node child(pugi::xml_node n, const char *name) { for (auto c : n.children()) if (is(c, name)) return c; return {}; }
const char *attr(pugi::xml_node n, const char *name) { for (auto a : n.attributes()) if (!strcmp(local(a.name()), name)) return a.value(); return ""; }

std::array<float, 4> parseColor(const std::string &s) {
  unsigned r = 204, g = 204, b = 204, a = 255;
  if (s.size() >= 7) sscanf(s.c_str(), s.size() >= 9 ? "#%2x%2x%2x%2x" : "#%2x%2x%2x", &r, &g, &b, &a);
  return {srgbToLinear(r / 255.f), srgbToLinear(g / 255.f), srgbToLinear(b / 255.f), a / 255.f};
}
Mat4 parseTransform(const char *s) {
  Mat4 t;
  double v[12];
  const char *p = s;
  for (int i = 0; i < 12; i++) { char *e; v[i] = strtod(p, &e); if (e == p) return t; p = e; }
  for (int r = 0; r < 4; r++) for (int c = 0; c < 3; c++) t.m[r * 4 + c] = v[r * 3 + c];
  return t;
}
}  // namespace

Model load3MF(const std::string &path) {
  Zip zip(path);
  std::vector<uint8_t> buf;
  std::string root = "3D/3dmodel.model";
  if (zip.read("_rels/.rels", buf)) {
    pugi::xml_document d;
    d.load_buffer(buf.data(), buf.size());
    for (auto r : child(d, "Relationships").children())
      if (std::string(attr(r, "Type")).find("3dmodel") != std::string::npos) root = attr(r, "Target");
  }
  auto norm = [](std::string p) { while (!p.empty() && p[0] == '/') p.erase(0, 1); return p; };
  root = norm(root);

  // Slicer projects (Bambu Studio, OrcaSlicer) keep colors outside the model.
  std::vector<std::array<float, 4>> filament;
  std::map<std::string, int> extruder;  // "object" or "object/part"
  std::set<std::string> hidden;
  std::map<std::string, std::string> names;  // same keys as extruder
  if (zip.read("Metadata/project_settings.config", buf)) {
    std::string s(buf.begin(), buf.end());
    size_t k = s.find("\"filament_colour\""), e = k == std::string::npos ? k : s.find(']', k);
    if (e != std::string::npos)
      for (size_t h = s.find('#', k); h != std::string::npos && h < e; h = s.find('#', h + 1))
        filament.push_back(parseColor(s.substr(h, s.find('"', h) - h)));
  }
  if (zip.read("Metadata/model_settings.config", buf)) {
    pugi::xml_document d;
    d.load_buffer(buf.data(), buf.size());
    auto ext = [](pugi::xml_node n) { for (auto c : n.children("metadata")) if (!strcmp(c.attribute("key").value(), "extruder")) return c.attribute("value").as_int(); return 0; };
    auto title = [](pugi::xml_node n) { for (auto c : n.children("metadata")) if (!strcmp(c.attribute("key").value(), "name")) return std::string(c.attribute("value").value()); return std::string(); };
    for (auto o : d.child("config").children("object")) {
      std::string id = o.attribute("id").value();
      extruder[id] = ext(o);
      names[id] = title(o);
      for (auto p : o.children("part")) {
        std::string key = id + "/" + p.attribute("id").value(), type = p.attribute("subtype").value();
        if (int e = ext(p)) extruder[key] = e;
        names[key] = title(p);
        if (!type.empty() && type != "normal_part") hidden.insert(key);
      }
    }
  }

  struct Doc { pugi::xml_document xml; std::map<std::string, pugi::xml_node> objects, props; std::vector<uint8_t> data; };
  std::map<std::string, std::unique_ptr<Doc>> docs;
  std::string unit = "millimeter";
  std::function<Doc &(const std::string &)> open = [&](const std::string &name) -> Doc & {
    auto &d = docs[name];
    if (d) return *d;
    d = std::make_unique<Doc>();
    if (!zip.read(name, d->data)) throw std::runtime_error("This 3MF file has a missing part.");
    if (!d->xml.load_buffer_inplace(d->data.data(), d->data.size(), pugi::parse_minimal)) throw std::runtime_error("This 3MF file is damaged.");
    for (auto r : child(child(d->xml, "model"), "resources").children()) (is(r, "object") ? d->objects : d->props)[attr(r, "id")] = r;
    return *d;
  };

  Model m;
  m.up = "z";
  Doc &main = open(root);
  auto model = child(main.xml, "model");
  if (*attr(model, "unit")) unit = attr(model, "unit");
  m.metersPerUnit = unit == "micron" ? 1e-6 : unit == "centimeter" ? 0.01 : unit == "inch" ? 0.0254 : unit == "foot" ? 0.3048 : unit == "meter" ? 1 : 0.001;

  std::map<std::array<float, 4>, int> mats;
  auto material = [&](std::array<float, 4> c) {
    auto it = mats.find(c);
    if (it != mats.end()) return it->second;
    Material x;
    x.base = c;
    if (c[3] < 0.999f) x.alpha = "blend";
    m.materials.push_back(x);
    return mats[c] = int(m.materials.size()) - 1;
  };
  const std::array<float, 4> kNone{-1, 0, 0, 0}, kGray = parseColor("#C8C8C8");
  // A list of colors. `perVertex` groups may blend between the corners of a triangle.
  struct Group { bool perVertex = false; std::vector<std::array<float, 4>> colors; };
  std::map<std::pair<Doc *, std::string>, Group> groups;
  auto group = [&](Doc &d, const std::string &pid) -> const Group & {
    auto [it, fresh] = groups.try_emplace({&d, pid});
    auto p = d.props.find(pid);
    if (!fresh || p == d.props.end()) return it->second;
    it->second.perVertex = is(p->second, "colorgroup");
    for (auto c : p->second.children()) {
      const char *v = is(c, "color") ? attr(c, "color") : attr(c, "displaycolor");
      it->second.colors.push_back(*v ? parseColor(v) : kNone);
    }
    return it->second;
  };
  auto color = [&](Doc &d, const std::string &pid, int index) {
    const Group &g = group(d, pid);
    return index >= 0 && size_t(index) < g.colors.size() ? g.colors[size_t(index)] : kNone;
  };

  size_t total = 0, visits = 0;
  std::function<void(const std::string &, const std::string &, Mat4, std::array<float, 4>, std::string, int, int)> visit =
      [&](const std::string &file, const std::string &id, Mat4 t, std::array<float, 4> inherited, std::string owner, int parent, int depth) {
        if (depth > 32) return;
        if (++visits > 1000000) throw std::runtime_error("This model is too large to show.");
        Doc &d = open(file);
        auto it = d.objects.find(id);
        if (it == d.objects.end()) return;
        auto obj = it->second;
        std::string type = attr(obj, "type");
        if (type == "support" || type == "other") return;
        std::string name = attr(obj, "name");
        if (name.empty()) name = names[owner.empty() ? id : owner + "/" + id];
        m.layers.push_back({name, parent});
        const int layer = int(m.layers.size()) - 1;
        std::string pid = attr(obj, "pid");
        auto own = pid.empty() ? kNone : color(d, pid, atoi(attr(obj, "pindex")));
        if (own == kNone) own = inherited;
        if (auto comps = child(obj, "components")) {
          for (auto c : comps.children()) {
            if (!is(c, "component")) continue;
            std::string f = attr(c, "path"), oid = attr(c, "objectid"), key = (owner.empty() ? id : owner) + "/" + oid;
            if (hidden.count(key)) continue;
            auto col = own;
            auto e = extruder.find(key);
            if (e != extruder.end() && e->second >= 1 && e->second <= int(filament.size())) col = filament[size_t(e->second - 1)];
            visit(f.empty() ? file : norm(f), oid, t * parseTransform(attr(c, "transform")), col, owner.empty() ? id : owner, layer, depth + 1);
          }
          return;
        }
        auto mesh = child(obj, "mesh");
        if (!mesh) return;
        std::vector<Vec3> pos;
        for (auto v : child(mesh, "vertices").children())
          pos.push_back({strtof(v.attribute("x").value(), nullptr), strtof(v.attribute("y").value(), nullptr), strtof(v.attribute("z").value(), nullptr)});
        // One submesh per material, and one with a color on every corner for color groups.
        Mesh painted;
        std::unordered_map<uint64_t, uint32_t> corners;
        int fallback = own == kNone ? -1 : material(own);
        if (fallback >= 0) m.original = true;
        std::map<int, std::vector<uint32_t>> tris;
        std::string lastPid; const Group *g = nullptr;
        for (auto tr : child(mesh, "triangles").children()) {
          uint32_t v[3] = {tr.attribute("v1").as_uint(UINT32_MAX), tr.attribute("v2").as_uint(UINT32_MAX), tr.attribute("v3").as_uint(UINT32_MAX)};
          if (v[0] >= pos.size() || v[1] >= pos.size() || v[2] >= pos.size()) continue;
          int mat = fallback;
          auto p1 = tr.attribute("p1");
          if (p1) {
            const char *tp = tr.attribute("pid").value();
            const char *use = *tp ? tp : pid.c_str();
            if (!g || lastPid != use) { g = &group(d, use); lastPid = use; }
            size_t c[3] = {size_t(p1.as_uint()), 0, 0};
            c[1] = size_t(tr.attribute("p2").as_uint(unsigned(c[0]))); c[2] = size_t(tr.attribute("p3").as_uint(unsigned(c[0])));
            size_t n = g->colors.size();
            if (g->perVertex && c[0] < n && c[1] < n && c[2] < n) {
              for (int k = 0; k < 3; k++) {
                auto [at, fresh] = corners.try_emplace(uint64_t(v[k]) << 32 | uint64_t(c[k]), uint32_t(painted.pos.size()));
                if (fresh) { auto q = g->colors[c[k]]; if (q == kNone) q = kGray; q[3] = 1; painted.pos.push_back(pos[v[k]]); painted.col.push_back(q); }
                painted.idx.push_back(at->second);
              }
              m.original = true;
              continue;
            }
            if (c[0] < n && !(g->colors[c[0]] == kNone)) { mat = material(g->colors[c[0]]); m.original = true; }
          }
          if (mat < 0) mat = material(kGray);
          auto &list = tris[mat];
          list.insert(list.end(), v, v + 3);
        }
        if (!painted.idx.empty()) {
          total += painted.idx.size() / 3;
          if (total > 150000000) throw std::runtime_error("This model is too large to show.");
          Mesh baked;
          baked.layer = layer;
          baked.material = material({1, 1, 1, 1});
          append(baked, painted, t);
          m.meshes.push_back(std::move(baked));
        }
        for (auto &[mat, list] : tris) {
          Mesh s;
          s.material = mat;
          std::vector<uint32_t> remap(pos.size(), UINT32_MAX);
          for (uint32_t i : list) {
            if (remap[i] == UINT32_MAX) { remap[i] = uint32_t(s.pos.size()); s.pos.push_back(pos[i]); }
            s.idx.push_back(remap[i]);
          }
          total += s.idx.size() / 3;
          if (total > 150000000) throw std::runtime_error("This model is too large to show.");
          Mesh baked;
          baked.layer = layer;
          baked.material = mat;
          append(baked, s, t);
          m.meshes.push_back(std::move(baked));
        }
      };
  auto build = child(model, "build");
  for (auto item : build.children()) {
    if (!is(item, "item") || !strcmp(attr(item, "printable"), "0")) continue;
    std::string f = attr(item, "path"), id = attr(item, "objectid");
    auto e = extruder.find(id);
    auto c = e != extruder.end() && e->second >= 1 && e->second <= int(filament.size()) ? filament[size_t(e->second - 1)] : kNone;
    visit(f.empty() ? root : norm(f), id, parseTransform(attr(item, "transform")), c, "", -1, 0);
  }
  if (m.meshes.empty()) throw std::runtime_error("This 3MF file has no model inside.");
  return m;
}
