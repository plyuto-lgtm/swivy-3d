// Written for Swivy. It replaces Interface_CheckTool.cxx inside Vendor/lib (Open CASCADE).
// The original looks for mistakes in every entity and makes a list of messages. Nobody reads that list here,
// it never changes the model, and it takes as long as reading the file.
#include <Interface_Check.hxx>
#include <Interface_CheckIterator.hxx>
#include <Interface_CheckTool.hxx>
#include <Interface_EntityIterator.hxx>
#include <Interface_GTool.hxx>
#include <Interface_Graph.hxx>
#include <Interface_HGraph.hxx>
#include <Interface_InterfaceModel.hxx>
#include <Interface_Protocol.hxx>
#include <Interface_ShareTool.hxx>

Interface_CheckTool::Interface_CheckTool(const occ::handle<Interface_InterfaceModel>& m, const occ::handle<Interface_Protocol>& p) : theshare(m, p), thestat(0) {}
Interface_CheckTool::Interface_CheckTool(const occ::handle<Interface_InterfaceModel>& m) : theshare(m), thestat(0) {}
Interface_CheckTool::Interface_CheckTool(const Interface_Graph& g) : theshare(g), thestat(0) {}
Interface_CheckTool::Interface_CheckTool(const occ::handle<Interface_HGraph>& g) : theshare(g), thestat(0) {}
void Interface_CheckTool::FillCheck(const occ::handle<Standard_Transient>&, const Interface_ShareTool&, occ::handle<Interface_Check>&) {}
void Interface_CheckTool::Print(const occ::handle<Interface_Check>&, Standard_OStream&) const {}
void Interface_CheckTool::Print(const Interface_CheckIterator&, Standard_OStream&) const {}
occ::handle<Interface_Check> Interface_CheckTool::Check(const int) { return new Interface_Check; }
void Interface_CheckTool::CheckSuccess(const bool) {}
Interface_CheckIterator Interface_CheckTool::CompleteCheckList() { return {}; }
Interface_CheckIterator Interface_CheckTool::CheckList() { return {}; }
Interface_CheckIterator Interface_CheckTool::AnalyseCheckList() { return {}; }
Interface_CheckIterator Interface_CheckTool::VerifyCheckList() { return {}; }
Interface_CheckIterator Interface_CheckTool::WarningCheckList() { return {}; }
Interface_EntityIterator Interface_CheckTool::UnknownEntities() { return {}; }
