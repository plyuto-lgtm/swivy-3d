// Written for Swivy (2026-12-26). It replaces OSD_Parallel_Threads.cxx inside Vendor/lib (Open CASCADE),
// so the meshing of a large part and the other parts share the same threads.
#include "../Crew.h"
#include <OSD_Parallel.hxx>
#include <vector>

void OSD_Parallel::forEachOcct(UniversalIterator& theBegin, UniversalIterator& theEnd, const FunctorInterface& theFunctor, int)
{
  std::vector<UniversalIterator> anItems;
  for (UniversalIterator i = theBegin; i != theEnd; ++i)
  {
    anItems.push_back(i);
  }
  Crew::run(anItems.size(), [&](size_t i) { theFunctor(*anItems[i]); });
}

void OSD_Parallel::forEachExternal(UniversalIterator& theBegin, UniversalIterator& theEnd, const FunctorInterface& theFunctor, int theNbItems)
{
  forEachOcct(theBegin, theEnd, theFunctor, theNbItems);
}
