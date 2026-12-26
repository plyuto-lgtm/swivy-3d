// Reads the shapes of an OBJ file on all cores. Groups and materials are left to ufbx: it gets a tiny
// copy of the file, where every piece between two group or material lines is only one triangle.
#pragma once
#include "../Vendor/src/ufbx.h"
#include "Parallel.h"

struct FastOBJ {
  /// False when the file holds something unusual. Then ufbx has to read all of it.
  bool read(const std::string &path);

  std::string outline;            // the tiny copy
  std::vector<size_t> pieces;     // where every piece starts, in triangles. One more at the end.
  Array<std::array<double, 3>> pos;
  Array<std::array<float, 2>> uv;
  Array<Vec3> nrm;
  Array<std::array<float, 4>> col;  // empty when the file has no vertex colors
  Array<uint32_t> corner[3];        // position, UV and normal of every triangle corner. UINT32_MAX: none.

  /// The piece that a face of the tiny copy stands for.
  static size_t piece(const ufbx_mesh *mesh, uint32_t face) { return size_t(ufbx_get_vertex_vec3(&mesh->vertex_position, mesh->faces[face].index_begin).x); }
  /// True when all corners of these pieces have a UV (1) or a normal (2), or when any has one.
  bool has(int kind, bool all, const std::vector<size_t> &list) const;
  /// Fills one mesh with the corners of these pieces. Every piece can be used once.
  void fill(Mesh &out, const std::vector<size_t> &list, const Origin &origin, bool n, bool t);
};
