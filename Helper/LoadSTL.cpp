#include "Parallel.h"

// Every "vertex x y z" of the text, read on all cores.
static void readText(const char *text, size_t size, Array<Vec3> &out) {
  constexpr size_t kChunk = 4 << 20;
  // The end is copied, so that no number runs past the file.
  const size_t tail = size - std::min(size, size_t(4096));
  auto find = [](const char *p, const char *end, const char *word) -> const char * {
    const size_t n = strlen(word);
    const char other = char(toupper(word[0]));
    static thread_local bool upper = false;  // the same file never mixes both
    for (int pass = 0; pass < 2; pass++) {
      const char *q = p;
      while (size_t(end - q) >= n && (q = static_cast<const char *>(memchr(q, upper ? other : word[0], size_t(end - q) - n + 1)))) {
        if (!strncasecmp(q, word, n)) return q;
        q++;
      }
      upper = !upper;
    }
    return nullptr;
  };
  // Chunks are cut before a "facet" or "endfacet", which is never inside a triangle.
  auto cut = [&](size_t at) {
    if (!at || at >= size) return std::min(at, size);
    const char *q = find(text + at, text + size, "facet");
    return q ? size_t(q - text) : size;
  };
  std::vector<std::vector<Vec3>> parts((size + kChunk - 1) / kChunk);
  Steps steps(0, 0.6, parts.size());
  par(size, kChunk, [&](size_t c, size_t b, size_t e) {
    std::vector<Vec3> &v = parts[c];
    b = cut(b); e = cut(e);
    auto read = [&](const char *p, const char *end) {
      while ((p = find(p, end, "vertex"))) {
        p += 6;
        float x[3];
        for (float &f : x) { while (isspace((unsigned char)*p)) p++; f = float(number(p)); }
        v.push_back({x[0], x[1], x[2]});
        if (p >= end) break;
      }
    };
    if (e <= tail) read(text + b, text + e);
    else {
      // The last pieces of the file, with an end of their own.
      const std::string s(text + b, size - b);
      read(s.c_str(), s.c_str() + (e - b));
    }
    steps.next();
  });
  std::vector<size_t> at(parts.size() + 1);
  for (size_t c = 0; c < parts.size(); c++) at[c + 1] = at[c] + parts[c].size();
  out.resize(at.back());
  par(parts.size(), 1, [&](size_t c, size_t, size_t) { std::copy(parts[c].begin(), parts[c].end(), out.begin() + long(at[c])); parts[c] = {}; });
}

Model loadSTL(const std::string &path) {
  constexpr size_t kChunk = 1 << 15;
  Mapped f(path);
  Model m;
  m.up = "z";
  m.materials.push_back({});
  Mesh mesh;
  uint32_t n = 0;
  if (f.size >= 84) memcpy(&n, f.data + 80, 4);
  size_t need = 84 + size_t(n) * 50;
  std::string head(reinterpret_cast<const char *>(f.data), std::min<size_t>(f.size, 1024));
  for (char &c : head) c = char(tolower((unsigned char)c));
  bool ascii = head.find("solid") != std::string::npos && head.find("facet") != std::string::npos && need != f.size;
  if (!ascii) {
    if (f.size < 84) throw std::runtime_error("This STL file is damaged.");
    if (need > f.size) { n = uint32_t((f.size - 84) / 50); m.notice = "The file is cut off. Only a part of the model is shown."; }
    if (!n) throw std::runtime_error("This STL file has no triangles.");
    if (n > 150000000) throw std::runtime_error("This model is too large to show.");
    mesh.pos.resize(size_t(n) * 3);
    Steps steps(0, 0.6, n / kChunk + 1);
    par(n, kChunk, [&](size_t, size_t b, size_t e) {
      for (size_t t = b; t < e; t++) memcpy(static_cast<void *>(&mesh.pos[t * 3]), f.data + 84 + t * 50 + 12, 36);
      steps.next();
    });
  } else {
    readText(reinterpret_cast<const char *>(f.data), f.size, mesh.pos);
    mesh.pos.resize(mesh.pos.size() / 3 * 3);
    if (mesh.pos.empty()) throw std::runtime_error("This STL file has no triangles.");
  }
  // Drop triangles with broken numbers so they can't ruin the size and camera.
  std::atomic<bool> broken{false};
  par(mesh.pos.size(), kChunk, [&](size_t, size_t b, size_t e) {
    float bad = 0;  // stays 0 for normal numbers, and becomes NaN for the others
    for (size_t i = b; i < e; i++) { const Vec3 &v = mesh.pos[i]; bad += (v.x - v.x) + (v.y - v.y) + (v.z - v.z); }
    if (!(bad == 0)) broken = true;
  });
  size_t w = broken ? 0 : mesh.pos.size();
  if (broken) for (size_t t = 0; t + 2 < mesh.pos.size(); t += 3) {
    bool ok = true;
    for (size_t k = 0; k < 3; k++) { Vec3 v = mesh.pos[t + k]; ok &= std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
    if (ok) for (size_t k = 0; k < 3; k++) mesh.pos[w++] = mesh.pos[t + k];
  }
  mesh.pos.resize(w);
  mesh.idx.resize(w);
  par(w, kChunk, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) mesh.idx[i] = uint32_t(i); });
  m.meshes.push_back(std::move(mesh));
  return m;
}
