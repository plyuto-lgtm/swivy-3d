// Finds parts that are the same body in another place. Many CAD apps write every copy of a part in full,
// so a keyboard can hold a hundred equal switches. Only one of them needs repair and a mesh.
#pragma once
#include <BRep_CurveRepresentation.hxx>
#include <BRep_GCurve.hxx>
#include <BRep_TEdge.hxx>
#include <BRep_TFace.hxx>
#include <BRep_TVertex.hxx>
#include <BRep_Tool.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_Circle.hxx>
#include <Geom2d_Ellipse.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Circle.hxx>
#include <Geom_ConicalSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_Ellipse.hxx>
#include <Geom_Line.hxx>
#include <Geom_Plane.hxx>
#include <Geom_SphericalSurface.hxx>
#include <Geom_SurfaceOfLinearExtrusion.hxx>
#include <Geom_SurfaceOfRevolution.hxx>
#include <Geom_ToroidalSurface.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Iterator.hxx>
#include <gp_Trsf.hxx>
#include <optional>
#include <unordered_map>
#include <vector>

/// Everything that describes a body, in a fixed order: its structure, and the numbers that a move changes or keeps.
struct Print {
  std::vector<int> kinds;
  std::vector<gp_XYZ> points, directions;
  std::vector<double> numbers;
  bool known = true;  // false: something inside that is not covered here
  double size = 0;

  size_t key() const {
    size_t h = points.size() * 31 + numbers.size();
    for (int k : kinds) h = (h ^ size_t(k)) * 0x100000001b3 + (h >> 29);
    return h;
  }

  template <class F> Print(const TopoDS_Shape &s, const F &extra) {
    if (!s.Location().IsIdentity()) known = false;
    else walk(s, extra);
    seen = {};
    for (const gp_XYZ &p : points) size = std::max(size, (p - points[0]).Modulus());
  }

  /// The move from this body to the other one, if they are the same.
  std::optional<gp_Trsf> moveTo(const Print &o) const {
    if (!known || !o.known || kinds != o.kinds || points.size() != o.points.size() || directions.size() != o.directions.size() || numbers.size() != o.numbers.size() || points.empty()) return {};
    for (size_t i = 0; i < numbers.size(); i++) if (!(std::abs(numbers[i] - o.numbers[i]) <= 1e-5 * std::max({1., std::abs(numbers[i]), std::abs(o.numbers[i])}))) return {};
    gp_Trsf t;
    t.SetTranslation(gp_Vec(o.points[0] - points[0]));
    if (fits(o, t)) return t;
    // Turned as well: three points far from each other show how.
    size_t b = 0, c = 0;
    double best = 0;
    for (size_t i = 0; i < points.size(); i++) if (double d = (points[i] - points[0]).SquareModulus(); d > best) best = d, b = i;
    best = 0;
    const gp_XYZ line = points[b] - points[0];
    for (size_t i = 0; i < points.size(); i++) if (double d = line.Crossed(points[i] - points[0]).SquareModulus(); d > best) best = d, c = i;
    if (!(best > 1e-6 * line.SquareModulus() * line.SquareModulus())) return {};
    try {
      auto frame = [&](const std::vector<gp_XYZ> &p) { const gp_Dir x(p[b] - p[0]); return gp_Ax3(gp_Pnt(p[0]), gp_Dir((p[b] - p[0]).Crossed(p[c] - p[0])), x); };
      gp_Trsf from, to;
      from.SetTransformation(frame(points));
      to.SetTransformation(frame(o.points));
      t = to.Inverted() * from;
    } catch (const Standard_Failure &) { return {}; }
    if (fits(o, t)) return t;
    return {};
  }

 private:
  std::unordered_map<const void *, int> seen;

  bool fits(const Print &o, const gp_Trsf &t) const {
    const double limit = 1e-10 * size * size;  // one part in 100 000
    for (size_t i = 0; i < points.size(); i++) { gp_XYZ p = points[i]; t.Transforms(p); if (!((p - o.points[i]).SquareModulus() <= limit)) return false; }
    const gp_Mat turn = t.VectorialPart();
    for (size_t i = 0; i < directions.size(); i++) if (!((directions[i].Multiplied(turn) - o.directions[i]).SquareModulus() <= 1e-10)) return false;
    return true;
  }

  // Returns false when this object was already written.
  bool first(const void *p) {
    auto [it, isNew] = seen.try_emplace(p, int(seen.size()));
    kinds.push_back(it->second);
    return isNew;
  }
  void place(const gp_Ax3 &a) { points.push_back(a.Location().XYZ()); directions.push_back(a.Direction().XYZ()); directions.push_back(a.XDirection().XYZ()); directions.push_back(a.YDirection().XYZ()); }
  template <class T> void list(const T &a) { for (auto v : a) numbers.push_back(double(v)); }
  void flat(const gp_XY &p) { numbers.push_back(p.X()); numbers.push_back(p.Y()); }

  void curve(const occ::handle<Geom_Curve> &c) {
    if (c.IsNull()) { kinds.push_back(-1); return; }
    if (!first(c.get())) return;
    if (auto x = occ::down_cast<Geom_Line>(c); !x.IsNull()) { kinds.push_back(1); points.push_back(x->Position().Location().XYZ()); directions.push_back(x->Position().Direction().XYZ()); }
    else if (auto x = occ::down_cast<Geom_Circle>(c); !x.IsNull()) { kinds.push_back(2); place(x->Position()); numbers.push_back(x->Radius()); }
    else if (auto x = occ::down_cast<Geom_Ellipse>(c); !x.IsNull()) { kinds.push_back(3); place(x->Position()); numbers.push_back(x->MajorRadius()); numbers.push_back(x->MinorRadius()); }
    else if (auto x = occ::down_cast<Geom_BSplineCurve>(c); !x.IsNull()) {
      kinds.insert(kinds.end(), {4, x->Degree(), x->IsPeriodic(), x->NbPoles()});
      for (int i = 1; i <= x->NbPoles(); i++) { points.push_back(x->Pole(i).XYZ()); numbers.push_back(x->Weight(i)); }
      list(x->Knots()); list(x->Multiplicities());
    } else if (auto x = occ::down_cast<Geom_TrimmedCurve>(c); !x.IsNull()) { kinds.push_back(5); numbers.push_back(x->FirstParameter()); numbers.push_back(x->LastParameter()); curve(x->BasisCurve()); }
    else known = false;
  }
  void curve(const occ::handle<Geom2d_Curve> &c) {
    if (c.IsNull()) { kinds.push_back(-1); return; }
    if (!first(c.get())) return;
    auto place = [&](const gp_Ax22d &a) { flat(a.Location().XY()); flat(a.XDirection().XY()); flat(a.YDirection().XY()); };
    if (auto x = occ::down_cast<Geom2d_Line>(c); !x.IsNull()) { kinds.push_back(11); flat(x->Location().XY()); flat(x->Direction().XY()); }
    else if (auto x = occ::down_cast<Geom2d_Circle>(c); !x.IsNull()) { kinds.push_back(12); place(x->Position()); numbers.push_back(x->Radius()); }
    else if (auto x = occ::down_cast<Geom2d_Ellipse>(c); !x.IsNull()) { kinds.push_back(13); place(x->Position()); numbers.push_back(x->MajorRadius()); numbers.push_back(x->MinorRadius()); }
    else if (auto x = occ::down_cast<Geom2d_BSplineCurve>(c); !x.IsNull()) {
      kinds.insert(kinds.end(), {14, x->Degree(), x->IsPeriodic(), x->NbPoles()});
      for (int i = 1; i <= x->NbPoles(); i++) { flat(x->Pole(i).XY()); numbers.push_back(x->Weight(i)); }
      list(x->Knots()); list(x->Multiplicities());
    } else if (auto x = occ::down_cast<Geom2d_TrimmedCurve>(c); !x.IsNull()) { kinds.push_back(15); numbers.push_back(x->FirstParameter()); numbers.push_back(x->LastParameter()); curve(x->BasisCurve()); }
    else known = false;
  }
  void surface(const occ::handle<Geom_Surface> &s) {
    if (s.IsNull()) { kinds.push_back(-1); return; }
    if (!first(s.get())) return;
    if (auto x = occ::down_cast<Geom_Plane>(s); !x.IsNull()) { kinds.push_back(21); place(x->Position()); }
    else if (auto x = occ::down_cast<Geom_CylindricalSurface>(s); !x.IsNull()) { kinds.push_back(22); place(x->Position()); numbers.push_back(x->Radius()); }
    else if (auto x = occ::down_cast<Geom_ConicalSurface>(s); !x.IsNull()) { kinds.push_back(23); place(x->Position()); numbers.push_back(x->RefRadius()); numbers.push_back(x->SemiAngle()); }
    else if (auto x = occ::down_cast<Geom_SphericalSurface>(s); !x.IsNull()) { kinds.push_back(24); place(x->Position()); numbers.push_back(x->Radius()); }
    else if (auto x = occ::down_cast<Geom_ToroidalSurface>(s); !x.IsNull()) { kinds.push_back(25); place(x->Position()); numbers.push_back(x->MajorRadius()); numbers.push_back(x->MinorRadius()); }
    else if (auto x = occ::down_cast<Geom_SurfaceOfLinearExtrusion>(s); !x.IsNull()) { kinds.push_back(26); directions.push_back(x->Direction().XYZ()); curve(x->BasisCurve()); }
    else if (auto x = occ::down_cast<Geom_SurfaceOfRevolution>(s); !x.IsNull()) { kinds.push_back(27); points.push_back(x->Location().XYZ()); directions.push_back(x->Direction().XYZ()); curve(x->BasisCurve()); }
    else if (auto x = occ::down_cast<Geom_BSplineSurface>(s); !x.IsNull()) {
      kinds.insert(kinds.end(), {28, x->UDegree(), x->VDegree(), x->IsUPeriodic(), x->IsVPeriodic(), x->NbUPoles(), x->NbVPoles()});
      for (int u = 1; u <= x->NbUPoles(); u++) for (int v = 1; v <= x->NbVPoles(); v++) { points.push_back(x->Pole(u, v).XYZ()); numbers.push_back(x->Weight(u, v)); }
      list(x->UKnots()); list(x->VKnots()); list(x->UMultiplicities()); list(x->VMultiplicities());
    } else known = false;
  }

  template <class F> void walk(const TopoDS_Shape &s, const F &extra) {
    if (!known) return;
    kinds.push_back(100 + int(s.ShapeType()) * 8 + int(s.Orientation()));
    extra(s, numbers);
    if (!first(s.TShape().get())) return;
    if (s.ShapeType() == TopAbs_VERTEX) {
      const auto &v = static_cast<const BRep_TVertex &>(*s.TShape());
      points.push_back(v.Pnt().XYZ());
      numbers.push_back(v.Tolerance());
      return;
    }
    if (s.ShapeType() == TopAbs_EDGE) {
      const auto &e = static_cast<const BRep_TEdge &>(*s.TShape());
      kinds.push_back(e.Degenerated() * 4 + e.SameParameter() * 2 + e.SameRange());
      numbers.push_back(e.Tolerance());
      for (const occ::handle<BRep_CurveRepresentation> &r : e.Curves()) {
        if (!r->Location().IsIdentity()) { known = false; return; }
        const bool on = r->IsCurveOnSurface();
        if (!on && !r->IsCurve3D()) { if (r->IsRegularity()) continue; known = false; return; }
        double from, to;
        static_cast<const BRep_GCurve &>(*r).Range(from, to);
        numbers.push_back(from);
        numbers.push_back(to);
        if (!on) { kinds.push_back(31); curve(r->Curve3D()); continue; }
        kinds.push_back(r->IsCurveOnClosedSurface() ? 33 : 32);
        surface(r->Surface());
        curve(r->PCurve());
        if (r->IsCurveOnClosedSurface()) curve(r->PCurve2());
      }
    }
    if (s.ShapeType() == TopAbs_FACE) {
      const auto &f = static_cast<const BRep_TFace &>(*s.TShape());
      if (!f.Location().IsIdentity()) { known = false; return; }
      kinds.push_back(f.NaturalRestriction());
      numbers.push_back(f.Tolerance());
      surface(f.Surface());
    }
    for (TopoDS_Iterator i(s, false, false); i.More(); i.Next()) {
      if (!i.Value().Location().IsIdentity()) { known = false; return; }
      walk(i.Value(), extra);
    }
    kinds.push_back(99);
  }
};
