// STEP, IGES and BREP through Open CASCADE.
#include "Model.h"
#include <BRepBndLib.hxx>
#include <BRepLib_ToolTriangulatedShape.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <IGESControl_Controller.hxx>
#include <Interface_Static.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Message_ProgressScope.hxx>
#include <OSD_Parallel.hxx>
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
bool isGBK(const std::string &path) {
  Mapped f(path);
  bool pairs = false, utf8 = true;
  for (size_t i = 0; i < f.size; i++) {
    if (f.data[i] < 0x80) continue;
    size_t n = 0;
    while (i + n < f.size && f.data[i + n] >= 0x80) n++;
    int need = 0;
    for (size_t k = 0; k < n; k++) {
      uint8_t c = f.data[i + k];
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

// Open CASCADE normally repairs shapes one by one while it reads the file.
// We switch that off and repair whole parts side by side, which is much faster.
void repair(Part &p) {
  occ::handle<ShapeFix_Shape> fix = new ShapeFix_Shape(p.shape);
  fix->SetPrecision(1e-6);
  fix->SetMinTolerance(1e-7);
  fix->SetMaxTolerance(1);
  fix->Perform();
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

void tessellate(Part &p, double total, bool parallel) {
  Bnd_Box box;
  BRepBndLib::AddClose(p.shape, box);
  double d = box.IsVoid() ? total : std::sqrt(box.SquareExtent());
  // Fine enough to look round, coarse enough to stay fast.
  double deflection = std::clamp(d * 0.002, total * 0.00005, total * 0.001);
  BRepMesh_IncrementalMesh(p.shape, std::max(deflection, 1e-6), false, 0.35, parallel);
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
    } else {
      doc = new TDocStd_Document("BinXCAF");
      XCAFDoc_DocumentTool::Set(doc->Main());
      XCAFDoc_DocumentTool::SetLengthUnit(doc, 0.001);
      progress(0.02);
      occ::handle<Progress> ind = new Progress(0.2, 0.4);
      if (kind == "step") {
        STEPControl_Controller::Init();
        STEPCAFControl_Reader r;
        r.SetNameMode(true); r.SetLayerMode(true); r.SetPropsMode(false); r.SetGDTMode(false); r.SetMatMode(false); r.SetViewMode(false); r.SetMetaMode(false); r.SetProductMetaMode(false);
        DESTEP_Parameters params;
        params.ReadSubshapeNames = true;
        if (isGBK(path)) params.ReadCodePage = Resource_FormatType_GBK;
        if (r.ReadFile(path.c_str(), params) != IFSelect_RetDone) throw std::runtime_error("This STEP file is damaged.");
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
  bool serial = getenv("MESHC_SERIAL") != nullptr;
  using Set = std::vector<Part *>;
  auto each = [&](std::vector<Set> &v, double from, double to, void (^f)(Part *)) {
    auto faces = [](const Set &s) { int n = 0; for (Part *p : s) n += p->faces; return n; };
    std::stable_sort(v.begin(), v.end(), [&](const Set &a, const Set &b) { return faces(a) > faces(b); });
    Set *list = v.data();
    __block std::atomic<size_t> done{0};
    std::atomic<size_t> *d = &done;
    size_t n = v.size();
    static std::mutex lock;
    void (^one)(size_t) = ^(size_t i) {
      for (Part *p : list[i]) try { f(p); } catch (const Standard_Failure &) {} catch (const std::exception &) {}
      double k = double(d->fetch_add(1) + 1) / double(n);
      std::lock_guard<std::mutex> g(lock);
      progress(from + (to - from) * k);
    };
    if (serial) for (size_t i = 0; i < n; i++) one(i);
    else dispatch_apply(n, DISPATCH_APPLY_AUTO, one);
  };
  // Repair and mesh each part in one go, so one slow part never holds up the others.
  // Very large parts use every core one by one.
  std::vector<Set> small, large;
  for (Set &set : groups(parts)) {
    Set a, b;
    for (Part *p : set) (p->faces <= 1500 || serial ? a : b).push_back(p);
    if (!a.empty()) small.push_back(a);
    if (!b.empty()) large.push_back(b);
  }
  const bool broken = kind != "brep";
  each(small, 0.4, large.empty() ? 0.95 : 0.8, ^(Part *p) {
    if (broken) try { repair(*p); } catch (const Standard_Failure &) {} catch (const std::exception &) {}
    tessellate(*p, total, false);
    extract(*p, total);
  });
  if (broken) each(large, 0.8, 0.85, ^(Part *p) { repair(*p); });
  for (Set &set : large) for (Part *p : set) try { tessellate(*p, total, true); extract(*p, total); } catch (const Standard_Failure &) {} catch (const std::exception &) {}
  progress(0.95);

  Model m;
  m.up = "z";
  m.metersPerUnit = 0.001;
  m.layers = std::move(layers);
  std::map<std::array<float, 4>, int> mats;
  size_t tris = 0;
  for (const Instance &i : instances) for (auto &b : parts[i.part]->buckets) tris += b.mesh.idx.size() / 3;
  if (tris > 150000000) throw std::runtime_error("This model is too large to show.");
  std::map<int, Mesh> merged;
  size_t lost = 0;
  Origin origin;
  for (const Instance &i : instances) {
    Part &p = *parts[i.part];
    Mat4 t = toMat(i.t), there = Origin().shift(t, p.origin);
    origin.first(there.m[12], there.m[13], there.m[14]);
    t = origin.shift(t, p.origin);
    if (p.holes) m.notice = "Some surfaces could not be shown.";
    if (p.buckets.empty() && p.faces) lost++;
    const int first = int(m.layers.size());
    for (const std::string &name : p.bodies) m.layers.push_back({name, i.layer});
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
