#include "FastOBJ.h"
#include <memory>

// Keeps the first of all corners that are the same.
template <class T> static void keep(Array<T> &x, const Array<uint32_t> &first) {
  if (x.empty()) return;
  Array<T> out(first.size());
  par(first.size(), 1 << 16, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) out[i] = x[first[i]]; });
  x = std::move(out);
}

static void shareCorners(Mesh &s) {
  auto same = [](const auto &x, size_t a, size_t b) { return x.empty() || !memcmp(&x[a], &x[b], sizeof x[a]); };
  auto add = [](uint64_t h, const auto &x, size_t i) { return x.empty() ? h : mix(h, &x[i], sizeof x[i]); };
  Array<uint32_t> first;
  share(s.pos.size(), [&](size_t i) { return add(add(add(add(0, s.pos, i), s.nrm, i), s.uv[0], i), s.col, i); },
        [&](size_t a, size_t b) { return same(s.pos, a, b) && same(s.nrm, a, b) && same(s.uv[0], a, b) && same(s.col, a, b); }, s.idx.data(), &first);
  keep(s.pos, first); keep(s.nrm, first); keep(s.uv[0], first); keep(s.col, first);
}

Model loadFBX(const std::string &path, bool isOBJ) {
  ufbx_load_opts o{};
  o.target_axes = ufbx_axes_right_handed_y_up;
  o.obj_axes = ufbx_axes_right_handed_y_up;
  o.target_unit_meters = 1;
  o.evaluate_skinning = true;
  o.load_external_files = true;
  o.ignore_missing_external_files = true;
  o.generate_missing_normals = false;
  o.clean_skin_weights = true;
  o.connect_broken_elements = true;
  FastOBJ shapes;
  const bool fast = isOBJ && shapes.read(path);
  if (isOBJ && !fast) shapes = {};
  o.filename = {path.data(), path.size()};
  if (!fast) o.progress_cb.fn = [](void *, const ufbx_progress *p) {
    if (p->bytes_total) progress(0.6 * double(p->bytes_read) / double(p->bytes_total));
    return UFBX_PROGRESS_CONTINUE;
  };
  ufbx_error err;
  std::unique_ptr<ufbx_scene, void (*)(ufbx_scene *)> scene(fast ? ufbx_load_memory(shapes.outline.data(), shapes.outline.size(), &o, &err) : ufbx_load_file(path.c_str(), &o, &err), ufbx_free_scene);
  if (!scene) {
    if (err.type == UFBX_ERROR_UNSUPPORTED_VERSION) throw std::runtime_error("This FBX version is too old to read.");
    throw std::runtime_error("This file is damaged or is not a valid 3D model.");
  }
  bool obj = scene->metadata.file_format == UFBX_FILE_FORMAT_OBJ;
  Model m;
  m.metersPerUnit = obj ? 0 : 1;
  bool missing = false;
  std::map<const ufbx_texture *, int> images;
  auto tex = [&](const ufbx_material_map &map) {
    TexRef r;
    const ufbx_texture *t = map.texture;
    if (!t || !map.texture_enabled) return r;
    if (t->type != UFBX_TEXTURE_FILE && t->file_textures.count) t = t->file_textures[0];
    auto it = images.find(t);
    if (it == images.end()) {
      Image im;
      if (t->content.size) im.data.assign(static_cast<const uint8_t *>(t->content.data), static_cast<const uint8_t *>(t->content.data) + t->content.size);
      else for (const ufbx_string &s : {t->relative_filename, t->filename, t->absolute_filename})
        if (im.path.empty()) im.path = resolveTexture(path, std::string(s.data, s.length));
      int id = -1;
      if (im.data.empty() && im.path.empty()) missing = true;
      else { id = int(m.images.size()); m.images.push_back(std::move(im)); }
      it = images.emplace(t, id).first;
    }
    r.image = it->second;
    r.clampS = t->wrap_u == UFBX_WRAP_CLAMP; r.clampT = t->wrap_v == UFBX_WRAP_CLAMP;
    if (t->has_uv_transform) {
      // The same transform with our V axis, which points down, split into rotation and scale.
      const ufbx_matrix &x = t->uv_to_texture;
      double a = x.m00, b = -x.m01, c = -x.m10, d = x.m11, turn = std::atan2(-c, a);
      r.transform = {float(b * -1 + x.m03), float(1 - d - x.m13), float(std::hypot(a, c)), float(std::sin(turn) * b + std::cos(turn) * d), float(turn)};
    }
    return r;
  };
  for (const ufbx_material *f : scene->materials) {
    Material x;
    x.name.assign(f->name.data, f->name.length);
    const auto &p = f->pbr;
    float bf = p.base_factor.has_value ? float(p.base_factor.value_real) : 1;
    x.baseTex = tex(p.base_color);
    ufbx_vec3 c = p.base_color.value_vec3;
    if (!p.base_color.has_value) c = {0.8, 0.8, 0.8};
    // Files with a texture often store a black or gray color that should be ignored.
    if (x.baseTex.image >= 0) { c = {1, 1, 1}; bf = 1; }
    x.base = {float(c.x) * bf, float(c.y) * bf, float(c.z) * bf, 1};
    x.metalTex = tex(p.metalness);
    x.metallic = x.metalTex.image >= 0 ? 1 : float(p.metalness.value_real);
    x.roughTex = tex(p.roughness);
    x.roughness = x.roughTex.image >= 0 ? 1 : p.roughness.has_value ? float(p.roughness.value_real) : 0.6f;
    x.roughness = std::max(0.05f, std::min(1.f, x.roughness));
    x.normalTex = tex(p.normal_map);
    x.occlusionTex = tex(p.ambient_occlusion);
    x.emissiveTex = tex(p.emission_color);
    float ef = p.emission_factor.has_value ? float(p.emission_factor.value_real) : 1;
    x.emissive = {float(p.emission_color.value_vec3.x) * ef, float(p.emission_color.value_vec3.y) * ef, float(p.emission_color.value_vec3.z) * ef};
    if (x.emissiveTex.image >= 0) x.emissive = {1, 1, 1};
    x.opacityTex = tex(p.opacity);
    float alpha = 1;
    if (p.opacity.has_value) alpha = p.opacity.value_components >= 3 ? float((p.opacity.value_vec3.x + p.opacity.value_vec3.y + p.opacity.value_vec3.z) / 3) : float(p.opacity.value_real);
    // Fully invisible materials are almost always export mistakes.
    if (alpha > 0.01f && alpha < 0.999f) { x.base[3] = alpha; x.alpha = "blend"; }
    if (x.opacityTex.image >= 0) x.alpha = "mask";
    m.materials.push_back(x);
    m.original = true;
  }
  int plain = int(m.materials.size());
  m.materials.push_back({});

  for (const ufbx_node *node : scene->nodes) m.layers.push_back({std::string(node->name.data, node->name.length), node->parent ? int(node->parent->typed_id) : -1});
  size_t done = 0, total = 0;
  Origin origin;
  for (const ufbx_mesh *mesh : scene->meshes) {
    progress(0.6 + 0.3 * double(done++) / double(scene->meshes.count));
    std::vector<uint32_t> tri(mesh->max_face_triangles * 3);
    Origin local;
    std::vector<size_t> pieces;
    if (fast) for (size_t i = 0; i < mesh->num_faces; i++) pieces.push_back(FastOBJ::piece(mesh, uint32_t(i)));
    // With gaps in the normals, all of them are made new.
    const bool nrm = fast ? shapes.has(2, true, pieces) : mesh->skinned_normal.exists, uv = fast ? shapes.has(1, false, pieces) : mesh->vertex_uv.exists;
    if (fast && !pieces.empty()) { const auto &p = shapes.pos[shapes.corner[0][shapes.pieces[pieces[0]] * 3]]; local.first(p[0], p[1], p[2]); }
    else if (mesh->num_indices) { ufbx_vec3 p = ufbx_get_vertex_vec3(&mesh->skinned_position, 0); local.first(p.x, p.y, p.z); }
    for (const ufbx_node *node : mesh->instances) {
      if (!node->visible) continue;
      Mat4 t;
      if (mesh->skinned_is_local) {
        const ufbx_matrix &g = node->geometry_to_world;
        const ufbx_vec3 cols[4] = {g.cols[0], g.cols[1], g.cols[2], g.cols[3]};
        for (int c = 0; c < 4; c++) { t.m[c * 4] = cols[c].x; t.m[c * 4 + 1] = cols[c].y; t.m[c * 4 + 2] = cols[c].z; }
      }
      Mat4 there = Origin().shift(t, local);
      origin.first(there.m[12], there.m[13], there.m[14]);
      t = origin.shift(t, local);
      for (const ufbx_mesh_part &part : mesh->material_parts) {
        if (!part.num_triangles) continue;
        pieces.clear();
        if (fast) for (uint32_t f : part.face_indices) pieces.push_back(FastOBJ::piece(mesh, f));
        size_t triangles = fast ? 0 : part.num_triangles;
        for (size_t p : pieces) triangles += shapes.pieces[p + 1] - shapes.pieces[p];
        total += triangles;
        if (total > 150000000) throw std::runtime_error("This model is too large to show.");
        const ufbx_material *mat = part.index < node->materials.count ? node->materials[part.index]
                                 : part.index < mesh->materials.count ? mesh->materials[part.index] : nullptr;
        Mesh s;
        s.material = mat ? int(mat->typed_id) : plain;
        bool col = fast ? !shapes.col.empty() : mesh->vertex_color.exists && (obj || !mat);
        if (fast) shapes.fill(s, pieces, local, nrm, uv);
        else { s.pos.reserve(triangles * 3); s.idx.reserve(triangles * 3); }
        if (!fast) for (uint32_t fi : part.face_indices) {
          ufbx_face face = mesh->faces[fi];
          uint32_t cnt = ufbx_triangulate_face(tri.data(), tri.size(), mesh, face) * 3;
          for (uint32_t k = 0; k < cnt; k++) {
            uint32_t ix = tri[k];
            ufbx_vec3 p = ufbx_get_vertex_vec3(&mesh->skinned_position, ix);
            s.idx.push_back(uint32_t(s.pos.size()));
            s.pos.push_back(local(p.x, p.y, p.z));
            if (nrm) { ufbx_vec3 v = ufbx_get_vertex_vec3(&mesh->skinned_normal, ix); s.nrm.push_back({float(v.x), float(v.y), float(v.z)}); }
            if (uv) { ufbx_vec2 v = ufbx_get_vertex_vec2(&mesh->vertex_uv, ix); s.uv[0].push_back({float(v.x), 1 - float(v.y)}); }
            if (col) { ufbx_vec4 v = ufbx_get_vertex_vec4(&mesh->vertex_color, ix); s.col.push_back({srgbToLinear(float(v.x)), srgbToLinear(float(v.y)), srgbToLinear(float(v.z)), 1}); }
          }
        }
        if (col) m.original = true;
        // Share identical corners again. Plain points are welded with the normals.
        if (nrm || uv || col || !fast) shareCorners(s);
        s.layer = int(node->typed_id);
        Mesh out;
        if (s.nrm.empty() && !memcmp(t.m, Mat4().m, sizeof t.m)) out = std::move(s);  // already in place
        else { out.material = s.material; out.layer = s.layer; append(out, s, t); }
        m.meshes.push_back(std::move(out));
      }
    }
  }
  if (m.meshes.empty()) throw std::runtime_error("This file has no 3D geometry to show.");
  if (missing) m.notice = "Some texture files are missing.";
  return m;
}
