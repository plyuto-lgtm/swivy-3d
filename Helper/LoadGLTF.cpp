#define CGLTF_IMPLEMENTATION
#include "../Vendor/src/cgltf.h"
#include "../Vendor/src/meshopt/meshoptimizer.h"
#include "Model.h"
#include <draco/compression/decode.h>
#include <filesystem>
#include <memory>
#include <set>

static std::string dirOf(const std::string &p) { return std::filesystem::path(p).parent_path().string(); }

// Decoded views use malloc because cgltf_free releases them.
static void decodeMeshopt(cgltf_data *d) {
  for (size_t i = 0; i < d->buffer_views_count; i++) {
    cgltf_buffer_view &v = d->buffer_views[i];
    if (!v.has_meshopt_compression) continue;
    const cgltf_meshopt_compression &c = v.meshopt_compression;
    if (!c.buffer || !c.buffer->data || c.offset + c.size > c.buffer->size || c.count * c.stride > (4ull << 30)) throw std::runtime_error("This glTF file is damaged.");
    const uint8_t *src = static_cast<const uint8_t *>(c.buffer->data) + c.offset;
    void *dst = malloc(c.count * c.stride + 1);
    if (!dst) throw std::bad_alloc();
    v.data = dst;
    int rc = c.mode == cgltf_meshopt_compression_mode_attributes ? meshopt_decodeVertexBuffer(dst, c.count, c.stride, src, c.size)
           : c.mode == cgltf_meshopt_compression_mode_triangles ? meshopt_decodeIndexBuffer(dst, c.count, c.stride, src, c.size)
                                                                : meshopt_decodeIndexSequence(dst, c.count, c.stride, src, c.size);
    if (rc != 0) throw std::runtime_error("This glTF file is damaged.");
    if (c.filter == cgltf_meshopt_compression_filter_octahedral) meshopt_decodeFilterOct(dst, c.count, c.stride);
    if (c.filter == cgltf_meshopt_compression_filter_quaternion) meshopt_decodeFilterQuat(dst, c.count, c.stride);
    if (c.filter == cgltf_meshopt_compression_filter_exponential) meshopt_decodeFilterExp(dst, c.count, c.stride);
  }
}

template <int N> static Array<std::array<float, N>> read(const cgltf_accessor *a) {
  size_t have = cgltf_num_components(a->type);
  if (!a->buffer_view && a->count > 150000000) throw std::runtime_error("This model is too large to show.");
  Array<std::array<float, N>> out(a->count, std::array<float, N>{});
  if (have == N) { cgltf_accessor_unpack_floats(a, out.data()->data(), a->count * N); return out; }  // also applies sparse values
  std::vector<float> all(a->count * have);
  cgltf_accessor_unpack_floats(a, all.data(), all.size());
  for (size_t i = 0; i < a->count; i++)
    for (size_t k = 0; k < N; k++) out[i][k] = k < have ? all[i * have + k] : k == 3 ? 1 : 0;
  return out;
}

template <int N> static Array<std::array<float, N>> readDraco(const draco::Mesh &g, int id) {
  Array<std::array<float, N>> out;
  const draco::PointAttribute *a = g.GetAttributeByUniqueId(uint32_t(id));
  if (!a) return out;
  out.resize(g.num_points());
  for (draco::PointIndex i(0); i < g.num_points(); ++i) {
    float v[4] = {0, 0, 0, 1};
    a->ConvertValue<float>(a->mapped_index(i), int8_t(std::min<int>(4, a->num_components())), v);
    for (int k = 0; k < N; k++) out[i.value()][size_t(k)] = v[k];
  }
  return out;
}

Model loadGLTF(const std::string &path) {
  cgltf_options opt{};
  cgltf_data *raw = nullptr;
  cgltf_result rc = cgltf_parse_file(&opt, path.c_str(), &raw);
  if (rc != cgltf_result_success) throw std::runtime_error("This is not a valid glTF file.");
  std::unique_ptr<cgltf_data, void (*)(cgltf_data *)> data(raw, cgltf_free);
  rc = cgltf_load_buffers(&opt, raw, path.c_str());
  if (rc == cgltf_result_file_not_found) throw std::runtime_error("This glTF file needs its .bin file. Put both in the same folder.");
  if (rc != cgltf_result_success || cgltf_validate(raw) != cgltf_result_success) throw std::runtime_error("This glTF file is damaged.");
  decodeMeshopt(raw);
  progress(0.2);

  Model m;
  m.metersPerUnit = 1;
  m.original = raw->materials_count > 0;
  std::string dir = dirOf(path);
  bool missing = false, basis = false;
  for (size_t i = 0; i < raw->images_count; i++) {
    const cgltf_image &im = raw->images[i];
    Image out;
    if (im.buffer_view) {
      if (const uint8_t *p = cgltf_buffer_view_data(im.buffer_view)) out.data.assign(p, p + im.buffer_view->size);
    } else if (im.uri && !strncmp(im.uri, "data:", 5)) {
      if (const char *c = strstr(im.uri, ";base64,")) {
        c += 8;
        size_t n = strlen(c) / 4 * 3;
        size_t len = strlen(c);
        while (len && c[len - 1] == '=') { len--; n--; }
        void *b = nullptr;
        if (cgltf_load_buffer_base64(&opt, n, c, &b) == cgltf_result_success) { out.data.assign(static_cast<uint8_t *>(b), static_cast<uint8_t *>(b) + n); free(b); }
      }
    } else if (im.uri) {
      std::string u = im.uri;
      u.resize(cgltf_decode_uri(u.data()));
      out.path = resolveTexture(path, u);
      missing |= out.path.empty();
    }
    m.images.push_back(std::move(out));
  }

  auto tex = [&](const cgltf_texture_view &v) {
    TexRef r;
    if (!v.texture) return r;
    const cgltf_image *im = v.texture->has_webp && v.texture->webp_image ? v.texture->webp_image : v.texture->image;
    if (!im) { basis |= v.texture->has_basisu; return r; }
    r.image = int(im - raw->images);
    r.uvSet = v.has_transform && v.transform.has_texcoord ? v.transform.texcoord : v.texcoord;
    if (r.uvSet > 1) r.uvSet = 0;
    if (v.has_transform) r.transform = {v.transform.offset[0], v.transform.offset[1], v.transform.scale[0], v.transform.scale[1], v.transform.rotation};
    if (const cgltf_sampler *s = v.texture->sampler) {
      r.clampS = int(s->wrap_s) == 33071; r.clampT = int(s->wrap_t) == 33071; r.nearest = int(s->mag_filter) == 9728;
    }
    return r;
  };
  for (size_t i = 0; i < raw->materials_count; i++) {
    const cgltf_material &g = raw->materials[i];
    Material x;
    if (g.name) x.name = g.name;
    x.base = {1, 1, 1, 1};
    x.metallic = 1; x.roughness = 1;
    if (g.has_pbr_metallic_roughness) {
      const auto &p = g.pbr_metallic_roughness;
      std::copy(p.base_color_factor, p.base_color_factor + 4, x.base.begin());
      x.metallic = p.metallic_factor; x.roughness = p.roughness_factor;
      x.baseTex = tex(p.base_color_texture);
      x.metalTex = x.roughTex = tex(p.metallic_roughness_texture);
      x.packedMR = x.metalTex.image >= 0;
    } else if (g.has_pbr_specular_glossiness) {
      const auto &p = g.pbr_specular_glossiness;
      std::copy(p.diffuse_factor, p.diffuse_factor + 4, x.base.begin());
      x.metallic = 0; x.roughness = 1 - p.glossiness_factor;
      x.baseTex = tex(p.diffuse_texture);
    }
    x.normalTex = tex(g.normal_texture);
    x.normalScale = g.normal_texture.texture ? g.normal_texture.scale : 1;
    x.occlusionTex = tex(g.occlusion_texture);
    x.emissiveTex = tex(g.emissive_texture);
    float es = g.has_emissive_strength ? g.emissive_strength.emissive_strength : 1;
    for (int k = 0; k < 3; k++) x.emissive[size_t(k)] = g.emissive_factor[k] * es;
    x.unlit = g.unlit;
    x.cutoff = g.alpha_cutoff;
    x.alpha = g.alpha_mode == cgltf_alpha_mode_blend ? "blend" : g.alpha_mode == cgltf_alpha_mode_mask ? "mask" : "opaque";
    // Glass: approximated with plain transparency.
    if (g.has_transmission && g.transmission.transmission_factor > 0.05f) {
      x.alpha = "blend";
      x.base[3] = std::min(x.base[3], 1 - 0.75f * g.transmission.transmission_factor);
    }
    m.materials.push_back(x);
  }
  int plain = int(m.materials.size());
  Material def;
  m.materials.push_back(def);

  for (size_t i = 0; i < raw->nodes_count; i++) {
    const cgltf_node &n = raw->nodes[i];
    const char *name = n.name ? n.name : n.mesh && n.mesh->name ? n.mesh->name : "";
    m.layers.push_back({name, n.parent ? int(n.parent - raw->nodes) : -1});
  }
  size_t total = 0;
  Origin origin;
  auto addNode = [&](const cgltf_node &node, const Mat4 *instance) {
    Mat4 world;
    float w[16];
    cgltf_node_transform_world(&node, w);
    for (int k = 0; k < 16; k++) world.m[k] = w[k];
    if (instance) world = world * *instance;
    origin.first(world.m[12], world.m[13], world.m[14]);
    world = origin.shift(world, {});
    std::vector<Mat4> joints;
    if (const cgltf_skin *s = node.skin) {
      for (size_t j = 0; j < s->joints_count; j++) {
        Mat4 jw, ib;
        cgltf_node_transform_world(s->joints[j], w);
        for (int k = 0; k < 16; k++) jw.m[k] = w[k];
        if (s->inverse_bind_matrices && cgltf_accessor_read_float(s->inverse_bind_matrices, j, w, 16)) for (int k = 0; k < 16; k++) ib.m[k] = w[k];
        joints.push_back(origin.shift(jw * ib, {}));
      }
    }
    for (size_t pi = 0; pi < node.mesh->primitives_count; pi++) {
      const cgltf_primitive &p = node.mesh->primitives[pi];
      bool strip = p.type == cgltf_primitive_type_triangle_strip, fan = p.type == cgltf_primitive_type_triangle_fan;
      bool points = p.type == cgltf_primitive_type_points;
      if (p.type != cgltf_primitive_type_triangles && !strip && !fan && !points) continue;
      Mesh s;
      s.points = points;
      s.material = p.material ? int(p.material - raw->materials) : plain;
      Array<std::array<float, 3>> pos, nrm;
      Array<std::array<float, 4>> jt, wt;
      std::unique_ptr<draco::Mesh> dm;
      if (p.has_draco_mesh_compression) {
        const auto &dc = p.draco_mesh_compression;
        draco::DecoderBuffer b;
        b.Init(reinterpret_cast<const char *>(cgltf_buffer_view_data(dc.buffer_view)), dc.buffer_view->size);
        draco::Decoder dec;
        auto res = dec.DecodeMeshFromBuffer(&b);
        if (!res.ok()) throw std::runtime_error("The compressed geometry in this glTF file is damaged.");
        dm = std::move(res).value();
        for (draco::FaceIndex f(0); f < dm->num_faces(); ++f) for (int k = 0; k < 3; k++) s.idx.push_back(dm->face(f)[k].value());
      }
      for (size_t ai = 0; ai < p.attributes_count; ai++) {
        const cgltf_attribute &a = p.attributes[ai];
        int di = -1;
        if (dm) for (size_t q = 0; q < p.draco_mesh_compression.attributes_count; q++)
          if (!strcmp(p.draco_mesh_compression.attributes[q].name, a.name)) di = int(cgltf_accessor_index(raw, p.draco_mesh_compression.attributes[q].data));
        auto r2 = [&] { return di >= 0 ? readDraco<2>(*dm, di) : read<2>(a.data); };
        auto r3 = [&] { return di >= 0 ? readDraco<3>(*dm, di) : read<3>(a.data); };
        auto r4 = [&] { return di >= 0 ? readDraco<4>(*dm, di) : read<4>(a.data); };
        if (a.type == cgltf_attribute_type_position) pos = r3();
        else if (a.type == cgltf_attribute_type_normal) nrm = r3();
        else if (a.type == cgltf_attribute_type_texcoord && a.index < 2) s.uv[a.index] = r2();
        else if (a.type == cgltf_attribute_type_color && a.index == 0) s.col = r4();
        else if (a.type == cgltf_attribute_type_joints && a.index == 0) jt = r4();
        else if (a.type == cgltf_attribute_type_weights && a.index == 0) wt = r4();
      }
      if (pos.empty()) continue;
      size_t n = pos.size();
      // Morph targets at their default weights.
      const cgltf_float *mw = node.weights_count ? node.weights : node.mesh->weights;
      size_t mwn = node.weights_count ? node.weights_count : node.mesh->weights_count;
      for (size_t t = 0; t < p.targets_count && t < mwn; t++) {
        if (mw[t] == 0) continue;
        for (size_t ai = 0; ai < p.targets[t].attributes_count; ai++) {
          const cgltf_attribute &a = p.targets[t].attributes[ai];
          if (a.type != cgltf_attribute_type_position || a.data->count != n) continue;
          auto dlt = read<3>(a.data);
          for (size_t i = 0; i < n; i++) for (size_t k = 0; k < 3; k++) pos[i][k] += mw[t] * dlt[i][k];
        }
      }
      s.pos.resize(n);
      memcpy(s.pos.data(), pos.data(), n * 12);
      if (nrm.size() == n && !points) { s.nrm.resize(n); memcpy(s.nrm.data(), nrm.data(), n * 12); }
      for (auto &u : s.uv) if (u.size() != n) u.clear();
      if (s.col.size() != n) s.col.clear();
      if (!s.col.empty()) m.original = true;
      // The format says: opaque materials ignore every alpha value, also in vertex colors.
      if (!p.material || p.material->alpha_mode == cgltf_alpha_mode_opaque) for (auto &c : s.col) c[3] = 1;
      if (!dm) {
        Array<uint32_t> ix;
        size_t c = p.indices ? p.indices->count : n;
        ix.resize(c);
        if (!p.indices) for (size_t i = 0; i < c; i++) ix[i] = uint32_t(i);
        else if (p.indices->is_sparse) { auto v = read<1>(p.indices); for (size_t i = 0; i < c; i++) ix[i] = uint32_t(v[i][0]); }
        else cgltf_accessor_unpack_indices(p.indices, ix.data(), 4, c);
        if (strip) { for (size_t i = 2; i < c; i++) { bool o = i % 2; s.idx.insert(s.idx.end(), {ix[i - 2], ix[i - (o ? 0 : 1)], ix[i - (o ? 1 : 0)]}); } }
        else if (fan) { for (size_t i = 2; i < c; i++) s.idx.insert(s.idx.end(), {ix[0], ix[i - 1], ix[i]}); }
        else s.idx = std::move(ix);
      }
      if (!points) s.idx.resize(s.idx.size() / 3 * 3);
      for (uint32_t i : s.idx) if (i >= n) throw std::runtime_error("This glTF file is damaged.");
      if (!joints.empty() && jt.size() == n && wt.size() == n) {
        for (size_t i = 0; i < n; i++) {
          Mat4 b;
          double sum = 0;
          for (double &v : b.m) v = 0;
          for (size_t k = 0; k < 4; k++) {
            size_t j = size_t(jt[i][k]);
            if (wt[i][k] <= 0 || j >= joints.size()) continue;
            sum += wt[i][k];
            for (int q = 0; q < 16; q++) b.m[q] += wt[i][k] * joints[j].m[q];
          }
          if (sum <= 0) continue;
          for (double &v : b.m) v /= sum;
          s.pos[i] = b.point(s.pos[i]);
          if (!s.nrm.empty()) s.nrm[i] = b.normal(s.nrm[i]);
        }
      }
      total += s.idx.size() / 3;
      if (total > 150000000) throw std::runtime_error("This model is too large to show.");
      Mesh out;
      out.points = s.points; out.material = s.material; out.layer = int(&node - raw->nodes);
      append(out, s, joints.empty() ? world : Mat4());
      m.meshes.push_back(std::move(out));
    }
  };
  auto visit = [&](const cgltf_node &node) {
    if (!node.mesh) return;
    if (!node.has_mesh_gpu_instancing) { addNode(node, nullptr); return; }
    const cgltf_accessor *t = nullptr, *r = nullptr, *s = nullptr;
    for (size_t i = 0; i < node.mesh_gpu_instancing.attributes_count; i++) {
      const auto &a = node.mesh_gpu_instancing.attributes[i];
      if (!strcmp(a.name, "TRANSLATION")) t = a.data;
      if (!strcmp(a.name, "ROTATION")) r = a.data;
      if (!strcmp(a.name, "SCALE")) s = a.data;
    }
    size_t c = t ? t->count : r ? r->count : s ? s->count : 0;
    for (size_t i = 0; i < c; i++) {
      cgltf_node tmp{};
      tmp.scale[0] = tmp.scale[1] = tmp.scale[2] = 1; tmp.rotation[3] = 1;
      tmp.has_translation = tmp.has_rotation = tmp.has_scale = true;
      if (t) cgltf_accessor_read_float(t, i, tmp.translation, 3);
      if (r) cgltf_accessor_read_float(r, i, tmp.rotation, 4);
      if (s) cgltf_accessor_read_float(s, i, tmp.scale, 3);
      float w[16];
      cgltf_node_transform_local(&tmp, w);
      Mat4 im;
      for (int k = 0; k < 16; k++) im.m[k] = w[k];
      addNode(node, &im);
    }
  };
  // Only nodes in the default scene. Without scenes, show everything.
  const cgltf_scene *scene = raw->scene ? raw->scene : raw->scenes_count ? raw->scenes : nullptr;
  if (scene) {
    std::vector<const cgltf_node *> stack(scene->nodes, scene->nodes + scene->nodes_count);
    std::set<const cgltf_node *> seen;
    size_t done = 0;
    while (!stack.empty()) {
      const cgltf_node *n = stack.back();
      stack.pop_back();
      if (!seen.insert(n).second) continue;
      visit(*n);
      progress(0.2 + 0.6 * double(++done) / double(raw->nodes_count));
      for (size_t i = 0; i < n->children_count; i++) stack.push_back(n->children[i]);
    }
  } else for (size_t i = 0; i < raw->nodes_count; i++) visit(raw->nodes[i]);
  if (m.meshes.empty()) throw std::runtime_error("This glTF file has no geometry.");
  if (basis) m.notice = "Some textures use the KTX2 format and can’t be shown.";
  if (missing) m.notice = "Some texture files are missing.";
  return m;
}
