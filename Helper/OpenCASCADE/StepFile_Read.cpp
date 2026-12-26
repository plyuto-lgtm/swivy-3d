// Created on: 1991-08-30
// Created by: Christian CAILLET
// Copyright (c) 1991-1999 Matra Datavision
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

// Changed for Swivy (2026-12-26): the text and the entities are read on all cores, see Split and Reader.
// This file replaces the same one inside Vendor/lib.

#include "../Parallel.h"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <StepFile_Read.hxx>

#include <StepFile_ReadData.hxx>

#include <Interface_Check.hxx>
#include <Interface_InterfaceError.hxx>
#include <Interface_ParamType.hxx>
#include <Interface_Protocol.hxx>

#include <StepData_FileRecognizer.hxx>
#include <StepData_Protocol.hxx>
#include <StepData_StepModel.hxx>
#include <StepData_StepReaderData.hxx>
#include <StepData_StepReaderTool.hxx>
#include <StepData_ReadWriteModule.hxx>
#include <Interface_GeneralLib.hxx>
#include <Interface_GeneralModule.hxx>
#include <Interface_ReaderLib.hxx>
#include <Interface_ReaderModule.hxx>
#include <unordered_map>

#include <Standard_ErrorHandler.hxx>
#include <Standard_Failure.hxx>

#include <Message.hxx>
#include <Message_Messenger.hxx>

#include <OSD_FileSystem.hxx>
#include <OSD_Timer.hxx>

#include "step.tab.hxx"

#include <cstdio>
#include <mutex>

#ifdef OCCT_DEBUG
  #define CHRONOMESURE
#endif

namespace
{
static std::mutex& GetGlobalReadMutex()
{
  static std::mutex THE_GLOBAL_READ_MUTEX;
  return THE_GLOBAL_READ_MUTEX;
}

//! The text of a file, cut where a new entity starts. Every piece can be read alone, as a small STEP file.
struct Split
{
  const char*                                 text = nullptr;
  size_t                                      size = 0;
  std::vector<std::pair<size_t, size_t>>      pieces;
  bool                                        isPlain = false; // no special signs in names

  ~Split()
  {
    if (text)
    {
      munmap(const_cast<char*>(text), size);
    }
  }

  Split(const char* theName)
  {
    const int   aFile = open(theName, O_RDONLY);
    struct stat anInfo;
    if (aFile < 0)
    {
      return;
    }
    if (fstat(aFile, &anInfo) == 0 && anInfo.st_size > 0)
    {
      void* aMap = mmap(nullptr, size_t(anInfo.st_size), PROT_READ, MAP_PRIVATE, aFile, 0);
      if (aMap != MAP_FAILED)
      {
        text = static_cast<const char*>(aMap);
        size = size_t(anInfo.st_size);
      }
    }
    close(aFile);
    constexpr size_t THE_PIECE = 1 << 20;
    if (!text || size < 2 * THE_PIECE || getenv("MESHC_SERIAL"))
    {
      return;
    }
    // A cut is safe outside of quoted text. Files with scopes or with comments after the header are read in one piece.
    const size_t      aCount = size / THE_PIECE;
    std::vector<char> anOdd(aCount), aBad(aCount), aSlash(aCount);
    par(aCount, 1, [&](size_t c, size_t, size_t) {
      const char* p = text + c * THE_PIECE;
      const char* e = c + 1 == aCount ? text + size : p + THE_PIECE;
      size_t      n = 0, slash = 0, bad = 0;
      for (const char* q = p; q < e; q++)
      {
        n += *q == '\'';
        slash += *q == '\\';
        bad += *q == 0 || (*q == '&' && (e - q < 6 || strncasecmp(q, "&SCOPE", 6) == 0));
      }
      anOdd[c]  = char(n & 1);
      aSlash[c] = slash > 0;
      aBad[c]   = bad > 0 || memmem(p, size_t(std::min(e + 1, text + size) - p), "/*", 2) != nullptr;
      if (c == 0 && aBad[c] && !bad)
      {
        const void* aData = memmem(p, size_t(e - p), "DATA;", 5);
        aBad[c]           = !aData || memmem(aData, size_t(e + 1 - static_cast<const char*>(aData)), "/*", 2) != nullptr;
      }
    });
    isPlain          = true;
    bool   isInside  = false;
    size_t aStart    = 0;
    for (size_t c = 0; c < aCount; c++)
    {
      if (aBad[c])
      {
        pieces.clear();
        isPlain = false;
        return;
      }
      isPlain = isPlain && !aSlash[c];
      if (c > 0)
      {
        bool        isText = isInside;
        const char* p      = text + c * THE_PIECE;
        const char* e      = c + 1 == aCount ? text + size : p + THE_PIECE;
        for (; p < e; p++)
        {
          if (*p == '\'')
          {
            isText = !isText;
          }
          if (isText || *p != ';')
          {
            continue;
          }
          const char* q = p + 1;
          while (q < e && (*q == '\n' || *q == '\r' || *q == ' '))
          {
            q++;
          }
          if (q < e && *q == '#')
          {
            pieces.push_back({aStart, size_t(q - text)});
            aStart = size_t(q - text);
            break;
          }
        }
      }
      isInside = isInside != bool(anOdd[c]);
    }
    if (isInside || pieces.empty())
    {
      pieces.clear();
      return;
    }
    pieces.push_back({aStart, size});
    // The first piece must hold the header, and only the last one the end.
    const auto& aFirst = pieces.front();
    if (!memmem(text, aFirst.second, "DATA;", 5) && !memmem(text, aFirst.second, "data;", 5))
    {
      pieces.clear();
    }
  }
};

//! Three texts, read as one.
struct Joined : std::streambuf
{
  std::pair<const char*, size_t> part[3];
  int                            next = 0;

  int_type underflow() override
  {
    while (next < 3)
    {
      auto [p, n] = part[next++];
      if (n)
      {
        char* q = const_cast<char*>(p);
        setg(q, q, q + n);
        return traits_type::to_int_type(*q);
      }
    }
    return traits_type::eof();
  }
};

bool readPiece(StepFile_ReadData& theData, const char* theText, size_t theSize, bool isFirst, bool isLast)
{
  static const char THE_HEAD[] = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n";
  static const char THE_TAIL[] = "\nENDSEC;\nEND-ISO-10303-21;\n";
  Joined            aBuffer;
  aBuffer.part[0] = {THE_HEAD, isFirst ? 0 : sizeof THE_HEAD - 1};
  aBuffer.part[1] = {theText, theSize};
  aBuffer.part[2] = {THE_TAIL, isLast ? 0 : sizeof THE_TAIL - 1};
  std::istream  aStream(&aBuffer);
  step::scanner aScanner(&theData, &aStream);
  aScanner.yyrestart(&aStream);
  step::parser aParser(&aScanner);
  return aParser.parse() == 0 && theData.GetLastError() == nullptr;
}

//! Makes and fills most entities at the same time, before the normal way walks through them one by one.
//! An entity with any problem is left for the normal way, which also writes the messages.
//! Every thread looks up a kind of entity only once: the counters of the shared modules would make the threads wait.
class Reader : public StepData_StepReaderTool
{
public:
  Reader(const occ::handle<StepData_StepReaderData>& theData, const occ::handle<StepData_Protocol>& theProtocol, bool isParallel)
      : StepData_StepReaderTool(theData, theProtocol),
        myData(theData),
        myProtocol(theProtocol),
        myIsParallel(isParallel)
  {
  }

  bool Recognize(const int                        theRecord,
                 occ::handle<Interface_Check>&    theCheck,
                 occ::handle<Standard_Transient>& theEntity) override
  {
    if (myIsParallel && myMade.empty())
    {
      make();
    }
    if (size_t(theRecord) < myMade.size() && !myMade[size_t(theRecord)].IsNull())
    {
      theEntity = std::move(myMade[size_t(theRecord)]);
      return true;
    }
    return StepData_StepReaderTool::Recognize(theRecord, theCheck, theEntity);
  }

  void BeginRead(const occ::handle<Interface_InterfaceModel>& theModel) override
  {
    myMade = {};
    StepData_StepReaderTool::BeginRead(theModel);
    if (!myIsParallel)
    {
      return;
    }
    std::vector<char> aDone(size_t(myData->NbRecords()) + 1);
    struct Kind
    {
      occ::handle<StepData_ReadWriteModule> module;
      int                                   number = 0;
    };
    par(myList.size(), chunk(), [&](size_t, size_t from, size_t to) {
      const Interface_ReaderLib                      aLib(myProtocol);
      std::unordered_map<const Standard_Type*, Kind> aKinds;
      occ::handle<Interface_Check>                   aCheck = new Interface_Check;
      for (size_t i = from; i < to; i++)
      {
        const int                              n        = myList[i];
        const occ::handle<Standard_Transient>& anEntity = myData->BoundEntity(n);
        try
        {
          auto [it, isNew] = aKinds.try_emplace(anEntity->DynamicType().get());
          Kind& aKind      = it->second;
          if (isNew)
          {
            occ::handle<Interface_ReaderModule> aModule;
            if (aLib.Select(anEntity, aModule, aKind.number))
            {
              aKind.module = occ::down_cast<StepData_ReadWriteModule>(aModule);
            }
          }
          if (aKind.module.IsNull())
          {
            continue;
          }
          aKind.module->ReadStep(aKind.number, myData, n, aCheck, anEntity);
          if (aCheck->NbFails() + aCheck->NbWarnings() == 0)
          {
            aDone[size_t(n)] = 1;
            continue;
          }
        }
        catch (...)
        {
        }
        aCheck = new Interface_Check;
      }
    });
    myDone = std::move(aDone);
  }

  bool AnalyseRecord(const int                              theRecord,
                     const occ::handle<Standard_Transient>& theEntity,
                     occ::handle<Interface_Check>&          theCheck) override
  {
    if (size_t(theRecord) < myDone.size() && myDone[size_t(theRecord)])
    {
      myDone[size_t(theRecord)] = 0;
      return !theCheck->HasFailed();
    }
    return StepData_StepReaderTool::AnalyseRecord(theRecord, theEntity, theCheck);
  }

private:
  size_t chunk() const { return std::max<size_t>(2048, myList.size() / 72 + 1); }

  //! Makes the empty entities. The steps are those of Interface_FileReaderTool::RecognizeByLib.
  void make()
  {
    for (int n = myData->FindNextRecord(0); n > 0; n = myData->FindNextRecord(n))
    {
      myList.push_back(n);
    }
    myMade.resize(size_t(myData->NbRecords()) + 1);
    struct Kind
    {
      occ::handle<Interface_GeneralModule> module;
      int                                  number = 0;
    };
    par(myList.size(), chunk(), [&](size_t, size_t from, size_t to) {
      Interface_ReaderLib                                        aReaders(myProtocol);
      Interface_GeneralLib                                       aMakers(myProtocol);
      std::unordered_map<const TCollection_AsciiString*, Kind>   aKinds;
      for (size_t i = from; i < to; i++)
      {
        const int n = myList[i];
        try
        {
          if (myData->IsComplex(n))
          {
            continue;
          }
          auto [it, isNew] = aKinds.try_emplace(&myData->RecordType(n));
          Kind& aKind      = it->second;
          if (isNew)
          {
            occ::handle<Interface_Protocol> aProtocol;
            for (aReaders.Start(); aReaders.More(); aReaders.Next())
            {
              const occ::handle<Interface_ReaderModule> aModule = aReaders.Module();
              if (!aModule.IsNull() && (aKind.number = aModule->CaseNum(myData, n)) > 0)
              {
                aProtocol = aReaders.Protocol();
                break;
              }
            }
            for (aMakers.Start(); aMakers.More() && !aProtocol.IsNull(); aMakers.Next())
            {
              if (!aMakers.Protocol().IsNull() && aMakers.Protocol()->DynamicType() == aProtocol->DynamicType())
              {
                aKind.module = aMakers.Module();
                break;
              }
            }
          }
          if (!aKind.module.IsNull())
          {
            occ::handle<Standard_Transient> anEntity;
            if (aKind.module->NewVoid(aKind.number, anEntity))
            {
              myMade[size_t(n)] = std::move(anEntity);
            }
          }
        }
        catch (...)
        {
        }
      }
    });
  }

  const occ::handle<StepData_StepReaderData>   myData;
  const occ::handle<StepData_Protocol>         myProtocol;
  std::vector<int>                             myList;
  std::vector<occ::handle<Standard_Transient>> myMade;
  std::vector<char>                            myDone;
  bool                                         myIsParallel;
};
} // namespace

void StepFile_Interrupt(const char* theErrorMessage, const bool theIsFail)
{
  if (theErrorMessage == nullptr)
  {
    return;
  }

  Message_Messenger::StreamBuffer sout = theIsFail ? Message::SendFail() : Message::SendTrace();
  sout << "**** ERR StepFile : " << theErrorMessage << "    ****" << '\n';
}

static int StepFile_Read(const char*                                 theName,
                         std::istream*                               theIStream,
                         const occ::handle<StepData_StepModel>&      theStepModel,
                         const occ::handle<StepData_Protocol>&       theProtocol,
                         const occ::handle<StepData_FileRecognizer>& theRecogHeader,
                         const occ::handle<StepData_FileRecognizer>& theRecogData)
{
  // if stream is not provided, open file stream here
  std::istream*                 aStreamPtr = theIStream;
  std::shared_ptr<std::istream> aFileStream;
  if (aStreamPtr == nullptr)
  {
    const occ::handle<OSD_FileSystem>& aFileSystem = OSD_FileSystem::DefaultFileSystem();
    aFileStream = aFileSystem->OpenIStream(theName, std::ios::in | std::ios::binary);
    aStreamPtr  = aFileStream.get();
  }
  if (aStreamPtr == nullptr || aStreamPtr->fail())
  {
    return -1;
  }

#ifdef CHRONOMESURE
  OSD_Timer c;
  c.Reset();
  c.Start();
#endif

  Message_Messenger::StreamBuffer sout = Message::SendTrace();
  sout << "      ...    Step File Reading : '" << theName << "'";

  std::vector<std::unique_ptr<StepFile_ReadData>> aPieces;
  std::unique_ptr<Split>                          aSplit;
  if (theIStream == nullptr)
  {
    aSplit = std::make_unique<Split>(theName);
    aPieces.resize(aSplit->pieces.size());
    std::atomic<bool> isGood{true};
    par(aPieces.size(), 1, [&](size_t n, size_t, size_t) {
      aPieces[n]          = std::make_unique<StepFile_ReadData>();
      const auto [from, to] = aSplit->pieces[n];
      try
      {
        if (!readPiece(*aPieces[n], aSplit->text + from, to - from, n == 0, n + 1 == aPieces.size()))
        {
          isGood = false;
        }
      }
      catch (...)
      {
        isGood = false;
      }
    });
    if (!isGood)
    {
      aPieces.clear();
    }
  }
  const bool isParallel = !aPieces.empty() && aSplit->isPlain;
  if (aPieces.empty())
  {
    aPieces.push_back(std::make_unique<StepFile_ReadData>());
    StepFile_ReadData& aFileDataModel = *aPieces.front();
    try
    {
      OCC_CATCH_SIGNALS
      int           aLetat = 0;
      step::scanner aScanner(&aFileDataModel, aStreamPtr);
      aScanner.yyrestart(aStreamPtr);
      step::parser aParser(&aScanner);
      aLetat = aParser.parse();
      if (aLetat != 0)
      {
        StepFile_Interrupt(aFileDataModel.GetLastError(), true);
        return 1;
      }
    }
    catch (Standard_Failure const& anException)
    {
      Message::SendFail() << " ...  Exception Raised while reading Step File : '" << theName << "':\n"
                          << anException << "    ...";
      return 1;
    }
  }

#ifdef CHRONOMESURE
  c.Show(sout);
#endif

  sout << "      ...    STEP File   Read    ...\n";

  std::lock_guard<std::mutex> aLock(GetGlobalReadMutex());

  int nbhead = 0, nbrec = 0, nbpar = 0;
  for (size_t n = 0; n < aPieces.size(); n++)
  {
    int aHead, aRecords, aParams;
    aPieces[n]->GetFileNbR(&aHead, &aRecords, &aParams); // renvoi par lex/yacc
    nbhead += aHead;
    nbrec += aRecords;
    nbpar += aParams;
  }
  occ::handle<StepData_StepReaderData> undirec =
    // clang-format off
    new StepData_StepReaderData(nbhead,nbrec,nbpar, theStepModel->SourceCodePage());  // creation tableau de records
  // clang-format on
  int nr = 0;
  for (const std::unique_ptr<StepFile_ReadData>& aPiece : aPieces)
  {
    int   nbarg;
    char* ident;
    char* typrec = nullptr;
    while (aPiece->GetRecordDescription(&ident, &typrec, &nbarg))
    {
      undirec->SetRecord(++nr, ident, typrec, nbarg);

      if (nbarg > 0)
      {
        Interface_ParamType typa;
        char*               val;
        while (aPiece->GetArgDescription(&typa, &val) == 1)
        {
          undirec->AddStepParam(nr, val, typa);
        }
      }
      undirec->InitParams(nr);
      aPiece->NextRecord();
    }
    aPiece->ErrorHandle(undirec->GlobalCheck());
  }

  int anFailsCount = undirec->GlobalCheck()->NbFails();
  if (anFailsCount > 0)
  {
    Message::SendInfo() << "**** ERR StepFile : Incorrect Syntax : Fails Count : " << anFailsCount
                        << " ****";
  }

  for (const std::unique_ptr<StepFile_ReadData>& aPiece : aPieces)
  {
    aPiece->ClearRecorder(1);
  }

  sout << "      ... Step File loaded  ...\n";
  sout << "   " << undirec->NbRecords() << " records (entities,sub-lists,scopes), " << nbpar
       << " parameters";

#ifdef CHRONOMESURE
  c.Show(sout);
#endif


  Reader readtool(undirec, theProtocol, isParallel);
  readtool.SetErrorHandle(true);

  readtool.PrepareHeader(theRecogHeader); // Header. reco nul -> pour Protocol
  readtool.Prepare(theRecogData);         // Data.   reco nul -> pour Protocol

  sout << "      ... Parameters prepared ...\n";

#ifdef CHRONOMESURE
  c.Show(sout);
#endif

  readtool.LoadModel(theStepModel);
  if (theStepModel->Protocol().IsNull())
  {
    theStepModel->SetProtocol(theProtocol);
  }
  anFailsCount = undirec->GlobalCheck()->NbFails() - anFailsCount;
  if (anFailsCount > 0)
  {
    Message::SendInfo() << "*** ERR StepReaderData : Unresolved Reference : Fails Count : "
                        << anFailsCount << " ***";
  }

  readtool.Clear();
  undirec.Nullify();

  sout << "      ...   Objects analysed  ...\n";
  int n = theStepModel->NbEntities();
  sout << "  STEP Loading done : " << n << " Entities";

#ifdef CHRONOMESURE
  c.Show(sout);
#endif

  return 0;
}

int StepFile_Read(const char*                            theName,
                  std::istream*                          theIStream,
                  const occ::handle<StepData_StepModel>& theStepModel,
                  const occ::handle<StepData_Protocol>&  theProtocol)
{
  occ::handle<StepData_FileRecognizer> aNulRecog;
  return StepFile_Read(theName, theIStream, theStepModel, theProtocol, aNulRecog, aNulRecog);
}
