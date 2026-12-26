#include "FastOBJ.h"

namespace {
constexpr size_t kChunk = 1 << 15;
constexpr uint32_t kNone = UINT32_MAX;

// What one part of the text holds.
struct Part {
  std::vector<std::array<double, 3>> pos;
  std::vector<std::array<float, 2>> uv;
  std::vector<Vec3> nrm;
  std::vector<std::array<float, 4>> col;
  std::vector<uint32_t> corner[3];
  std::vector<uint32_t> sizes;  // corners of every face. Empty while all are triangles.
  size_t faces = 0, tris = 0;
  struct Line { size_t tri; std::string text; };
  std::vector<Line> lines;  // groups and materials
};

bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }

// Up to n numbers of one line. Returns how many there are.
int numbers(const char *&p, double *out, int n) {
  for (int k = 0; k < n; k++) {
    while (blank(*p)) p++;
    if (*p == '\n' || !*p) return k;
    const char *b = p;
    out[k] = number(p);
    if (p == b || !(blank(*p) || *p == '\n' || !*p)) return -1;
  }
  return n;
}

// False for anything unusual.
bool parse(const char *p, const char *end, Part &o) {
  while (p < end) {
    while (blank(*p)) p++;
    const char *line = p;
    if (*p == 'v' && (blank(p[1]) || ((p[1] == 't' || p[1] == 'n') && blank(p[2])))) {
      double x[6] = {};
      const char kind = p[1];
      p += blank(kind) ? 1 : 2;
      const int n = numbers(p, x, blank(kind) ? 6 : kind == 'n' ? 3 : 2);
      if (kind == 't') {
        if (n < 1) return false;
        o.uv.push_back({float(x[0]), 1 - float(x[1])});
      } else if (n < 3) return false;
      else if (kind == 'n') o.nrm.push_back({float(x[0]), float(x[1]), float(x[2])});
      else {
        o.pos.push_back({x[0], x[1], x[2]});
        if (n == 6) o.col.push_back({srgbToLinear(float(x[3])), srgbToLinear(float(x[4])), srgbToLinear(float(x[5])), 1});
      }
    } else if (*p == 'f' && blank(p[1])) {
      p++;
      uint32_t count = 0;
      while (true) {
        while (blank(*p)) p++;
        if (*p == '\n' || !*p) break;
        for (int k = 0; k < 3; k++) {
          uint64_t x = 0;
          while (digit(*p) && x < kNone) x = x * 10 + uint64_t(*p++ - '0');
          if (x >= kNone || (!k && !x)) return false;
          if (!k) o.corner[0].push_back(uint32_t(x) - 1);
          else if (x) {
            // Most files have the same kinds everywhere, so gaps are filled only when one shows up.
            o.corner[k].resize(o.corner[0].size() - 1, kNone);
            o.corner[k].push_back(uint32_t(x) - 1);
          }
          if (*p != '/') break;
          p++;
        }
        if (!blank(*p) && *p != '\n' && *p) return false;
        count++;
      }
      if (count < 3) return false;
      if (count != 3 && o.sizes.empty()) o.sizes.assign(o.faces, 3);
      if (count != 3 || !o.sizes.empty()) o.sizes.push_back(count);
      o.faces++;
      o.tris += count - 2;
    } else if (!strncmp(p, "#MRGB", 5)) return false;  // colors of ZBrush
    const char *stop = static_cast<const char *>(memchr(p, '\n', size_t(end - p)));
    if (!stop) stop = end;
    // A line that goes on in the next one.
    const char *last = stop;
    while (last > line && blank(last[-1])) last--;
    if (last > line && last[-1] == '\\' && *line != '#') return false;
    if (((*line == 'o' || *line == 'g') && (blank(line[1]) || line[1] == '\n')) || (last - line > 6 && (!strncmp(line, "usemtl", 6) || !strncmp(line, "mtllib", 6))))
      o.lines.push_back({o.tris, std::string(line, last)});
    p = stop + 1;
  }
  for (int k = 1; k < 3; k++) if (!o.corner[k].empty()) o.corner[k].resize(o.corner[0].size(), kNone);
  return true;
}
}  // namespace

bool FastOBJ::read(const std::string &path) {
  Mapped f(path);
  const char *text = reinterpret_cast<const char *>(f.data);
  constexpr size_t kText = 4 << 20;
  std::vector<Part> parts((f.size + kText - 1) / kText);
  std::atomic<bool> bad{false};
  Steps steps(0, 0.5, parts.size());
  auto cut = [&](size_t at) {
    if (!at || at >= f.size) return std::min(at, f.size);
    const void *q = memchr(text + at - 1, '\n', f.size - at + 1);
    return q ? size_t(static_cast<const char *>(q) - text) + 1 : f.size;
  };
  par(f.size, kText, [&](size_t c, size_t b, size_t e) {
    b = cut(b); e = cut(e);
    if (b >= e || bad) return;
    // Every line ends with a line break. The last one may need its own.
    std::string s;
    if (e == f.size) s.assign(text + b, text + e);
    if (!parse(s.empty() ? text + b : s.c_str(), s.empty() ? text + e : s.c_str() + s.size(), parts[c])) bad = true;
    steps.next();
  });
  if (bad) return false;

  struct At { size_t pos = 0, uv = 0, nrm = 0, col = 0, tri = 0; };
  std::vector<At> at(parts.size() + 1);
  bool any[3] = {true, false, false};
  for (size_t c = 0; c < parts.size(); c++) {
    const Part &p = parts[c];
    at[c + 1] = {at[c].pos + p.pos.size(), at[c].uv + p.uv.size(), at[c].nrm + p.nrm.size(), at[c].col + p.col.size(), at[c].tri + p.tris};
    for (int k = 1; k < 3; k++) any[k] |= !p.corner[k].empty();
  }
  const At all = at.back();
  if (!all.tri || all.tri > 150000000 || all.pos >= kNone || (all.col && all.col != all.pos)) return false;

  pos.resize(all.pos); uv.resize(all.uv); nrm.resize(all.nrm); col.resize(all.col);
  par(parts.size(), 1, [&](size_t c, size_t, size_t) {
    Part &p = parts[c];
    std::copy(p.pos.begin(), p.pos.end(), pos.begin() + long(at[c].pos));
    std::copy(p.uv.begin(), p.uv.end(), uv.begin() + long(at[c].uv));
    std::copy(p.nrm.begin(), p.nrm.end(), nrm.begin() + long(at[c].nrm));
    std::copy(p.col.begin(), p.col.end(), col.begin() + long(at[c].col));
    p.pos = {}; p.uv = {}; p.nrm = {}; p.col = {};
  });
  {
    // Without more than points, this list is used as it is.
    std::optional<memory::Result> here;
    if (!any[1] && !any[2] && !all.col) here.emplace();
    corner[0].resize(all.tri * 3);
  }
  for (int k = 1; k < 3; k++) if (any[k]) corner[k].resize(all.tri * 3);
  const size_t count[3] = {all.pos, all.uv, all.nrm};
  par(parts.size(), 1, [&](size_t c, size_t, size_t) {
    Part &p = parts[c];
    const size_t n = p.corner[0].size(), out = at[c].tri * 3;
    for (int k = 0; k < 3; k++) for (uint32_t x : p.corner[k]) if (x >= count[k] && (!k || x != kNone)) { bad = true; return; }
    // Larger faces are split the way ufbx does it.
    std::vector<uint32_t> split;
    if (!p.sizes.empty()) {
      auto mesh = std::make_unique<ufbx_mesh>();
      static_assert(sizeof(ufbx_vec3) == sizeof pos[0]);
      mesh->num_indices = n;
      mesh->vertex_position.exists = true;
      mesh->vertex_position.values.data = reinterpret_cast<ufbx_vec3 *>(pos.data());
      mesh->vertex_position.values.count = pos.size();
      mesh->vertex_position.indices.data = p.corner[0].data();
      mesh->vertex_position.indices.count = n;
      split.resize(p.tris * 3);
      uint32_t first = 0;
      size_t t = 0;
      for (uint32_t size : p.sizes) {
        if (ufbx_triangulate_face(split.data() + t, split.size() - t, mesh.get(), {first, size}) != size - 2) { bad = true; return; }
        first += size;
        t += (size - 2) * 3;
      }
    }
    for (int k = 0; k < 3; k++) {
      if (!any[k]) continue;
      uint32_t *o = corner[k].data() + out;
      const std::vector<uint32_t> &in = p.corner[k];
      if (in.empty()) std::fill(o, o + p.tris * 3, kNone);
      else if (split.empty()) std::copy(in.begin(), in.end(), o);
      else for (size_t i = 0; i < split.size(); i++) o[i] = in[split[i]];
    }
    for (auto &x : p.corner) x = {};
    p.sizes = {};
  });
  if (bad) return false;

  size_t last = 0;
  auto stand = [&](size_t end) {
    if (end == last) return;
    const std::string i = std::to_string(pieces.size());
    const size_t v = pieces.size() * 3;
    outline += "v " + i + " 0 0\nv " + i + " 1 0\nv " + i + " 0 1\nf " + std::to_string(v + 1) + " " + std::to_string(v + 2) + " " + std::to_string(v + 3) + "\n";
    pieces.push_back(last);
    last = end;
  };
  for (size_t c = 0; c < parts.size(); c++)
    for (const Part::Line &l : parts[c].lines) { stand(at[c].tri + l.tri); outline += l.text + "\n"; }
  stand(all.tri);
  pieces.push_back(all.tri);
  return true;
}

bool FastOBJ::has(int kind, bool all, const std::vector<size_t> &list) const {
  const Array<uint32_t> &x = corner[kind];
  if (x.empty()) return false;
  for (size_t p : list) for (size_t i = pieces[p] * 3; i < pieces[p + 1] * 3; i++) if ((x[i] != kNone) != all) return !all;
  return all;
}

void FastOBJ::fill(Mesh &out, const std::vector<size_t> &list, const Origin &origin, bool n, bool t) {
  if (!n && !t && col.empty() && pieces.size() == 2) {
    // One plain shape can use the points of the file as they are.
    out.pos.resize(pos.size());
    par(pos.size(), kChunk, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) out.pos[i] = origin(pos[i][0], pos[i][1], pos[i][2]); });
    out.idx = std::move(corner[0]);
    return;
  }
  size_t total = 0;
  for (size_t p : list) total += (pieces[p + 1] - pieces[p]) * 3;
  if (!n && !t && col.empty()) {
    // Only the points this shape uses, each of them once.
    { memory::Result here; out.idx.resize(total); }
    Array<uint32_t> number(pos.size());
    par(number.size(), kChunk, [&](size_t, size_t b, size_t e) { std::fill(number.begin() + long(b), number.begin() + long(e), 0); });
    size_t at = 0;
    for (size_t p : list) {
      const uint32_t *in = corner[0].data() + pieces[p] * 3;
      const size_t count = (pieces[p + 1] - pieces[p]) * 3;
      par(count, kChunk, [&](size_t, size_t b, size_t e) {
        for (size_t i = b; i < e; i++) { std::atomic_ref used(number[in[i]]); if (!used.load(std::memory_order_relaxed)) used.store(1, std::memory_order_relaxed); }
      });
    }
    std::vector<uint32_t> base(number.size() / kChunk + 2);
    par(number.size(), kChunk, [&](size_t c, size_t b, size_t e) { uint32_t k = 0; for (size_t i = b; i < e; i++) k += number[i]; base[c + 1] = k; });
    for (size_t c = 1; c < base.size(); c++) base[c] += base[c - 1];
    out.pos.resize(base.back());
    par(number.size(), kChunk, [&](size_t c, size_t b, size_t e) {
      uint32_t k = base[c];
      for (size_t i = b; i < e; i++) if (number[i]) { out.pos[k] = origin(pos[i][0], pos[i][1], pos[i][2]); number[i] = k++; }
    });
    for (size_t p : list) {
      const uint32_t *in = corner[0].data() + pieces[p] * 3;
      const size_t count = (pieces[p + 1] - pieces[p]) * 3;
      par(count, kChunk, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) out.idx[at + i] = number[in[i]]; });
      at += count;
    }
    return;
  }
  out.pos.resize(total); out.idx.resize(total);
  if (n) out.nrm.resize(total);
  if (t) out.uv[0].resize(total);
  if (!col.empty()) out.col.resize(total);
  size_t at = 0;
  for (size_t p : list) {
    const size_t from = pieces[p] * 3, count = pieces[p + 1] * 3 - from;
    par(count, kChunk, [&](size_t, size_t b, size_t e) {
      for (size_t i = b; i < e; i++) {
        const size_t o = at + i, c = from + i, v = corner[0][c];
        out.idx[o] = uint32_t(o);
        out.pos[o] = origin(pos[v][0], pos[v][1], pos[v][2]);
        if (n) out.nrm[o] = corner[2][c] == kNone ? Vec3() : nrm[corner[2][c]];
        if (t) out.uv[0][o] = corner[1][c] == kNone ? std::array<float, 2>{0, 1} : uv[corner[1][c]];
        if (!col.empty()) out.col[o] = col[v];
      }
    });
    at += count;
  }
}
