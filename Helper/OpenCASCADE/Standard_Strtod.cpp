// Written for Swivy. It replaces Standard_Strtod.cxx inside Vendor/lib (Open CASCADE).
// The original shares its memory between calls, so two threads can break each other's numbers.
// Both round to the closest number, so the result is the same.
#include "../Parallel.h"
#include <Standard_CString.hxx>

double Strtod(const char* theStr, char** theNextPtr)
{
  const char* p = theStr;
  while (*p == ' ' || *p == '\t')
  {
    p++;
  }
  if (!digit(*p) && !((*p == '-' || *p == '+' || *p == '.') && (digit(p[1]) || (p[1] == '.' && digit(p[2])))))
  {
    return strtod(theStr, theNextPtr);
  }
  const double v = number(p);
  if (theNextPtr)
  {
    *theNextPtr = const_cast<char*>(p);
  }
  return v;
}
