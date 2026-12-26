// Created on: 1993-06-15
// Created by: Didier PIFFAULT
// Copyright (c) 1993-1999 Matra Datavision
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

// Changed for Swivy (2026-12-26): the circles of a cell lie next to each other in memory, so a search is many times faster.
// The found circles and their order are the same. This file replaces the same one inside Vendor/lib.

#include "BRepMesh_CircleTool.hxx"
#include <arm_neon.h>
#include <vector>
#include <BRepMesh_GeomTool.hxx>
#include <gp_Circ2d.hxx>
#include <Precision.hxx>
#include <BRepMesh_Circle.hxx>
#include <BRepMesh_CircleInspector.hxx>

//=================================================================================================

BRepMesh_CircleTool::BRepMesh_CircleTool(const occ::handle<NCollection_IncAllocator>& theAllocator)
    : myGrid(nullptr),
      myAllocator(theAllocator),
      myCellFilter(10.0, theAllocator),
      mySelector(Precision::PConfusion(), 64, theAllocator)
{
}

//=================================================================================================

BRepMesh_CircleTool::BRepMesh_CircleTool(const int theReservedSize,
                                         const occ::handle<NCollection_IncAllocator>& theAllocator)
    : myGrid(nullptr),
      myAllocator(theAllocator),
      myCellFilter(10.0, theAllocator),
      mySelector(Precision::PConfusion(), std::max(theReservedSize, 64), theAllocator)
{
}

//=================================================================================================

//! The circles of one cell, oldest first. Memory comes from the allocator of the tool and is never freed on its own.
struct BRepMesh_CircleCell
{
  double* data = nullptr; // x of all, y of all, squared radius of all
  int*    id   = nullptr;
  int     count    = 0;
  int     capacity = 0;
  int     next     = 64; // clean up at this size
};

struct BRepMesh_CircleGrid
{
  BRepMesh_CircleCell* cells;
  int                  fromX, fromY, countX, countY;
  double               sizeX, sizeY;
};

//=================================================================================================

void BRepMesh_CircleTool::makeGrid(const double theSizeX, const double theSizeY)
{
  myGrid            = nullptr;
  const double aX0  = myFaceMin.X() / theSizeX, aX1 = myFaceMax.X() / theSizeX;
  const double aY0  = myFaceMin.Y() / theSizeY, aY1 = myFaceMax.Y() / theSizeY;
  const double aBig = 1e9;
  if (!(std::abs(aX0) < aBig && std::abs(aX1) < aBig && std::abs(aY0) < aBig && std::abs(aY1) < aBig && aX0 <= aX1 && aY0 <= aY1))
  {
    return;
  }
  const double aCount = double(int(aX1) - int(aX0) + 1) * double(int(aY1) - int(aY0) + 1);
  if (aCount > 65536)
  {
    return;
  }
  myGrid         = static_cast<BRepMesh_CircleGrid*>(myAllocator->Allocate(sizeof(BRepMesh_CircleGrid)));
  *myGrid        = {nullptr, int(aX0), int(aY0), int(aX1) - int(aX0) + 1, int(aY1) - int(aY0) + 1, theSizeX, theSizeY};
  const size_t n = size_t(aCount);
  myGrid->cells  = static_cast<BRepMesh_CircleCell*>(myAllocator->Allocate(sizeof(BRepMesh_CircleCell) * n));
  std::uninitialized_fill_n(myGrid->cells, n, BRepMesh_CircleCell());
}

//=================================================================================================

void BRepMesh_CircleTool::bind(const int theIndex, const gp_XY& theLocation, const double theRadius)
{
  BRepMesh_Circle aCirle(theLocation, theRadius);

  // compute coords
  double aMaxX = std::min(theLocation.X() + theRadius, myFaceMax.X());
  double aMinX = std::max(theLocation.X() - theRadius, myFaceMin.X());
  double aMaxY = std::min(theLocation.Y() + theRadius, myFaceMax.Y());
  double aMinY = std::max(theLocation.Y() - theRadius, myFaceMin.Y());

  gp_XY aMinPnt(aMinX, aMinY);
  gp_XY aMaxPnt(aMaxX, aMaxY);

  mySelector.Bind(theIndex, aCirle);
  if (!myGrid)
  {
    myCellFilter.Add(theIndex, aMinPnt, aMaxPnt);
    return;
  }
  const int aX0 = int(aMinX / myGrid->sizeX) - myGrid->fromX, aX1 = int(aMaxX / myGrid->sizeX) - myGrid->fromX;
  const int aY0 = int(aMinY / myGrid->sizeY) - myGrid->fromY, aY1 = int(aMaxY / myGrid->sizeY) - myGrid->fromY;
  for (int y = std::max(aY0, 0); y <= std::min(aY1, myGrid->countY - 1); y++)
  {
    for (int x = std::max(aX0, 0); x <= std::min(aX1, myGrid->countX - 1); x++)
    {
      BRepMesh_CircleCell& aCell = myGrid->cells[size_t(y) * size_t(myGrid->countX) + size_t(x)];
      const int            c     = aCell.capacity;
      if (aCell.count >= aCell.next)
      {
        // Forget removed circles.
        int n = 0;
        for (int i = 0; i < aCell.count; i++)
        {
          if (mySelector.Circle(aCell.id[i]).Radius() < 0.)
          {
            continue;
          }
          aCell.id[n]           = aCell.id[i];
          aCell.data[n]         = aCell.data[i];
          aCell.data[c + n]     = aCell.data[c + i];
          aCell.data[2 * c + n] = aCell.data[2 * c + i];
          n++;
        }
        aCell.count = n;
        aCell.next  = std::max(64, 2 * n);
      }
      if (aCell.count == c)
      {
        const int c1    = std::max(8, 2 * c);
        double*   aData = static_cast<double*>(myAllocator->Allocate(sizeof(double) * 3 * size_t(c1)));
        int*      anId  = static_cast<int*>(myAllocator->Allocate(sizeof(int) * size_t(c1)));
        for (int k = 0; k < 3; k++)
        {
          std::copy_n(aCell.data + k * c, aCell.count, aData + k * c1);
        }
        std::copy_n(aCell.id, aCell.count, anId);
        aCell.data     = aData;
        aCell.id       = anId;
        aCell.capacity = c1;
      }
      const int n = aCell.count++, s = aCell.capacity;
      aCell.id[n]           = theIndex;
      aCell.data[n]         = theLocation.X();
      aCell.data[s + n]     = theLocation.Y();
      aCell.data[2 * s + n] = theRadius * theRadius;
    }
  }
}

//=================================================================================================

void BRepMesh_CircleTool::Bind(const int theIndex, const gp_Circ2d& theCircle)
{
  gp_XY  aCoord  = theCircle.Location().Coord();
  double aRadius = theCircle.Radius();
  bind(theIndex, aCoord, aRadius);
}

//=================================================================================================

bool BRepMesh_CircleTool::MakeCircle(const gp_XY& thePoint1,
                                     const gp_XY& thePoint2,
                                     const gp_XY& thePoint3,
                                     gp_XY&       theLocation,
                                     double&      theRadius)
{
  static const double aPrecision   = Precision::PConfusion();
  static const double aSqPrecision = aPrecision * aPrecision;

  const gp_XY  aFirstEdge  = thePoint2 - thePoint1;
  const gp_XY  aSecondEdge = thePoint3 - thePoint1;
  const double aSqMod2     = aFirstEdge.SquareModulus();
  const double aSqMod3     = aSecondEdge.SquareModulus();
  if ((thePoint3 - thePoint2).SquareModulus() < aSqPrecision || aSqMod3 < aSqPrecision
      || aSqMod2 < aSqPrecision)
  {
    return false;
  }

  const double aD = 2.0 * (aFirstEdge ^ aSecondEdge);
  if (std::abs(aD) < gp::Resolution())
  {
    return false;
  }

  // Squared edge lengths avoid cancellation from absolute coordinates.
  const double aInvD = 1.0 / aD;
  theLocation.SetCoord(
    thePoint1.X() + (aSqMod2 * aSecondEdge.Y() - aSqMod3 * aFirstEdge.Y()) * aInvD,
    thePoint1.Y() + (aFirstEdge.X() * aSqMod3 - aSecondEdge.X() * aSqMod2) * aInvD);

  theRadius = std::sqrt(std::max(std::max((thePoint1 - theLocation).SquareModulus(),
                                          (thePoint2 - theLocation).SquareModulus()),
                                 (thePoint3 - theLocation).SquareModulus()))
              + 2 * RealEpsilon();

  return true;
}

//=================================================================================================

bool BRepMesh_CircleTool::Bind(const int    theIndex,
                               const gp_XY& thePoint1,
                               const gp_XY& thePoint2,
                               const gp_XY& thePoint3)
{
  gp_XY  aLocation;
  double aRadius;
  if (!MakeCircle(thePoint1, thePoint2, thePoint3, aLocation, aRadius))
  {
    return false;
  }

  bind(theIndex, aLocation, aRadius);
  return true;
}

//=================================================================================================

void BRepMesh_CircleTool::Delete(const int theIndex)
{
  BRepMesh_Circle& aCircle = mySelector.Circle(theIndex);
  if (aCircle.Radius() > 0.)
  {
    aCircle.SetRadius(-1);
  }
}

//=================================================================================================

IMeshData::ListOfInteger& BRepMesh_CircleTool::Select(const gp_XY& thePoint)
{
  mySelector.SetPoint(thePoint);
  if (!myGrid)
  {
    myCellFilter.Inspect(thePoint, mySelector);
    return mySelector.GetShotCircles();
  }
  const int x = int(thePoint.X() / myGrid->sizeX) - myGrid->fromX, y = int(thePoint.Y() / myGrid->sizeY) - myGrid->fromY;
  if (x < 0 || y < 0 || x >= myGrid->countX || y >= myGrid->countY)
  {
    return mySelector.GetShotCircles();
  }
  // A quick look at eight circles at a time, newest first. It lets a little too much through; the selector has the last word.
  const BRepMesh_CircleCell& aCell = myGrid->cells[size_t(y) * size_t(myGrid->countX) + size_t(x)];
  const double *             aX = aCell.data, *aY = aX + aCell.capacity, *aR = aY + aCell.capacity;
  const float64x2_t          aPX = vdupq_n_f64(thePoint.X()), aPY = vdupq_n_f64(thePoint.Y());
  const float64x2_t          aMore = vdupq_n_f64(1. + 1e-12), aTol = vdupq_n_f64(1e-13);
  int                        i     = aCell.count;
  for (; i >= 8; i -= 8)
  {
    uint64x2_t aHit[4];
    for (int k = 0; k < 4; k++)
    {
      const int         j  = i - 8 + 2 * k;
      const float64x2_t dx = vsubq_f64(aPX, vld1q_f64(aX + j)), dy = vsubq_f64(aPY, vld1q_f64(aY + j));
      const float64x2_t d  = vfmaq_f64(vmulq_f64(dx, dx), dy, dy);
      aHit[k]              = vcleq_f64(d, vfmaq_f64(aTol, vld1q_f64(aR + j), aMore));
    }
    const uint64x2_t anAny = vorrq_u64(vorrq_u64(aHit[0], aHit[1]), vorrq_u64(aHit[2], aHit[3]));
    if (vgetq_lane_u64(anAny, 0) | vgetq_lane_u64(anAny, 1))
    {
      uint64_t aFlags[8];
      for (int k = 0; k < 4; k++)
      {
        vst1q_u64(aFlags + 2 * k, aHit[k]);
      }
      for (int k = 7; k >= 0; k--)
      {
        if (aFlags[k])
        {
          mySelector.Inspect(aCell.id[i - 8 + k]);
        }
      }
    }
  }
  while (i-- > 0)
  {
    mySelector.Inspect(aCell.id[i]);
  }
  return mySelector.GetShotCircles();
}

//=================================================================================================

void BRepMesh_CircleTool::MocBind(const int theIndex)
{
  BRepMesh_Circle aNullCir(gp::Origin2d().Coord(), -1.);
  mySelector.Bind(theIndex, aNullCir);
}
