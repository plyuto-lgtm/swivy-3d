// STEP, IGES and BREP through Open CASCADE.
#include "Zip.h"
#include "Parallel.h"
#include "Copies.h"
#include "Crew.h"
#include "OpenCASCADE/Projections.h"
#include "../Vendor/src/pugixml/pugixml.hpp"
#include <BRepBndLib.hxx>
#include <BRepLib_ToolTriangulatedShape.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepTools.hxx>
#include <BinTools.hxx>
#include <Geom_Plane.hxx>
#include <gp_Quaternion.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <IGESControl_Controller.hxx>
#include <IMeshData_Status.hxx>
#include <Interface_Static.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Message_ProgressScope.hxx>
#include <Quantity_ColorRGBA.hxx>
#include <TDF_Tool.hxx>
#include <TDataStd_Name.hxx>
#include <DESTEP_Parameters.hxx>
#include <TopoDS_Iterator.hxx>
#include <NCollection_DataMap.hxx>
#include <NCollection_Sequence.hxx>
#include <memory>
#include <Poly_Triangulation.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPControl_Controller.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeFix_Shape.hxx>
#include <Standard_Failure.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <dispatch/dispatch.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <functional>
#include <optional>
#include <sstream>
#include <unordered_map>

namespace {
class Progress : public Message_ProgressIndicator {
 public:
  Progress(double from, double to) : from(from), to(to) {}
 protected:
  void Show(const Message_ProgressScope &, const bool) override { progress(from + (to - from) * GetPosition()); }
  double from, to;
};

using Color = std::optional<Quantity_ColorRGBA>;
using ColorMap = NCollection_DataMap<TopoDS_Shape, Quantity_ColorRGBA, TopTools_ShapeMapHasher>;

struct Part {  // one unique shape, in its own coordinates
  size_t number = 0;
  TopoDS_Shape shape;
  ColorMap colors;
  NCollection_DataMap<TopoDS_Shape, std::string, TopTools_ShapeMapHasher> names;
  NCollection_DataMap<TopoDS_Shape, bool, TopTools_ShapeMapHasher> hidden;
  int faces = 0;
  Origin origin;
  bool holes = false;  // a visible face got no triangles
  struct Bucket { int body; Color color; bool own; Mesh mesh; };  // own: the color belongs to the face itself
  std::vector<Bucket> buckets;
  std::vector<std::string> bodies;  // one name per solid
};
struct Instance { size_t part; gp_Trsf t; Color color; int layer; };

Mat4 toMat(const gp_Trsf &t) {
  Mat4 m;
  for (int r = 1; r <= 3; r++) for (int c = 1; c <= 4; c++) m.m[(c - 1) * 4 + r - 1] = t.Value(r, c);
  return m;
}

Color labelColor(const TDF_Label &l) {
  Quantity_ColorRGBA c;
  for (XCAFDoc_ColorType t : {XCAFDoc_ColorSurf, XCAFDoc_ColorGen})
    if (XCAFDoc_ColorTool::GetColor(l, t, c)) return c;
  return {};
}

std::string labelName(const TDF_Label &l) {
  occ::handle<TDataStd_Name> a;
  if (!l.FindAttribute(TDataStd_Name::GetID(), a)) return "";
  const TCollection_ExtendedString &x = a->Get();
  std::string s(size_t(x.LengthOfCString()) + 1, '\0');
  char *p = s.data();
  s.resize(size_t(std::max(0, x.ToUTF8CString(p))));
  while (!s.empty() && s.back() == '\0') s.pop_back();
  // Names that Open CASCADE or an exporter made up.
  for (const char *made : {"COMPOUND", "COMPSOLID", "SOLID", "SHELL", "FACE", "NONE", "0"}) if (s == made) return "";
  return s.rfind("=>[", 0) == 0 ? "" : s;
}

// Many Chinese part libraries save names as GBK, where every character is a pair of high bytes.
bool isGBK(const uint8_t *data, size_t size) {
  bool pairs = false, utf8 = true;
  for (size_t i = 0; i < size; i++) {
    if (data[i] < 0x80) continue;
    size_t n = 0;
    while (i + n < size && data[i + n] >= 0x80) n++;
    int need = 0;
    for (size_t k = 0; k < n; k++) {
      uint8_t c = data[i + k];
      if (need) { utf8 &= (c & 0xC0) == 0x80; need--; }
      else { need = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : 0; utf8 &= need > 0; }
    }
    utf8 &= need == 0;
    pairs |= n >= 2;
    i += n;
  }
  return pairs && !utf8;
}

int countFaces(const TopoDS_Shape &s) { int n = 0; for (TopExp_Explorer e(s, TopAbs_FACE); e.More(); e.Next()) n++; return n; }

occ::handle<ShapeFix_Shape> fixer(const TopoDS_Shape &s) {
  occ::handle<ShapeFix_Shape> fix = new ShapeFix_Shape(s);
  fix->SetPrecision(1e-6);
  fix->SetMinTolerance(1e-7);
  fix->SetMaxTolerance(1);
  return fix;
}

/// The same face with its own borders. The geometry is shared.
TopoDS_Shape ownBorders(const TopoDS_Shape &s, std::unordered_map<const void *, TopoDS_Shape> &made) {
  auto [it, isNew] = made.try_emplace(s.TShape().get());
  if (isNew) {
    TopoDS_Shape c = s.EmptyCopied();
    c.Location(TopLoc_Location());
    c.Orientation(TopAbs_FORWARD);
    BRep_Builder b;
    for (TopoDS_Iterator i(s, false, false); i.More(); i.Next()) b.Add(c, ownBorders(i.Value(), made));
    c.Closed(s.Closed());
    it = made.insert_or_assign(s.TShape().get(), c).first;
  }
  return it->second.Located(s.Location()).Oriented(s.Orientation());
}

/// Most of the repair makes 2D curves that the file left out. Neighbors share edges, so faces cannot be repaired side by side.
/// Here every face is repaired once as a trial on its own copy, only to fill `memory`. The real repair finds its curves there.
void prepare(const Part &p, Projections &memory) {
  std::vector<TopoDS_Shape> faces;
  for (TopExp_Explorer f(p.shape, TopAbs_FACE); f.More(); f.Next()) {
    TopLoc_Location loc;
    const occ::handle<Geom_Surface> &surface = BRep_Tool::Surface(TopoDS::Face(f.Current()), loc);
    if (surface.IsNull() || surface->IsKind(STANDARD_TYPE(Geom_Plane))) continue;
    for (TopExp_Explorer e(f.Current(), TopAbs_EDGE); e.More(); e.Next()) {
      double from, to;
      if (BRep_Tool::CurveOnSurface(TopoDS::Edge(e.Current()), surface, loc, from, to).IsNull()) { faces.push_back(f.Current()); break; }
    }
  }
  if (faces.size() < 8) return;
  Crew::run(faces.size(), [&](size_t n) {
    Projections *before = std::exchange(Projections::current, &memory);
    try {
      std::unordered_map<const void *, TopoDS_Shape> made;
      fixer(ownBorders(faces[n], made))->Perform();
    } catch (const Standard_Failure &) {} catch (const std::exception &) {}
    Projections::current = before;
  });
}

// Open CASCADE normally repairs shapes one by one while it reads the file.
// We switch that off and repair whole parts side by side, which is much faster.
void repair(Part &p) {
  Projections memory;
  if (!getenv("MESHC_SERIAL")) prepare(p, memory);
  occ::handle<ShapeFix_Shape> fix = fixer(p.shape);
  Projections::current = memory.known.empty() ? nullptr : &memory;
  try { fix->Perform(); } catch (...) { Projections::current = nullptr; throw; }
  Projections::current = nullptr;
  TopoDS_Shape fixed = fix->Shape();
  if (fixed.IsNull() || fixed.IsSame(p.shape)) return;
  occ::handle<ShapeBuild_ReShape> ctx = fix->Context();
  ColorMap moved;
  for (ColorMap::Iterator it(p.colors); it.More(); it.Next()) {
    TopoDS_Shape s = it.Key().IsSame(p.shape) ? fixed : ctx->Apply(it.Key());
    if (!s.IsNull()) moved.Bind(s, it.Value());
  }
  p.colors = moved;
  decltype(p.hidden) gone;
  for (decltype(p.hidden)::Iterator it(p.hidden); it.More(); it.Next()) { TopoDS_Shape s = ctx->Apply(it.Key()); if (!s.IsNull()) gone.Bind(s, true); }
  p.hidden = gone;
  decltype(p.names) named;
  for (decltype(p.names)::Iterator it(p.names); it.More(); it.Next()) { TopoDS_Shape s = ctx->Apply(it.Key()); if (!s.IsNull()) named.Bind(s, it.Value()); }
  p.names = named;
  p.shape = fixed;
}

/// Repair takes longer than meshing, and most files need none. A solid is clean when every edge joins exactly two faces
/// that agree about the outside. Then its mesh shows if the outside is really outside, see `shows`.
bool isClean(const TopoDS_Shape &s) {
  struct Uses { int forward = 0, reversed = 0; };
  int solids = 0;
  for (TopExp_Explorer e(s, TopAbs_SOLID); e.More(); e.Next()) solids++;
  if (!solids || TopExp_Explorer(s, TopAbs_SHELL, TopAbs_SOLID).More() || TopExp_Explorer(s, TopAbs_FACE, TopAbs_SHELL).More()) return false;
  for (TopExp_Explorer shell(s, TopAbs_SHELL); shell.More(); shell.Next()) {
    NCollection_DataMap<TopoDS_Shape, Uses, TopTools_ShapeMapHasher> edges;
    for (TopExp_Explorer f(shell.Current(), TopAbs_FACE); f.More(); f.Next()) {
      TopExp_Explorer e(f.Current(), TopAbs_EDGE);
      if (!e.More()) return false;  // no border
      TopLoc_Location loc;
      const occ::handle<Geom_Surface> &surface = BRep_Tool::Surface(TopoDS::Face(f.Current()), loc);
      const bool flat = surface.IsNull() || surface->IsKind(STANDARD_TYPE(Geom_Plane));
      for (; e.More(); e.Next()) {
        const TopoDS_Edge &edge = TopoDS::Edge(e.Current());
        if (BRep_Tool::Degenerated(edge)) continue;
        double from, to;
        if (!flat && BRep_Tool::CurveOnSurface(edge, surface, loc, from, to).IsNull()) return false;  // the repair makes these curves
        if (edge.Orientation() != TopAbs_FORWARD && edge.Orientation() != TopAbs_REVERSED) return false;
        Uses *u = edges.ChangeSeek(edge);
        if (!u) u = edges.Bound(edge, Uses());
        (edge.Orientation() == TopAbs_FORWARD ? u->forward : u->reversed)++;
      }
    }
    for (decltype(edges)::Iterator i(edges); i.More(); i.Next()) if (i.Value().forward != 1 || i.Value().reversed != 1) return false;
  }
  return true;
}

/// Every face has triangles, and every solid holds more than nothing.
bool shows(const TopoDS_Shape &s) {
  for (TopExp_Explorer solid(s, TopAbs_SOLID); solid.More(); solid.Next()) {
    double volume = 0;
    std::optional<gp_XYZ> first;
    for (TopExp_Explorer f(solid.Current(), TopAbs_FACE); f.More(); f.Next()) {
      TopLoc_Location loc;
      const occ::handle<Poly_Triangulation> &t = BRep_Tool::Triangulation(TopoDS::Face(f.Current()), loc);
      if (t.IsNull() || !t->NbTriangles()) return false;
      const gp_Trsf m = loc.Transformation();
      double part = 0;
      for (int i = 1; i <= t->NbTriangles(); i++) {
        int a, b, c;
        t->Triangle(i).Get(a, b, c);
        if (!first) first = t->Node(a).Transformed(m).XYZ();
        const gp_XYZ p = t->Node(a).Transformed(m).XYZ() - *first, q = t->Node(b).Transformed(m).XYZ() - *first, r = t->Node(c).Transformed(m).XYZ() - *first;
        part += p.Dot(q.Crossed(r));
      }
      volume += (f.Current().Orientation() == TopAbs_REVERSED) != (m.VectorialPart().Determinant() < 0) ? -part : part;
    }
    if (!(volume > 0)) return false;
  }
  return true;
}

/// Returns false when the mesher met a problem.
bool tessellate(Part &p, double total, bool parallel) {
  Bnd_Box box;
  BRepBndLib::AddClose(p.shape, box);
  double d = box.IsVoid() ? total : std::sqrt(box.SquareExtent());
  // Fine enough to look round, coarse enough to stay fast.
  double deflection = std::clamp(d * 0.002, total * 0.00005, total * 0.001);
  BRepMesh_IncrementalMesh mesh(p.shape, std::max(deflection, 1e-6), false, 0.35, parallel);
  return mesh.GetStatusFlags() == IMeshData_NoError;
}

void extract(Part &p, double total) {
  Bnd_Box box;
  BRepBndLib::AddClose(p.shape, box);
  if (!box.IsVoid()) { gp_Pnt a = box.CornerMin(); p.origin.first(a.X(), a.Y(), a.Z()); }
  int body = -1;
  auto bucket = [&](const Color &c, bool own) -> Mesh & {
    for (size_t i = p.buckets.size(); i-- && p.buckets[i].body == body;)
      if (Part::Bucket &b = p.buckets[i]; b.own == own && b.color.has_value() == c.has_value() && (!c || b.color->IsEqual(*c))) return b.mesh;
    p.buckets.push_back({body, c, own, {}});
    return p.buckets.back().mesh;
  };
  std::function<void(const TopoDS_Shape &, Color, bool)> walk = [&](const TopoDS_Shape &s, Color inherited, bool solid) {
    if (p.hidden.IsBound(s)) return;
    bool own = s.ShapeType() == TopAbs_FACE && p.colors.IsBound(s);
    if (const Quantity_ColorRGBA *c = p.colors.Seek(s)) inherited = *c;
    else if (!s.Location().IsIdentity()) { if (const Quantity_ColorRGBA *c2 = p.colors.Seek(s.Located(TopLoc_Location()))) inherited = *c2; }
    // A new body starts at every solid, and at every surface outside of one.
    const bool starts = s.ShapeType() == TopAbs_SOLID || (!solid && (s.ShapeType() == TopAbs_SHELL || s.ShapeType() == TopAbs_FACE));
    if (starts) {
      const std::string *name = p.names.Seek(s);
      if (!name) name = p.names.Seek(s.Located(TopLoc_Location()));
      body = int(p.bodies.size());
      p.bodies.push_back(name ? *name : "");
      solid = true;
    }
    if (s.ShapeType() != TopAbs_FACE) {
      if (s.ShapeType() < TopAbs_FACE) for (TopoDS_Iterator it(s); it.More(); it.Next()) walk(it.Value(), inherited, solid);
      return;
    }
    const TopoDS_Face &face = TopoDS::Face(s);
    TopLoc_Location loc;
    const occ::handle<Poly_Triangulation> &tri = BRep_Tool::Triangulation(face, loc);
    if (tri.IsNull() || !tri->NbTriangles()) {
      Bnd_Box fb;
      BRepBndLib::AddClose(face, fb);
      if (!fb.IsVoid() && std::sqrt(fb.SquareExtent()) > total * 0.02) p.holes = true;
      return;
    }
    if (!tri->HasNormals()) BRepLib_ToolTriangulatedShape::ComputeNormals(face, tri);
    gp_Trsf t = loc.Transformation();
    bool rev = face.Orientation() == TopAbs_REVERSED, mirror = t.VectorialPart().Determinant() < 0;
    Mesh &m = bucket(inherited, own);
    uint32_t base = uint32_t(m.pos.size());
    int n = tri->NbNodes();
    for (int i = 1; i <= n; i++) {
      gp_Pnt q = tri->Node(i).Transformed(t);
      m.pos.push_back(p.origin(q.X(), q.Y(), q.Z()));
      gp_Dir d = tri->Normal(i).Transformed(t);
      float k = rev ? -1.f : 1.f;
      m.nrm.push_back({float(d.X()) * k, float(d.Y()) * k, float(d.Z()) * k});
    }
    for (int i = 1; i <= tri->NbTriangles(); i++) {
      int a, b, c;
      tri->Triangle(i).Get(a, b, c);
      if (rev != mirror) std::swap(b, c);
      for (int v : {a, b, c}) m.idx.push_back(base + uint32_t(v - 1));
    }
  };
  walk(p.shape, {}, false);
}
// Repair and meshing change faces and edges in place, so parts that share some of them must not run at the same time.
std::vector<std::vector<Part *>> groups(const std::vector<std::unique_ptr<Part>> &parts) {
  std::vector<size_t> up(parts.size());
  for (size_t i = 0; i < up.size(); i++) up[i] = i;
  auto top = [&](size_t i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; };
  std::unordered_map<const void *, size_t> owner;
  std::vector<TopoDS_Shape> todo;
  for (size_t i = 0; i < parts.size() && parts.size() > 1; i++) {
    todo.push_back(parts[i]->shape);
    while (!todo.empty()) {
      TopoDS_Shape s = std::move(todo.back());
      todo.pop_back();
      auto [it, first] = owner.try_emplace(s.TShape().get(), i);
      if (!first) { up[top(i)] = top(it->second); continue; }
      if (s.ShapeType() < TopAbs_EDGE) for (TopoDS_Iterator k(s, false, false); k.More(); k.Next()) todo.push_back(k.Value());
    }
  }
  std::map<size_t, std::vector<Part *>> sets;
  for (size_t i = 0; i < parts.size(); i++) sets[top(i)].push_back(parts[i].get());
  std::vector<std::vector<Part *>> out;
  for (auto &[k, v] : sets) out.push_back(std::move(v));
  return out;
}

struct Copy { Part *of = nullptr; gp_Trsf move; std::vector<std::string> bodies; };

/// The names of the bodies in the order of `extract`.
std::vector<std::string> bodyNames(const Part &p) {
  std::vector<std::string> out;
  std::function<void(const TopoDS_Shape &)> walk = [&](const TopoDS_Shape &s) {
    if (p.hidden.IsBound(s)) return;
    if (s.ShapeType() >= TopAbs_SOLID && s.ShapeType() <= TopAbs_FACE) {
      const std::string *name = p.names.Seek(s);
      if (!name) name = p.names.Seek(s.Located(TopLoc_Location()));
      out.push_back(name ? *name : "");
    } else if (s.ShapeType() < TopAbs_SOLID) for (TopoDS_Iterator i(s); i.More(); i.Next()) walk(i.Value());
  };
  walk(p.shape);
  return out;
}

/// For every part the earlier part that it repeats, if there is one.
std::vector<Copy> findCopies(const std::vector<std::unique_ptr<Part>> &parts) {
  std::vector<Copy> out(parts.size());
  std::vector<std::optional<Print>> prints(parts.size());
  if (parts.size() < 2) return out;
  par(parts.size(), 1, [&](size_t n, size_t, size_t) {
    const Part &p = *parts[n];
    if (!p.faces) return;
    // Colors and hidden faces belong to the look of a part.
    prints[n].emplace(p.shape, [&](const TopoDS_Shape &s, std::vector<double> &to) {
      const Quantity_ColorRGBA *c = p.colors.IsEmpty() ? nullptr : p.colors.Seek(s);
      if (c) { const Quantity_Color &q = c->GetRGB(); to.insert(to.end(), {q.Red(), q.Green(), q.Blue(), c->Alpha()}); }
      if (!p.hidden.IsEmpty() && p.hidden.IsBound(s)) to.push_back(1);
    });
  });
  std::unordered_map<size_t, std::vector<size_t>> firsts;
  for (size_t n = 0; n < parts.size(); n++) {
    if (!prints[n] || !prints[n]->known) continue;
    std::vector<size_t> &list = firsts[prints[n]->key()];
    for (size_t k : list) if (auto t = prints[k]->moveTo(*prints[n])) { out[n] = {parts[k].get(), *t, bodyNames(*parts[n])}; break; }
    if (!out[n].of && list.size() < 16) list.push_back(n);
  }
  return out;
}

/// FreeCAD files are zip archives: one list of objects, one of their looks, and a BREP file for every shape.
void readFreeCAD(const std::string &path, std::vector<Layer> &layers, const std::function<void(const TopoDS_Shape &, const gp_Trsf &, Color, int)> &add) {
  Zip zip(path, "This FreeCAD file is damaged.");
  struct Object { std::string type, label, file; bool visible = true; Color color; gp_Trsf place; std::string link; std::vector<std::string> group; std::optional<TopoDS_Shape> shape; };
  std::map<std::string, Object> objects;
  std::vector<std::string> order;
  std::vector<uint8_t> buf;
  pugi::xml_document d, look;
  if (!zip.read("Document.xml", buf) || !d.load_buffer(buf.data(), buf.size())) throw std::runtime_error("This FreeCAD file is damaged.");
  auto root = d.child("Document");
  for (auto o : root.child("Objects").children("Object")) { const std::string n = o.attribute("name").value(); objects[n].type = o.attribute("type").value(); order.push_back(n); }
  for (auto o : root.child("ObjectData").children("Object")) {
    auto i = objects.find(o.attribute("name").value());
    if (i == objects.end()) continue;
    Object &x = i->second;
    const bool link = x.type.rfind("App::Link", 0) == 0;
    for (auto p : o.child("Properties").children("Property")) {
      const std::string n = p.attribute("name").value();
      auto v = p.first_child();
      while (v && v.type() != pugi::node_element) v = v.next_sibling();
      if (n == "Label") x.label = v.attribute("value").value();
      if (n == "Shape") x.file = p.child("Part").attribute("file").value();
      if (n == "Visibility") x.visible = v.attribute("value").as_bool(true);
      if (n == "Group") for (auto l : p.child("LinkList").children("Link")) x.group.push_back(l.attribute("value").value());
      if (n == "LinkedObject") x.link = *v.attribute("name").value() ? v.attribute("name").value() : v.attribute("value").value();
      if (n == (link ? "LinkPlacement" : "Placement")) {
        auto num = [&](const char *k, double other) { return v.attribute(k).as_double(other); };
        gp_Quaternion q(num("Q0", 0), num("Q1", 0), num("Q2", 0), num("Q3", 1));
        if (q.SquareNorm() > 1e-12) x.place.SetRotation(q.Normalized());
        x.place.SetTranslationPart(gp_Vec(num("Px", 0), num("Py", 0), num("Pz", 0)));
      }
    }
  }
  progress(0.05);
  if (zip.read("GuiDocument.xml", buf) && look.load_buffer(buf.data(), buf.size()))
    for (auto o : look.child("Document").child("ViewProviderData").children("ViewProvider")) {
      auto i = objects.find(o.attribute("name").value());
      if (i == objects.end()) continue;
      Object &x = i->second;
      std::optional<uint32_t> packed;
      double clear = 0;
      for (auto p : o.child("Properties").children("Property")) {
        const std::string n = p.attribute("name").value();
        if (n == "Visibility") x.visible = p.child("Bool").attribute("value").as_bool(true);
        if (n == "ShapeColor") packed = p.child("PropertyColor").attribute("value").as_uint();
        if (n == "Transparency") clear = p.child("Integer").attribute("value").as_double() / 100;
        // Newer files keep a list of materials: how many, then ambient and diffuse color of the first.
        if (n == "ShapeAppearance" && zip.read(p.child("MaterialList").attribute("file").value(), buf) && buf.size() >= 12) { uint32_t c; memcpy(&c, &buf[8], 4); packed = c; }
      }
      if (packed) x.color = Quantity_ColorRGBA(Quantity_Color((*packed >> 24) / 255., (*packed >> 16 & 255) / 255., (*packed >> 8 & 255) / 255., Quantity_TOC_sRGB), float(std::clamp(1 - clear, 0.05, 1.)));
    }
  size_t visits = 0;
  std::function<void(const std::string &, gp_Trsf, Color, int, int)> visit = [&](const std::string &name, gp_Trsf t, Color c, int parent, int depth) {
    auto i = objects.find(name);
    if (i == objects.end() || depth > 64 || ++visits > 100000) return;
    Object &x = i->second;
    const int layer = int(layers.size());
    layers.push_back({x.label.empty() ? name : x.label, parent});
    if (!x.link.empty()) {
      auto to = objects.find(x.link);
      if (to == objects.end()) return;
      // A link puts its own place where the one of the object was. Shapes have theirs inside.
      const bool shape = !to->second.file.empty();
      visit(x.link, t * x.place * (shape || to->second.type == "App::Part" ? to->second.place.Inverted() : gp_Trsf()), c, layer, depth + 1);
      if (!x.label.empty() && layers.size() > size_t(layer) + 1) layers[size_t(layer) + 1].name = x.label;
      return;
    }
    if (!x.file.empty()) {
      if (!x.shape) {
        x.shape.emplace();
        BRep_Builder b;
        if (zip.read(x.file, buf)) {
          std::istringstream text(std::string(buf.begin(), buf.end()));
          try { if (x.file.size() > 4 && x.file.substr(x.file.size() - 4) == ".bin") BinTools::Read(*x.shape, text); else BRepTools::Read(*x.shape, text, b); } catch (const Standard_Failure &) { x.shape.emplace(); }
        }
      }
      if (!x.shape->IsNull()) add(*x.shape, t, c ? c : x.color, layer);
      return;  // a body shows its result and not its steps
    }
    if (x.type == "App::Part") t = t * x.place;
    for (const std::string &k : x.group) if (auto o = objects.find(k); o != objects.end() && o->second.visible) visit(k, t, c, layer, depth + 1);
  };
  std::map<std::string, bool> inside;
  for (auto &[n, x] : objects) for (const std::string &k : x.group) inside[k] = true;
  for (size_t i = 0; i < order.size(); i++) {
    if (!inside.count(order[i]) && objects[order[i]].visible) visit(order[i], gp_Trsf(), {}, -1, 0);
    progress(0.05 + 0.35 * double(i + 1) / double(order.size()));
  }
}
}  // namespace

Model loadCAD(const std::string &path, const std::string &kind) {
  Message::DefaultMessenger()->ChangePrinters().Clear();
  std::vector<std::unique_ptr<Part>> parts;
  std::vector<Instance> instances;
  std::vector<Layer> layers;
  auto addPart = [&](const TopoDS_Shape &s) {
    auto p = std::make_unique<Part>();
    p->shape = s;
    p->faces = countFaces(s);
    p->number = parts.size();
    parts.push_back(std::move(p));
    return parts.size() - 1;
  };
  occ::handle<TDocStd_Document> doc;
  bool cut = false;
  try {
    if (kind == "brep") {
      TopoDS_Shape s;
      BRep_Builder b;
      if (!BRepTools::Read(s, path.c_str(), b) || s.IsNull()) throw std::runtime_error("This BREP file is damaged.");
      addPart(s);
      layers.push_back({});
      instances.push_back({0, gp_Trsf(), {}, 0});
    } else if (kind == "fcstd") {
      readFreeCAD(path, layers, [&](const TopoDS_Shape &s, const gp_Trsf &t, Color c, int layer) { if (countFaces(s)) instances.push_back({addPart(s), t, c, layer}); });
    } else {
      doc = new TDocStd_Document("BinXCAF");
      XCAFDoc_DocumentTool::Set(doc->Main());
      XCAFDoc_DocumentTool::SetLengthUnit(doc, 0.001);
      progress(0.02);
      occ::handle<Progress> ind = new Progress(0.2, 0.4);
      if (kind == "step") {
        STEPControl_Controller::Init();
        Interface_Static::SetRVal("read.encoderegularity.angle", 0);  // marks smooth edges, which only drawings need
        STEPCAFControl_Reader &r = *new STEPCAFControl_Reader;  // never cleaned up, because that is slow
        r.SetNameMode(true); r.SetLayerMode(true); r.SetPropsMode(false); r.SetGDTMode(false); r.SetMatMode(false); r.SetViewMode(false); r.SetMetaMode(false); r.SetProductMetaMode(false);
        DESTEP_Parameters params;
        params.ReadSubshapeNames = true;
        Mapped f(path);
        std::vector<uint8_t> plain;
        if (isGzip(f.data, f.size)) plain = gunzip(f.data, f.size);
        else if (isZip(f.data, f.size) && !Zip(path, "This STEP file is damaged.").readEnding({".stp", ".step", ".p21"}, plain)) throw std::runtime_error("This file has no STEP model inside.");
        if (plain.empty() ? isGBK(f.data, f.size) : isGBK(plain.data(), plain.size())) params.ReadCodePage = Resource_FormatType_GBK;
        IFSelect_ReturnStatus read;
        if (plain.empty()) read = r.ReadFile(path.c_str(), params);
        else {
          std::istringstream text(std::string(plain.begin(), plain.end()));
          plain = {};
          read = r.ChangeReader().ReadStream("model.stp", params, text);
        }
        if (read != IFSelect_RetDone) throw std::runtime_error("This STEP file is damaged.");
        r.SetShapeProcessFlags({});  // see repair()
        progress(0.2);
        if (!r.Transfer(doc, ind->Start())) throw std::runtime_error("This STEP file has no shapes to show.");
      } else {
        IGESControl_Controller::Init();
        IGESCAFControl_Reader r;
        r.SetNameMode(true); r.SetLayerMode(false);
        if (r.ReadFile(path.c_str()) != IFSelect_RetDone) throw std::runtime_error("This IGES file is damaged.");
        progress(0.2);
        if (!r.Transfer(doc, ind->Start())) throw std::runtime_error("This IGES file has no shapes to show.");
      }
      progress(0.4);
      occ::handle<XCAFDoc_ShapeTool> shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
      std::map<std::string, size_t> known;
      // `layer` is set after a reference, so an instance and its part make one row.
      std::function<void(const TDF_Label &, gp_Trsf, Color, int, int, int)> visit = [&](const TDF_Label &l, gp_Trsf t, Color inherited, int parent, int layer, int depth) {
        if (depth > 64 || !XCAFDoc_ColorTool::IsVisible(l)) return;
        if (layer < 0) {
          layer = int(layers.size());
          layers.push_back({labelName(l), parent});
        } else if (std::string n = labelName(l); !n.empty()) layers[size_t(layer)].name = n;
        // A color set on an instance or assembly wins over the part's own color.
        Color c = inherited ? inherited : labelColor(l);
        if (XCAFDoc_ShapeTool::IsReference(l)) {
          TDF_Label ref;
          if (!XCAFDoc_ShapeTool::GetReferredShape(l, ref)) return;
          visit(ref, t * XCAFDoc_ShapeTool::GetLocation(l).Transformation(), c, parent, layer, depth + 1);
          return;
        }
        if (XCAFDoc_ShapeTool::IsAssembly(l)) {
          NCollection_Sequence<TDF_Label> comps;
          XCAFDoc_ShapeTool::GetComponents(l, comps);
          for (int i = 1; i <= comps.Length(); i++) visit(comps.Value(i), t, inherited, layer, -1, depth + 1);
          return;
        }
        TCollection_AsciiString entry;
        TDF_Tool::Entry(l, entry);
        auto it = known.find(entry.ToCString());
        if (it == known.end()) {
          TopoDS_Shape s = XCAFDoc_ShapeTool::GetShape(l);
          if (s.IsNull()) return;
          size_t id = addPart(s);
          if (Color own = labelColor(l)) parts[id]->colors.Bind(s, *own);
          NCollection_Sequence<TDF_Label> subs;
          XCAFDoc_ShapeTool::GetSubShapes(l, subs);
          for (int i = 1; i <= subs.Length(); i++) {
            if (!XCAFDoc_ColorTool::IsVisible(subs.Value(i))) parts[id]->hidden.Bind(XCAFDoc_ShapeTool::GetShape(subs.Value(i)), true);
            if (std::string n = labelName(subs.Value(i)); !n.empty()) parts[id]->names.Bind(XCAFDoc_ShapeTool::GetShape(subs.Value(i)), n);
            if (Color sc = labelColor(subs.Value(i))) parts[id]->colors.Bind(XCAFDoc_ShapeTool::GetShape(subs.Value(i)), *sc);
          }
          it = known.emplace(entry.ToCString(), id).first;
        }
        instances.push_back({it->second, t, inherited, layer});
      };
      NCollection_Sequence<TDF_Label> roots;
      shapes->GetFreeShapes(roots);
      for (int i = 1; i <= roots.Length(); i++) visit(roots.Value(i), gp_Trsf(), {}, -1, -1, 0);
    }
  } catch (const Standard_Failure &) {
    throw std::runtime_error("This CAD file could not be read. It may be damaged.");
  }
  if (instances.empty()) throw std::runtime_error("This CAD file has no shapes to show.");

  Bnd_Box all;
  for (const Instance &i : instances) {
    Bnd_Box b;
    BRepBndLib::AddClose(parts[i.part]->shape, b);
    if (!b.IsVoid()) all.Add(b.Transformed(i.t));
  }
  double total = all.IsVoid() ? 100 : std::sqrt(all.SquareExtent());

  // After a crash the app tries once more with everything on one thread.
  const bool serial = getenv("MESHC_SERIAL") != nullptr;
  const std::vector<Copy> copies = serial ? std::vector<Copy>(parts.size()) : findCopies(parts);
  std::vector<std::vector<Part *>> work;
  auto faces = [](const std::vector<Part *> &s) { int n = 0; for (Part *p : s) n += p->faces; return n; };
  for (std::vector<Part *> &set : groups(parts)) {
    std::erase_if(set, [&](const Part *p) { return !p->faces || copies[p->number].of; });
    if (!set.empty()) work.push_back(std::move(set));
  }
  std::stable_sort(work.begin(), work.end(), [&](const auto &a, const auto &b) { return faces(a) > faces(b); });
  const bool broken = kind != "brep" && kind != "fcstd";
  auto attempt = [](const std::function<bool()> &f) { try { return f(); } catch (const Standard_Failure &) {} catch (const std::exception &) {} return false; };
  Steps steps(0.4, 0.95, work.size());
  // Repair and mesh each part in one go, so one slow part never holds up the others.
  Crew::run(work.size(), [&](size_t i) {
    for (Part *p : work[i]) attempt([&] {
      const bool wide = p->faces > 100;  // its faces are worth more than one core
      if (!broken || !attempt([&] { return isClean(p->shape) && tessellate(*p, total, wide) && shows(p->shape); })) {
        if (broken) attempt([&] { BRepTools::Clean(p->shape); repair(*p); return true; });
        tessellate(*p, total, wide);
      }
      extract(*p, total);
      return true;
    });
    steps.next();
  });
  progress(0.95);

  Model m;
  m.up = "z";
  m.metersPerUnit = 0.001;
  m.layers = std::move(layers);
  std::map<std::array<float, 4>, int> mats;
  size_t tris = 0;
  for (const Instance &i : instances) for (auto &b : (copies[i.part].of ? *copies[i.part].of : *parts[i.part]).buckets) tris += b.mesh.idx.size() / 3;
  if (tris > 150000000) throw std::runtime_error("This model is too large to show.");
  std::map<int, Mesh> merged;
  size_t lost = 0;
  Origin origin;
  for (const Instance &i : instances) {
    const Copy &copy = copies[i.part];
    Part &p = copy.of ? *copy.of : *parts[i.part];
    Mat4 t = toMat(copy.of ? i.t * copy.move : i.t), there = Origin().shift(t, p.origin);
    origin.first(there.m[12], there.m[13], there.m[14]);
    t = origin.shift(t, p.origin);
    if (p.holes) m.notice = "Some surfaces could not be shown.";
    if (p.buckets.empty() && p.faces) lost++;
    const int first = int(m.layers.size());
    for (const std::string &name : copy.of && copy.bodies.size() == p.bodies.size() ? copy.bodies : p.bodies) m.layers.push_back({name, i.layer});
    for (auto &b : p.buckets) {
      b.mesh.layer = first + b.body;
      // Logos and marked faces keep their own color when the whole part is repainted.
      Color c = i.color && !(b.own && p.buckets.size() > 1) ? i.color : b.color;
      std::array<float, 4> k{0.55f, 0.57f, 0.6f, 1};
      if (c) { const Quantity_Color &q = c->GetRGB(); k = {float(q.Red()), float(q.Green()), float(q.Blue()), c->Alpha()}; m.original = true; }
      auto it = mats.find(k);
      if (it == mats.end()) {
        Material x;
        x.base = k;
        x.roughness = 0.45f;
        if (k[3] < 0.999f) x.alpha = "blend";
        it = mats.emplace(k, int(m.materials.size())).first;
        m.materials.push_back(x);
      }
      Mesh &dst = merged[it->second];
      dst.material = it->second;
      append(dst, b.mesh, t);
    }
  }
  for (auto &[k, mesh] : merged) m.meshes.push_back(std::move(mesh));
  if (m.meshes.empty()) throw std::runtime_error("This CAD file has no surfaces to show.");
  if (lost) m.notice = "Some parts could not be shown.";
  return m;
}
