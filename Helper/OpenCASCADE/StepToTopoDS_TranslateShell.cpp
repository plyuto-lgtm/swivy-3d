// Created on: 1995-01-03
// Created by: Frederic MAUPAS
// Copyright (c) 1995-1999 Matra Datavision
// Copyright (c) 1999-2014 OPEN CASCADE SAS
//
// This file is part of Open CASCADE Technology software library.
//
// This library is free software; you can redistribute it and/or modify it under
// the terms of the GNU Lesser General Public License version 2.1 as published
// by the Free Software Foundation, with special exception defined in the file
// OCCT_LGPL_EXCEPTION.txt. Consult the file LICENSE_LGPL_21.txt included in OCCT
// distribution for complete text of the license and disclaimer of any warranty.
//
// Alternatively, this file may be used under the terms of Open CASCADE
// commercial license or contractual agreement.

//:   gka 09.04.99: S4136: improving tolerance management

// Changed for Swivy (2026-12-26): the solids of a file are made side by side, see Ahead.
// This file replaces the same one inside Vendor/lib.

#include "../Parallel.h"
#include <Interface_InterfaceModel.hxx>
#include <NCollection_DataMap.hxx>
#include <StepShape_ManifoldSolidBrep.hxx>
#include <StepShape_TopologicalRepresentationItem.hxx>
#include <Transfer_Binder.hxx>
#include <BRep_Builder.hxx>
#include <Message_ProgressScope.hxx>
#include <StdFail_NotDone.hxx>
#include <StepData_Factors.hxx>
#include <StepShape_ConnectedFaceSet.hxx>
#include <StepShape_FaceSurface.hxx>
#include <StepToTopoDS_NMTool.hxx>
#include <StepToTopoDS_Tool.hxx>
#include <StepToTopoDS_TranslateFace.hxx>
#include <StepToTopoDS_TranslateShell.hxx>
#include <StepVisual_TessellatedShell.hxx>
#include <StepVisual_TriangulatedFace.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <Transfer_TransientProcess.hxx>
#include <TransferBRep_ShapeBinder.hxx>

namespace
{
//! The first solid that is asked for starts all solids of the file, each with its own list of results.
//! A result is used when the settings are the same and the solid shares nothing with an earlier one.
//! Then it is exactly what the normal way gives. In all other cases the normal way runs.
struct Ahead
{
  struct Solid
  {
    occ::handle<Transfer_TransientProcess> list;
    TopoDS_Shell                           shell;
    bool                                   done = false;
  };
  const void*                                                 model = nullptr;
  double                                                      precision = 0, tolerance = 0;
  StepData_Factors                                            factors;
  std::vector<Solid>                                          solids;
  NCollection_DataMap<occ::handle<Standard_Transient>, size_t> index;
};
thread_local Ahead* ahead  = nullptr;
thread_local bool   inside = false;  // a solid that is made ahead uses the normal way

bool same(const StepData_Factors& a, const StepData_Factors& b)
{
  return a.LengthFactor() == b.LengthFactor() && a.PlaneAngleFactor() == b.PlaneAngleFactor()
         && a.SolidAngleFactor() == b.SolidAngleFactor() && a.FactorRadianDegree() == b.FactorRadianDegree()
         && a.CascadeUnit() == b.CascadeUnit();
}
} // namespace

//=================================================================================================

StepToTopoDS_TranslateShell::StepToTopoDS_TranslateShell()
    : myError(StepToTopoDS_TranslateShellOther)
{
  done = false;
}

// ============================================================================
// Method  : Init
// Purpose : Init with a ConnectedFaceSet and a Tool
// ============================================================================

void StepToTopoDS_TranslateShell::Init(const occ::handle<StepShape_ConnectedFaceSet>& CFS,
                                       StepToTopoDS_Tool&                             aTool,
                                       StepToTopoDS_NMTool&                           NMTool,
                                       const StepData_Factors&      theLocalFactors,
                                       const Message_ProgressRange& theProgress)
{
  // bug15697
  if (CFS.IsNull())
  {
    return;
  }

  if (!aTool.IsBound(CFS))
  {
    if (!inside && !NMTool.IsActive() && !getenv("MESHC_SERIAL"))
    {
      occ::handle<Transfer_TransientProcess>       aList  = aTool.TransientProcess();
      const occ::handle<Interface_InterfaceModel>& aModel = aList->Model();
      if (!aModel.IsNull() && (!ahead || ahead->model != aModel.get()))
      {
        ahead            = new Ahead; // never cleaned up, like the model itself
        ahead->model     = aModel.get();
        ahead->precision = Precision();
        ahead->tolerance = MaxTol();
        ahead->factors   = theLocalFactors;
        std::vector<occ::handle<StepShape_ConnectedFaceSet>> aShells;
        for (int i = 1; i <= aModel->NbEntities(); i++)
        {
          const occ::handle<Standard_Transient>& anEntity = aModel->Value(i);
          if (anEntity->DynamicType() != STANDARD_TYPE(StepShape_ManifoldSolidBrep))
          {
            continue;
          }
          const occ::handle<StepShape_ConnectedFaceSet> aShell =
            occ::down_cast<StepShape_ManifoldSolidBrep>(anEntity)->Outer();
          if (!aShell.IsNull() && ahead->index.Bind(aShell, aShells.size()))
          {
            aShells.push_back(aShell);
          }
        }
        ahead->solids.resize(aShells.size());
        if (aShells.size() > 1)
        {
          Ahead* A = ahead;
          par(aShells.size(), 1, [&](size_t n, size_t, size_t) {
            Ahead::Solid& aSolid = A->solids[n];
            inside               = true;
            try
            {
              aSolid.list = new Transfer_TransientProcess;
              aSolid.list->SetModel(aModel);
              aSolid.list->SetTraceLevel(aList->TraceLevel());
              NCollection_DataMap<occ::handle<StepShape_TopologicalRepresentationItem>, TopoDS_Shape> aMap;
              StepToTopoDS_Tool           aSolidTool;
              StepToTopoDS_NMTool         aSolidNMTool;
              StepToTopoDS_TranslateShell aShell;
              aSolidTool.Init(aMap, aSolid.list);
              aShell.SetPrecision(A->precision);
              aShell.SetMaxTol(A->tolerance);
              aShell.Init(aShells[n], aSolidTool, aSolidNMTool, A->factors, Message_ProgressRange());
              if (aShell.IsDone())
              {
                aSolid.shell = TopoDS::Shell(aShell.Value());
                aSolid.done  = true;
              }
            }
            catch (Standard_Failure const&)
            {
            }
            inside = false;
          });
        }
      }
      const size_t* aPlace = ahead ? ahead->index.Seek(CFS) : nullptr;
      if (aPlace && ahead->solids[*aPlace].done && ahead->precision == Precision() && ahead->tolerance == MaxTol()
          && same(ahead->factors, theLocalFactors))
      {
        Ahead::Solid& aSolid = ahead->solids[*aPlace];
        const int     aCount = aSolid.list->NbMapped();
        bool          isFree = true;
        for (int i = 1; i <= aCount && isFree; i++)
        {
          isFree = aList->MapIndex(aSolid.list->Mapped(i)) == 0;
        }
        if (isFree)
        {
          for (int i = 1; i <= aCount; i++)
          {
            aList->Bind(aSolid.list->Mapped(i), aSolid.list->MapItem(i));
          }
          myResult = aSolid.shell;
          aTool.Bind(CFS, myResult);
          myError = StepToTopoDS_TranslateShellDone;
          done    = true;
          return;
        }
      }
    }

    BRep_Builder                           B;
    occ::handle<Transfer_TransientProcess> TP = aTool.TransientProcess();

    int          NbFc = CFS->NbCfsFaces();
    TopoDS_Shell Sh;
    B.MakeShell(Sh);
    TopoDS_Face                 F;
    TopoDS_Shape                S;
    occ::handle<StepShape_Face> StepFace;

    StepToTopoDS_TranslateFace myTranFace;
    myTranFace.SetPrecision(Precision()); // gka
    myTranFace.SetMaxTol(MaxTol());

    Message_ProgressScope PS(theProgress, "Face", NbFc);
    for (int i = 1; i <= NbFc && PS.More(); i++, PS.Next())
    {
#ifdef OCCT_DEBUG
      std::cout << "Processing Face : " << i << std::endl;
#endif
      StepFace                                 = CFS->CfsFacesValue(i);
      occ::handle<StepShape_FaceSurface> theFS = occ::down_cast<StepShape_FaceSurface>(StepFace);
      if (!theFS.IsNull())
      {
        myTranFace.Init(theFS, aTool, NMTool, theLocalFactors);
        if (myTranFace.IsDone())
        {
          S = myTranFace.Value();
          F = TopoDS::Face(S);
          B.Add(Sh, F);
        }
        else
        { // Warning only + add FaceSurface file Identifier
          TP->AddWarning(theFS, " a Face from Shell not mapped to TopoDS");
        }
      }
      else
      { // Warning : add identifier
        TP->AddWarning(StepFace, " Face is not of FaceSurface Type; not mapped to TopoDS");
      }
    }
    Sh.Closed(BRep_Tool::IsClosed(Sh));
    myResult = Sh;
    aTool.Bind(CFS, myResult);
    myError = StepToTopoDS_TranslateShellDone;
    done    = true;
  }
  else
  {
    myResult = TopoDS::Shell(aTool.Find(CFS));
    myError  = StepToTopoDS_TranslateShellDone;
    done     = true;
  }
}

// ============================================================================
// Method  : Init
// Purpose : Init with a ConnectedFaceSet and a Tool
// ============================================================================

void StepToTopoDS_TranslateShell::Init(const occ::handle<StepVisual_TessellatedShell>& theTSh,
                                       StepToTopoDS_Tool&                              theTool,
                                       StepToTopoDS_NMTool&                            theNMTool,
                                       const bool              theReadTessellatedWhenNoBRepOnly,
                                       bool&                   theHasGeom,
                                       const StepData_Factors& theLocalFactors,
                                       const Message_ProgressRange& theProgress)
{
  if (theTSh.IsNull())
  {
    return;
  }

  BRep_Builder aB;
  TopoDS_Shell aSh;

  int                   aNb = theTSh->NbItems();
  Message_ProgressScope aPS(theProgress, "Face", theTSh->HasTopologicalLink() ? aNb + 1 : aNb);

  occ::handle<Transfer_TransientProcess> aTP = theTool.TransientProcess();

  if (theTSh->HasTopologicalLink())
  {
    occ::handle<TransferBRep_ShapeBinder> aBinder =
      occ::down_cast<TransferBRep_ShapeBinder>(aTP->Find(theTSh->TopologicalLink()));
    if (!aBinder.IsNull())
    {
      aSh        = aBinder->Shell();
      theHasGeom = true;
    }
  }

  bool aNewShell = false;
  if (aSh.IsNull())
  {
    aB.MakeShell(aSh);
    aNewShell  = true;
    theHasGeom = false;
  }

  StepToTopoDS_TranslateFace aTranTF;
  aTranTF.SetPrecision(Precision());
  aTranTF.SetMaxTol(MaxTol());

  for (int i = 1; i <= aNb && aPS.More(); i++, aPS.Next())
  {
#ifdef OCCT_DEBUG
    std::cout << "Processing Face : " << i << std::endl;
#endif
    occ::handle<StepVisual_TessellatedStructuredItem> anItem = theTSh->ItemsValue(i);
    if (anItem->IsKind(STANDARD_TYPE(StepVisual_TessellatedFace)))
    {
      occ::handle<StepVisual_TessellatedFace> aTFace =
        occ::down_cast<StepVisual_TessellatedFace>(anItem);
      bool aHasFaceGeom = false;
      aTranTF.Init(aTFace,
                   theTool,
                   theNMTool,
                   theReadTessellatedWhenNoBRepOnly,
                   aHasFaceGeom,
                   theLocalFactors);
      if (aTranTF.IsDone())
      {
        if (aNewShell)
        {
          aB.Add(aSh, TopoDS::Face(aTranTF.Value()));
        }
        theHasGeom &= aHasFaceGeom;
      }
      else
      {
        aTP->AddWarning(anItem, " Triangulated face if not mapped to TopoDS");
      }
    }
    else
    {
      aTP->AddWarning(anItem, " Face is not of TriangulatedFace Type; not mapped to TopoDS");
    }
  }

  aSh.Closed(BRep_Tool::IsClosed(aSh));
  myResult = aSh;
  myError  = StepToTopoDS_TranslateShellDone;
  done     = true;
}

//=================================================================================================

const TopoDS_Shape& StepToTopoDS_TranslateShell::Value() const
{
  StdFail_NotDone_Raise_if(!done, "StepToTopoDS_TranslateShell::Value() - no result");
  return myResult;
}

// ============================================================================
// Method  : Error
// Purpose : Return the TranslateShell Error code
// ============================================================================

StepToTopoDS_TranslateShellError StepToTopoDS_TranslateShell::Error() const
{
  return myError;
}
