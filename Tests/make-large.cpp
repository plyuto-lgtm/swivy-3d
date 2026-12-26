// Makes large models for the speed test in the README. Every file is new geometry, so nobody's work is inside.
//   xcrun clang++ -std=c++20 -O2 Tests/make-large.cpp -o /tmp/make-large && /tmp/make-large <out dir>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
struct V { float x, y, z; };
static V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V unit(V a) { return a * (1 / std::sqrt(std::max(dot(a, a), 1e-20f))); }
template <class F> void each(int n, F f) {
  std::vector<std::thread> t;
  const int k = 8;
  for (int c = 0; c < k; c++) t.emplace_back([=] { for (int i = c; i < n; i += k) f(i); });
  for (auto &x : t) x.join();
}
static std::array<float, 3> tint(float t) {  // orange, coral, pink, lilac, blue
  static const int c[] = {0xFFB133, 0xFF8A78, 0xF07BE4, 0x9A86FF, 0x1C9DFB};
  t = std::clamp(t, 0.f, 1.f) * 4;
  const int i = std::min(int(t), 3);
  std::array<float, 3> o;
  for (int k = 0; k < 3; k++) { const float a = float(c[i] >> (16 - 8 * k) & 255), b = float(c[i + 1] >> (16 - 8 * k) & 255); o[size_t(k)] = a + (b - a) * (t - float(i)); }
  return o;
}
static FILE *create(const std::string &p) { FILE *f = fopen(p.c_str(), "wb"); if (!f) { perror(p.c_str()); exit(1); } setvbuf(f, nullptr, _IOFBF, 1 << 22); return f; }
template <class T> void put(std::vector<char> &b, T v) { b.insert(b.end(), reinterpret_cast<char *>(&v), reinterpret_cast<char *>(&v) + sizeof v); }

// A ball cut out of a gyroid, as STL.
static void gyroid(const std::string &path, int n) {
  const float k = 13.5f;
  auto f = [=](V p) {
    const float g = std::sin(k * p.x) * std::cos(k * p.y) + std::sin(k * p.y) * std::cos(k * p.z) + std::sin(k * p.z) * std::cos(k * p.x);
    return std::max(std::fabs(g) - 0.42f, 9 * (std::sqrt(dot(p, p)) - 1));
  };
  std::vector<std::vector<char>> out; out.resize(size_t(n));
  each(n, [&](int z) {
    auto at = [=](int x, int y, int q) { return V{float(x), float(y), float(q)} * (2.06f / float(n)) - V{1.03f, 1.03f, 1.03f}; };
    std::vector<float> v[2];
    for (int s = 0; s < 2; s++) { v[s].resize(size_t(n + 1) * size_t(n + 1)); for (int y = 0; y <= n; y++) for (int x = 0; x <= n; x++) v[s][size_t(y * (n + 1) + x)] = f(at(x, y, z + s)); }
    std::vector<char> &b = out[size_t(z)];
    static const int tet[6][4] = {{0, 1, 3, 7}, {0, 3, 2, 7}, {0, 2, 6, 7}, {0, 6, 4, 7}, {0, 4, 5, 7}, {0, 5, 1, 7}};
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
      V p[8]; float d[8]; int in = 0;
      for (int c = 0; c < 8; c++) { const int X = x + (c & 1), Y = y + (c >> 1 & 1); d[c] = v[c >> 2][size_t(Y * (n + 1) + X)]; in += d[c] < 0; }
      if (!in || in == 8) continue;
      for (int c = 0; c < 8; c++) p[c] = at(x + (c & 1), y + (c >> 1 & 1), z + (c >> 2));
      for (auto &t : tet) {
        int a[4], o[4], na = 0, no = 0;
        for (int c : t) if (d[c] < 0) a[na++] = c; else o[no++] = c;
        if (!na || !no) continue;
        auto mid = [&](int i, int j) { return p[i] + (p[j] - p[i]) * (d[i] / (d[i] - d[j])); };
        V q[4]; int m = 3;
        if (na == 1) for (int i = 0; i < 3; i++) q[i] = mid(a[0], o[i]);
        else if (na == 3) for (int i = 0; i < 3; i++) q[i] = mid(a[i], o[0]);
        else { q[0] = mid(a[0], o[0]); q[1] = mid(a[0], o[1]); q[2] = mid(a[1], o[1]); q[3] = mid(a[1], o[0]); m = 4; }
        const V away = p[o[0]] - p[a[0]];
        for (int i = 2; i < m; i++) {
          V r = q[i - 1], s = q[i], g = cross(r - q[0], s - q[0]);
          if (dot(g, away) < 0) { std::swap(r, s); g = g * -1; }
          put(b, unit(g)); put(b, q[0] * 50); put(b, r * 50); put(b, s * 50); put(b, uint16_t(0));
        }
      }
    }
  });
  size_t all = 0;
  for (auto &b : out) all += b.size() / 50;
  FILE *o = create(path);
  char head[80] = "Gyroid";
  const uint32_t count = uint32_t(all);
  fwrite(head, 80, 1, o); fwrite(&count, 4, 1, o);
  for (auto &b : out) fwrite(b.data(), 1, b.size(), o);
  fclose(o);
  printf("STL %zu triangles\n", all);
}

// Three ropes twisted into a knot, as OBJ with materials.
static void knot(const std::string &dir, int along, int around) {
  auto line = [](double t) { return V{float(std::sin(t) + 2 * std::sin(2 * t)), float(std::cos(t) - 2 * std::cos(2 * t)), float(-std::sin(3 * t))}; };
  FILE *m = create(dir + "/Knot.mtl");
  const char *name[] = {"Blue", "Pink", "Orange"};
  const int color[] = {0x1C9DFB, 0xF07BE4, 0xFFB133};
  for (int i = 0; i < 3; i++) fprintf(m, "newmtl %s\nKd %.4f %.4f %.4f\nNs 60\n", name[i], (color[i] >> 16) / 255., (color[i] >> 8 & 255) / 255., (color[i] & 255) / 255.);
  fclose(m);
  FILE *o = create(dir + "/Knot.obj");
  fprintf(o, "mtllib Knot.mtl\n");
  for (int s = 0; s < 3; s++) {
    fprintf(o, "o %s rope\nusemtl %s\n", name[s], name[s]);
    auto center = [&](double t) {
      const V p = line(t), d = unit(line(t + .001) - line(t - .001)), u = unit(cross(d, V{p.x, p.y, 0.3f})), w = cross(d, u);
      const double a = 14 * t + 2 * M_PI * s / 3;
      return p + u * float(.36 * std::cos(a)) + w * float(.36 * std::sin(a));
    };
    for (int i = 0; i < along; i++) {
      const double t = 2 * M_PI * i / along;
      const V p = center(t), d = unit(center(t + .0005) - center(t - .0005)), u = unit(cross(d, V{0.1f, 0.2f, 1})), w = cross(d, u);
      for (int k = 0; k < around; k++) {
        const double a = 2 * M_PI * k / around, r = .30 + .018 * std::sin(9 * a + 160 * t);  // threads
        const V q = (p + u * float(r * std::cos(a)) + w * float(r * std::sin(a))) * 10;
        fprintf(o, "v %.5f %.5f %.5f\n", q.x, q.y, q.z);
      }
    }
    const int base = 1 + s * along * around;
    for (int i = 0; i < along; i++) for (int k = 0; k < around; k++) {
      const int j = (i + 1) % along, l = (k + 1) % around, a = base + i * around + k, b = base + i * around + l, c = base + j * around + l, d = base + j * around + k;
      fprintf(o, "f %d %d %d\nf %d %d %d\n", a, b, c, a, c, d);
    }
  }
  fclose(o);
  printf("OBJ %d triangles\n", 3 * along * around * 2);
}

// A folded ball with a color on every point, as PLY.
static void folds(const std::string &path, int w, int h) {
  std::vector<std::array<char, 15>> v(size_t(w) * size_t(h));
  each(h, [&](int y) {
    for (int x = 0; x < w; x++) {
      const float a = float(M_PI) * (float(y) + .5f) / float(h), b = 2 * float(M_PI) * float(x) / float(w);
      const V p{std::cos(a), std::sin(a) * std::cos(b), std::sin(a) * std::sin(b)};
      V q = p;
      for (int k = 0; k < 3; k++) q = q + V{std::sin(3.1f * q.y + float(k)), std::sin(2.9f * q.z + 1), std::sin(3.3f * q.x + 2)} * 0.32f;
      const float g = std::sin(9 * q.x) * std::cos(9 * q.y) + std::sin(9 * q.y) * std::cos(9 * q.z) + std::sin(9 * q.z) * std::cos(9 * q.x);
      const float ridge = 1 - std::pow(std::fabs(std::sin(1.6f * g)), 1.4f), r = 1 + .16f * (1 - ridge) + .004f * std::sin(60 * q.x) * std::sin(60 * q.y);
      const V o = p * (r * 100);
      const auto c = tint(1.05f - .95f * (1 - ridge));
      const uint8_t rgb[3] = {uint8_t(c[0]), uint8_t(c[1]), uint8_t(c[2])};
      memcpy(&v[size_t(y) * size_t(w) + size_t(x)][0], &o, 12); memcpy(&v[size_t(y) * size_t(w) + size_t(x)][12], rgb, 3);
    }
  });
  FILE *o = create(path);
  const size_t faces = size_t(w) * size_t(h - 1) * 2;
  fprintf(o, "ply\nformat binary_little_endian 1.0\nelement vertex %zu\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nelement face %zu\nproperty list uchar int vertex_indices\nend_header\n", v.size(), faces);
  fwrite(v.data(), 15, v.size(), o);
  for (int y = 0; y + 1 < h; y++) for (int x = 0; x < w; x++) {
    const int n = (x + 1) % w, a = y * w + x, b = y * w + n, c = (y + 1) * w + n, d = (y + 1) * w + x;
    char f[26]; const int t[6] = {a, d, c, a, c, b};
    f[0] = f[13] = 3; memcpy(f + 1, t, 12); memcpy(f + 14, t + 3, 12);
    fwrite(f, 1, 26, o);
  }
  fclose(o);
  printf("PLY %zu triangles\n", faces);
}

// A dahlia with thousands of petals, as GLB.
static void flower(const std::string &path, int petals, int seg) {
  const int kinds = 5;
  std::vector<V> pos[kinds], nrm[kinds];
  std::vector<uint32_t> idx[kinds];
  for (int i = 0; i < petals; i++) {
    const float t = float(i) / float(petals), a = float(i) * 2.399963f, r = 3 + 46 * std::pow(t, .62f), tilt = 1.45f - 1.25f * std::pow(t, .8f), len = 4 + 13 * std::pow(t, .7f), wide = 1.1f + 2.7f * t;
    const V out{std::cos(a), 0, std::sin(a)}, up{0, 1, 0}, side{-out.z, 0, out.x};
    const V along = out * std::cos(tilt) + up * std::sin(tilt), face = up * std::cos(tilt) - out * std::sin(tilt);
    const V foot = out * (r * .72f) + up * (15 * (1 - t) * (1 - t) + 2 * (1 - t));
    const int k = std::min(int(t * kinds + .35f * std::sin(float(i) * 7.1f)), kinds - 1);
    const uint32_t base = uint32_t(pos[k].size());
    auto at = [&](float u, float v) {  // u: from foot to tip, v: around
      const float s = std::sin(u), l = .5f - .5f * std::cos(u), c = std::cos(v), h = std::sin(v), w = s * wide * (.55f + .75f * l);
      return foot + along * (l * len) + side * (c * w) + face * (h * s * .35f + .16f * len * l * l + .30f * c * c * w);
    };
    for (int y = 0; y <= seg; y++) for (int x = 0; x < seg; x++) {
      const float u = .03f + (float(M_PI) - .06f) * float(y) / float(seg), v = 2 * float(M_PI) * float(x) / float(seg), e = .004f;
      pos[k].push_back(at(u, v) * .001f);
      nrm[k].push_back(unit(cross(at(u, v + e) - at(u, v - e), at(u + e, v) - at(u - e, v))));
    }
    for (int y = 0; y < seg; y++) for (int x = 0; x < seg; x++) {
      const uint32_t n = uint32_t((x + 1) % seg), A = base + uint32_t(y * seg + x), B2 = base + uint32_t(y * seg) + n, C = B2 + uint32_t(seg), D = A + uint32_t(seg);
      for (uint32_t q : {A, B2, C, A, C, D}) idx[k].push_back(q);
    }
  }
  std::string views, acc, meshes, nodes, mats, list;
  size_t offset = 0, all = 0;
  auto sep = [](std::string &s) { if (!s.empty()) s += ","; };
  auto view = [&](size_t bytes) { sep(views); views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(bytes) + "}"; offset += bytes; };
  const char *name[] = {"Heart", "Inner petals", "Middle petals", "Outer petals", "Edge petals"};
  for (int k = 0; k < kinds; k++) {
    V lo = pos[k][0], hi = lo;
    for (V p : pos[k]) { lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)}; hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)}; }
    const std::string n = std::to_string(pos[k].size()), i = std::to_string(k), v = std::to_string(k * 3);
    char box[200]; snprintf(box, sizeof box, "\"min\":[%.9g,%.9g,%.9g],\"max\":[%.9g,%.9g,%.9g]", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
    view(pos[k].size() * 12); view(pos[k].size() * 12); view(idx[k].size() * 4);
    sep(acc); acc += "{\"bufferView\":" + v + ",\"componentType\":5126,\"type\":\"VEC3\",\"count\":" + n + "," + box + "},{\"bufferView\":" + std::to_string(k * 3 + 1) + ",\"componentType\":5126,\"type\":\"VEC3\",\"count\":" + n +
      "},{\"bufferView\":" + std::to_string(k * 3 + 2) + ",\"componentType\":5125,\"type\":\"SCALAR\",\"count\":" + std::to_string(idx[k].size()) + "}";
    auto c = tint(float(k) / float(kinds - 1));
    char m[300]; float q[3]; for (int j = 0; j < 3; j++) q[j] = std::pow(c[size_t(j)] / 255, 2.2f);
    snprintf(m, sizeof m, "{\"name\":\"%s\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[%.4f,%.4f,%.4f,1],\"metallicFactor\":0,\"roughnessFactor\":0.45},\"emissiveFactor\":[%.4f,%.4f,%.4f]}", name[k], q[0], q[1], q[2], q[0] * .22f, q[1] * .22f, q[2] * .22f);
    sep(mats); mats += m;
    sep(meshes); meshes += "{\"primitives\":[{\"attributes\":{\"POSITION\":" + v + ",\"NORMAL\":" + std::to_string(k * 3 + 1) + "},\"indices\":" + std::to_string(k * 3 + 2) + ",\"material\":" + i + "}]}";
    sep(nodes); nodes += "{\"name\":\"" + std::string(name[k]) + "\",\"mesh\":" + i + "}";
    sep(list); list += i;
    all += idx[k].size() / 3;
  }
  std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[" + list + "]}],\"nodes\":[" + nodes + "],\"meshes\":[" + meshes + "],\"materials\":[" + mats + "],\"accessors\":[" + acc + "],\"bufferViews\":[" + views + "],\"buffers\":[{\"byteLength\":" + std::to_string(offset) + "}]}";
  while (json.size() % 4) json += ' ';
  FILE *o = create(path);
  const uint32_t head[] = {0x46546C67, 2, uint32_t(28 + json.size() + offset), uint32_t(json.size()), 0x4E4F534A}, bin[] = {uint32_t(offset), 0x004E4942};
  fwrite(head, 4, 5, o); fwrite(json.data(), 1, json.size(), o); fwrite(bin, 4, 2, o);
  for (int k = 0; k < kinds; k++) { fwrite(pos[k].data(), 12, pos[k].size(), o); fwrite(nrm[k].data(), 12, nrm[k].size(), o); fwrite(idx[k].data(), 4, idx[k].size(), o); }
  fclose(o);
  printf("GLB %zu triangles, %d petals\n", all, petals);
}

// Mountains, as a LAS point cloud.
static void mountains(const std::string &path, int w, int h) {
  auto hash = [](int x, int y) { uint32_t n = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u; n = (n ^ n >> 13) * 1274126177u; return float((n ^ n >> 16) & 0xFFFFFF) / 16777216.f; };
  auto noise = [=](float x, float y) {
    const int i = int(std::floor(x)), j = int(std::floor(y));
    float u = x - float(i), v = y - float(j);
    u = u * u * u * (u * (u * 6 - 15) + 10); v = v * v * v * (v * (v * 6 - 15) + 10);
    const float a = hash(i, j), b = hash(i + 1, j), c = hash(i, j + 1), d = hash(i + 1, j + 1);
    return a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v;
  };
  auto height = [=](float x, float y) {
    float s = 0, k = 1, f = 1.7f, last = 1;
    for (int o = 0; o < 9; o++) { float n = 1 - std::fabs(2 * noise(x * f + 17.3f * float(o), y * f + 9.1f * float(o)) - 1); n = n * n * last; last = std::clamp(n * 1.6f, 0.f, 1.f); s += n * k; k *= .5f; f *= 2.03f; }
    const float r = std::sqrt((x - .9f) * (x - .9f) + (y - .9f) * (y - .9f)) / .9f;
    return s * std::clamp(1.25f - r * r * 1.1f, 0.f, 1.f);
  };
  std::vector<char> out(size_t(w) * size_t(h) * 26);
  each(h, [&](int y) {
    for (int x = 0; x < w; x++) {
      const float px = (float(x) + hash(x, y)) / float(w) * 1.8f, py = (float(y) + hash(y, x + 7)) / float(h) * 1.8f, z = height(px, py), e = .0025f;
      const V n = unit(V{height(px - e, py) - z, height(px, py - e) - z, e * 2.2f});
      const float light = std::clamp(.62f + .55f * dot(n, unit(V{-.5f, .6f, .6f})), .62f, 1.12f);
      const float c = 205 + 45 * std::clamp(z * .8f, 0.f, 1.f);  // gray stone, lighter at the top
      char *p = &out[(size_t(y) * size_t(w) + size_t(x)) * 26];
      const int32_t at[3] = {int32_t(px * 500000), int32_t(py * 500000), int32_t(z * 150000)};
      uint16_t rgb[3]; for (size_t k = 0; k < 3; k++) rgb[k] = uint16_t(std::clamp(c * light, 0.f, 255.f) * 257);
      memcpy(p, at, 12); memcpy(p + 20, rgb, 6);
    }
  });
  std::vector<char> head(227);
  memcpy(&head[0], "LASF", 4); head[24] = 1; head[25] = 2; head[104] = 2;
  const uint16_t size = 227, record = 26; const uint32_t start = 227, n = uint32_t(w) * uint32_t(h); const double scale[] = {.001, .001, .001};
  memcpy(&head[94], &size, 2); memcpy(&head[96], &start, 4); memcpy(&head[105], &record, 2); memcpy(&head[107], &n, 4); memcpy(&head[131], scale, 24);
  FILE *o = create(path);
  fwrite(head.data(), 1, head.size(), o); fwrite(out.data(), 1, out.size(), o); fclose(o);
  printf("LAS %u points\n", n);
}

int main(int c, char **v) {
  if (c < 2) return 1;
  const std::string d = v[1];
  gyroid(d + "/Gyroid.stl", 290);
  knot(d, 9000, 96);
  folds(d + "/Folds.ply", 2900, 1450);
  flower(d + "/Dahlia.glb", 2600, 32);
  mountains(d + "/Mountains.las", 6000, 5000);
}
