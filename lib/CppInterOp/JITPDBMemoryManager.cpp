// license [
// This file is part of the LLVMJITPDB project. Copyright 2020 Vivien Millet.
// Distributed under the Apache License 2.0. Text available here at
// https://github.com/vlmillet/llvmjitpdb
// ]

#include "JITPDBMemoryManager.h"
#include "Compatibility.h"
#pragma warning(push, 0)
#include <llvm/Object/COFF.h>
#include <llvm/Support/FileSystem.h>
#pragma warning(pop)
#include <windows.h>
#include <ctime>
#include <algorithm>


namespace {
enum class LogKind { Debug, Info, Information, Warning, Error };
}

#define LLVM_JIT_PDB_LOG(Kind, ...)                                            \
  if (LogKind::Kind == LogKind::Warning || LogKind::Kind == LogKind::Error ||  \
      Verbose) {                                                               \
    printf(#Kind ": " __VA_ARGS__);                                            \
    printf("\n");                                                              \
  }

struct UNWIND_CODE {
  uint8_t OffsetInProlog;
  uint8_t UnwindOpCode : 4;
  uint8_t OpInfo : 4;
};

struct UNWIND_INFO {
  uint8_t Version : 3;
  uint8_t Flags : 5;
  uint8_t SizeOfProlog;
  uint8_t CountOfUnwindCodes;
  uint8_t FrameRegister : 4;
  uint8_t FrameRegisterOffset : 4;
  UNWIND_CODE UnwindCodeArray[256];
} uw;

namespace llvm {
namespace {
const char *SectionNames[4] = {".text", ".rdata", ".pdata", ".xdata"};

int acquireCryptHandle(HCRYPTPROV &handle) {
  if (::CryptAcquireContextW(&handle, 0, 0, PROV_RSA_FULL,
                             CRYPT_VERIFYCONTEXT | CRYPT_SILENT))
    return 0;

  int errval = ::GetLastError();
  if (errval != NTE_BAD_KEYSET)
    return errval;

  if (::CryptAcquireContextW(&handle, 0, 0, PROV_RSA_FULL,
                             CRYPT_NEWKEYSET | CRYPT_VERIFYCONTEXT |
                                 CRYPT_SILENT))
    return 0;

  errval = ::GetLastError();
  // Another thread could have attempted to create the keyset at the same time.
  if (errval != NTE_EXISTS)
    return errval;

  if (::CryptAcquireContextW(&handle, 0, 0, PROV_RSA_FULL,
                             CRYPT_VERIFYCONTEXT | CRYPT_SILENT))
    return 0;

  return ::GetLastError();
}
bool osCrypt(void *buf, std::size_t len) {
  HCRYPTPROV handle;
  int errval = acquireCryptHandle(handle);

  if (!errval) {
    BOOL gen_ok =
        ::CryptGenRandom(handle, (DWORD)len, static_cast<unsigned char *>(buf));
    if (!gen_ok)
      errval = ::GetLastError();
    ::CryptReleaseContext(handle, 0);
  }

  if (!errval)
    return true;

  return false;
}
uint64_t randInteger() {
  char ran[] = "123456789abcdef";

  assert(sizeof(ran) == 16);
  const int max_nibbles = sizeof(ran);

  int nibbles_used = max_nibbles;

  uint64_t result = 0;
  for (uint32_t i = 0; i < sizeof(uint64_t) * 2; ++i) {
    if (nibbles_used == max_nibbles) {
      if (!osCrypt(ran, sizeof(ran)))
        return 0;
      nibbles_used = 0;
    }
    int c = ran[nibbles_used / 2];
    c >>= 4 * (nibbles_used++ & 1);
    result |= uint64_t(c & 0xf) << (i * 4);
  }

  return result;
}

std::string guidToStr(codeview::GUID const &guid) {
  static const char *Lookup = "0123456789ABCDEF";
  std::string res;
  for (int i = 0; i < 16;) {
    uint8_t Byte = guid.Guid[i];
    uint8_t HighNibble = (Byte >> 4) & 0xF;
    uint8_t LowNibble = Byte & 0xF;
    res += Lookup[HighNibble];
    res += Lookup[LowNibble];
    ++i;
    if (i >= 4 && i <= 10 && i % 2 == 0)
      res += '-';
  }
  return std::move(res);
}

} // namespace
JITPDBMemoryManager::JITPDBMemoryManager(
    StringRef PdbOutputPath, StringRef PdbTemplatePath,
    std::function<void(void *)> NotifyModuleEmittedCB,
    std::shared_ptr<DeferredPDBLoads> DeferredLoads)
    : PdbPath(PdbOutputPath), PdbTplPath(PdbTemplatePath),
      NotifyModuleEmitted(std::move(NotifyModuleEmittedCB)),
      DeferredLoads(std::move(DeferredLoads)) {
  // auto& NextGUID = getNextBuildGuid();
#define PDB_GUID_TEST 0
#if PDB_GUID_TEST
  uint64_t lo = 0x0123456789ABCDEF;
  uint64_t hi = 0xFEDCBA9876543210;
#else
  uint64_t lo = randInteger();
  uint64_t hi = randInteger();
#endif
  memcpy(Guid.Guid, &lo, sizeof(lo));
  memcpy(&Guid.Guid[8], &hi, sizeof(hi));

  auto lastSlash = this->PdbPath.find_last_of("\\/");
  PdbName = PdbPath;
  OutputPath = ".";
  if (lastSlash != StringRef::npos) {
    OutputPath = PdbPath.substr(0, lastSlash);
    PdbName = PdbPath.substr(lastSlash + 1);
  }
  sys::fs::create_directories(OutputPath);

  DllPath = PdbPath.substr(0, PdbPath.find_last_of('.'));
  DllPath += ".dll";

  // DLL selection will be done in reserveAllocationSpace or initDll
}

JITPDBMemoryManager::~JITPDBMemoryManager() {
  if (DeferredLoads) {
    std::lock_guard<std::mutex> Lock(DeferredLoads->Mutex);
    if (PendingObject)
      DeferredLoads->Pending.erase(PendingObject);
  }
  if (IsInitialized)
    unloadDll();
  // --destroyDll();-- => don't destroy dll for profiling purpose
}

std::string JITPDBMemoryManager::selectDllTemplate(size_t RequiredSize, StringRef TemplateRoot) {
  if (TemplateRoot.empty())
    return std::string();

  // Supported sizes in bytes
  struct SizeEntry {
    size_t Bytes;
    const char* Name;
  };

  static const SizeEntry entries[] = {
      {1024, "1KB"},
      {4 * 1024, "4KB"},
      {8 * 1024, "8KB"},
      {16 * 1024, "16KB"},
      {32 * 1024, "32KB"},
      {64 * 1024, "64KB"},
      {128 * 1024, "128KB"},
      {256 * 1024, "256KB"},
      {512 * 1024, "512KB"},
      {1024 * 1024, "1MB"},
      {4 * 1024 * 1024, "4MB"},
      {8 * 1024 * 1024, "8MB"},
      {16 * 1024 * 1024, "16MB"},
      {32 * 1024 * 1024, "32MB"},
      {64 * 1024 * 1024, "64MB"},
      {128 * 1024 * 1024, "128MB"},
      {256 * 1024 * 1024, "256MB"},
      {512 * 1024 * 1024, "512MB"},
      {1024LL * 1024 * 1024, "1GB"}
  };

  const char* selectedSize = "1GB";
  for (const auto& entry : entries) {
    if (RequiredSize <= entry.Bytes) {
      selectedSize = entry.Name;
      break;
    }
  }

  llvm::SmallString<256> SelectedPath(TemplateRoot);
  llvm::sys::path::append(SelectedPath, selectedSize);
  llvm::sys::path::append(SelectedPath, "jitmem.pdb");

  return std::string(SelectedPath.str());
}

namespace {
#pragma pack(push, 1)
struct PE_COFF_HEADER {
  uint16_t Machine;
  uint16_t NumberOfSections;
  uint32_t TimeDateStamp;
  uint32_t PointerToSymbolTable;
  uint32_t NumberOfSymbols;
  uint16_t SizeOfOptionalHeader;
  uint16_t Characteristics;
};

struct PE_OPTIONAL_HEADER64 {
  uint16_t Magic;
  uint8_t MajorLinkerVersion;
  uint8_t MinorLinkerVersion;
  uint32_t SizeOfCode;
  uint32_t SizeOfInitializedData;
  uint32_t SizeOfUninitializedData;
  uint32_t AddressOfEntryPoint;
  uint32_t BaseOfCode;
  uint64_t ImageBase;
  uint32_t SectionAlignment;
  uint32_t FileAlignment;
  uint16_t MajorOperatingSystemVersion;
  uint16_t MinorOperatingSystemVersion;
  uint16_t MajorImageVersion;
  uint16_t MinorImageVersion;
  uint16_t MajorSubsystemVersion;
  uint16_t MinorSubsystemVersion;
  uint32_t Win32VersionValue;
  uint32_t SizeOfImage;
  uint32_t SizeOfHeaders;
  uint32_t CheckSum;
  uint16_t Subsystem;
  uint16_t DllCharacteristics;
  uint64_t SizeOfStackReserve;
  uint64_t SizeOfStackCommit;
  uint64_t SizeOfHeapReserve;
  uint64_t SizeOfHeapCommit;
  uint32_t LoaderFlags;
  uint32_t NumberOfRvaAndSizes;
  uint8_t DataDirectory[16][8];
};

struct PE_SECTION_HEADER {
  uint8_t Name[8];
  uint32_t VirtualSize;
  uint32_t VirtualAddress;
  uint32_t SizeOfRawData;
  uint32_t PointerToRawData;
  uint32_t PointerToRelocations;
  uint32_t PointerToLineNumbers;
  uint16_t NumberOfRelocations;
  uint16_t NumberOfLineNumbers;
  uint32_t Characteristics;
};

struct PE_JIT_RUNTIME_FUNCTION {
  uint32_t BeginAddress;
  uint32_t EndAddress;
  uint32_t UnwindInfoAddress;
};
#pragma pack(pop)

uint32_t AlignTo(uint32_t size, uint32_t alignment) {
  return (size + alignment - 1) & ~(alignment - 1);
}

void generateJITDLLTemplate(uint32_t requestedTextSize, std::vector<uint8_t> &buffer, JITPDBMemoryManager::DllHackInfo &hck) {
  constexpr uint32_t PE_SIGNATURE_OFFSET = 0xC0;
  constexpr uint32_t COFF_HEADER_OFFSET = PE_SIGNATURE_OFFSET + 4;
  constexpr uint32_t OPTIONAL_HEADER_OFFSET = COFF_HEADER_OFFSET + 20;
  constexpr uint32_t OPTIONAL_HEADER_SIZE = 0xF0;
  constexpr uint32_t SECTION_HEADERS_OFFSET = OPTIONAL_HEADER_OFFSET + OPTIONAL_HEADER_SIZE;
  constexpr uint32_t FILE_ALIGN = 0x200;
  constexpr uint32_t SECTION_ALIGN = 0x1000;
  constexpr uint64_t IMAGE_BASE = 0x0000000180000000ULL;
  constexpr uint32_t FUNCTION_SIZE = 41;
  constexpr uint32_t FUNCTION_ALIGN = 48;

  uint32_t numFunctions;
  uint32_t firstFuncOffset;

  if (requestedTextSize <= 1024) {
    numFunctions = 42;
    firstFuncOffset = 0xB0;
  } else if (requestedTextSize <= 2048) {
    numFunctions = 42 + (requestedTextSize - 1024) / 32;
    firstFuncOffset = 0xB0 + (requestedTextSize - 1024) / 4;
  } else if (requestedTextSize <= 4096) {
    numFunctions = 42 + (requestedTextSize - 1024) / 32;
    firstFuncOffset = 0x270;
  } else if (requestedTextSize <= 8192) {
    numFunctions = 42 + (requestedTextSize - 1024) / 32;
    firstFuncOffset = 0x4E0;
  } else if (requestedTextSize <= 16384) {
    numFunctions = 170 + (requestedTextSize - 8192) / 64;
    firstFuncOffset = 0x9B0;
  } else if (requestedTextSize <= 32768) {
    numFunctions = 298 + (requestedTextSize - 16384) / 64;
    firstFuncOffset = 0x19B0;
  } else {
    numFunctions = (requestedTextSize * 17) / 1000 + requestedTextSize / 60;
    firstFuncOffset = (requestedTextSize * 3) / 1000 + 0x4540;
  }

  uint32_t textVSize = firstFuncOffset + numFunctions * FUNCTION_ALIGN;
  uint32_t textRawSize = AlignTo(textVSize, FILE_ALIGN);
  // .rdata needs space for: unwind info (numFunctions*8) + debug dir (28) + RSDS (24 + 260 path)
  uint32_t unwindInfoSize = numFunctions * 8;
  uint32_t rsdsOffInRdata = AlignTo(unwindInfoSize, 4);
  uint32_t debugDirSize = 28; // IMAGE_DEBUG_DIRECTORY
  uint32_t rsdsRecordOff = rsdsOffInRdata + debugDirSize;
  uint32_t rsdsRecordSize = 4 + 16 + 4 + 260; // "RSDS" + GUID + Age + path
  uint32_t rdataVSize = rsdsRecordOff + rsdsRecordSize;
  uint32_t rdataRawSize = AlignTo(rdataVSize, FILE_ALIGN);
  uint32_t pdataVSize = numFunctions * sizeof(PE_JIT_RUNTIME_FUNCTION);
  uint32_t pdataRawSize = AlignTo(pdataVSize, FILE_ALIGN);
  uint32_t relocVSize = 0x8;
  uint32_t relocRawSize = FILE_ALIGN;
  uint32_t headersSize = AlignTo(SECTION_HEADERS_OFFSET + 4 * sizeof(PE_SECTION_HEADER), FILE_ALIGN);

  uint32_t textFileOff = headersSize;
  uint32_t rdataFileOff = textFileOff + textRawSize;
  uint32_t pdataFileOff = rdataFileOff + rdataRawSize;
  uint32_t relocFileOff = pdataFileOff + pdataRawSize;
  uint32_t totalFileSize = relocFileOff + relocRawSize;

  uint32_t rdataVAddr = AlignTo(0x1000 + textVSize, SECTION_ALIGN);
  uint32_t pdataVAddr = AlignTo(rdataVAddr + rdataVSize, SECTION_ALIGN);
  uint32_t relocVAddr = AlignTo(pdataVAddr + pdataVSize, SECTION_ALIGN);

  uint32_t sizeOfImage = AlignTo(relocVAddr + relocRawSize, SECTION_ALIGN);

  buffer.assign(totalFileSize, 0);
  uint8_t *ptr = buffer.data();

  *(uint16_t *)(ptr + 0x00) = 0x5A4D;
  *(uint32_t *)(ptr + 0x3C) = PE_SIGNATURE_OFFSET;
  uint8_t *dosStub = ptr + 0x40;
  dosStub[0] = 0x0E; dosStub[1] = 0x1F; dosStub[2] = 0xBA; dosStub[3] = 0x0E;
  dosStub[4] = 0x00; dosStub[5] = 0xB4; dosStub[6] = 0x09; dosStub[7] = 0xCD;
  dosStub[8] = 0x21; dosStub[9] = 0xB8; dosStub[10] = 0x01; dosStub[11] = 0x4C;
  dosStub[12] = 0xCD; dosStub[13] = 0x21;
  memcpy(dosStub + 14, "This program cannot be run in DOS mode.\r\r\n$", 43);

  *(uint32_t *)(ptr + PE_SIGNATURE_OFFSET) = 0x00004550;
  PE_COFF_HEADER *coffHdr = (PE_COFF_HEADER *)(ptr + COFF_HEADER_OFFSET);
  coffHdr->Machine = 0x8664;
  coffHdr->NumberOfSections = 4;
  coffHdr->TimeDateStamp = (uint32_t)time(nullptr);
  coffHdr->SizeOfOptionalHeader = OPTIONAL_HEADER_SIZE;
  coffHdr->Characteristics = 0x2022; // EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL

  PE_OPTIONAL_HEADER64 *optHdr = (PE_OPTIONAL_HEADER64 *)(ptr + OPTIONAL_HEADER_OFFSET);
  optHdr->Magic = 0x20b;
  optHdr->MajorLinkerVersion = 14;
  optHdr->MinorLinkerVersion = 0;
  optHdr->SizeOfCode = textRawSize;
  optHdr->SizeOfInitializedData = rdataRawSize + pdataRawSize;
  optHdr->AddressOfEntryPoint = 0; // no entry point for JIT DLL
  optHdr->BaseOfCode = 0x1000;
  optHdr->ImageBase = IMAGE_BASE;
  optHdr->SectionAlignment = SECTION_ALIGN;
  optHdr->FileAlignment = FILE_ALIGN;
  optHdr->MajorSubsystemVersion = 6;
  optHdr->MinorSubsystemVersion = 0;
  optHdr->SizeOfImage = sizeOfImage;
  optHdr->SizeOfHeaders = headersSize;
  optHdr->Subsystem = 3;
  optHdr->DllCharacteristics = 0x8020; // NX_COMPAT | TERMINAL_SERVER_AWARE (no DYNAMIC_BASE)
  optHdr->SizeOfStackReserve = 0x400000;
  optHdr->SizeOfStackCommit = 0x1000;
  optHdr->SizeOfHeapReserve = 0x100000;
  optHdr->SizeOfHeapCommit = 0x1000;
  optHdr->NumberOfRvaAndSizes = 16;

  // DataDirectory entry 3: IMAGE_DIRECTORY_ENTRY_EXCEPTION (.pdata)
  *(uint32_t *)&optHdr->DataDirectory[3][0] = pdataVAddr;
  *(uint32_t *)&optHdr->DataDirectory[3][4] = pdataVSize;
  // DataDirectory entry 5: IMAGE_DIRECTORY_ENTRY_BASERELOC
  *(uint32_t *)&optHdr->DataDirectory[5][0] = relocVAddr;
  *(uint32_t *)&optHdr->DataDirectory[5][4] = 0x8;
  // DataDirectory entry 6: IMAGE_DIRECTORY_ENTRY_DEBUG
  // Points to an IMAGE_DEBUG_DIRECTORY in .rdata after unwind info
  uint32_t debugDirRVA = rdataVAddr + rsdsOffInRdata;
  *(uint32_t *)&optHdr->DataDirectory[6][0] = debugDirRVA;
  *(uint32_t *)&optHdr->DataDirectory[6][4] = debugDirSize;

  PE_SECTION_HEADER *sections = (PE_SECTION_HEADER *)(ptr + SECTION_HEADERS_OFFSET);
  memcpy(sections[0].Name, ".text", 6);
  sections[0].VirtualSize = textVSize;
  sections[0].VirtualAddress = 0x1000;
  sections[0].SizeOfRawData = textRawSize;
  sections[0].PointerToRawData = textFileOff;
  sections[0].Characteristics = 0x60000020;

  memcpy(sections[1].Name, ".rdata", 7);
  sections[1].VirtualSize = rdataVSize;
  sections[1].VirtualAddress = rdataVAddr;
  sections[1].SizeOfRawData = rdataRawSize;
  sections[1].PointerToRawData = rdataFileOff;
  sections[1].Characteristics = 0x40000040;

  memcpy(sections[2].Name, ".pdata", 7);
  sections[2].VirtualSize = pdataVSize;
  sections[2].VirtualAddress = pdataVAddr;
  sections[2].SizeOfRawData = pdataRawSize;
  sections[2].PointerToRawData = pdataFileOff;
  sections[2].Characteristics = 0x40000040;

  memcpy(sections[3].Name, ".reloc", 7);
  sections[3].VirtualSize = relocVSize;
  sections[3].VirtualAddress = relocVAddr;
  sections[3].SizeOfRawData = relocRawSize;
  sections[3].PointerToRawData = relocFileOff;
  sections[3].Characteristics = 0x42000040;

  uint8_t *textData = ptr + textFileOff;
  uint8_t funcCode[] = {
      0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00, 0x89, 0xC8, 0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0,
      0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0, 0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0, 0x0F, 0xAF, 0xC2,
      0x44, 0x01, 0xC0, 0x48, 0x81, 0xC4, 0x88, 0x00, 0x00, 0x00, 0xC3
  };
  textData[0] = 0xCC;
  for (uint32_t i = 0; i < numFunctions; i++) {
    memcpy(textData + firstFuncOffset + i * FUNCTION_ALIGN, funcCode, sizeof(funcCode));
  }

  uint8_t *rdataData = ptr + rdataFileOff;
  for (uint32_t i = 0; i < numFunctions; i++) {
    uint8_t *u = rdataData + i * 8;
    u[0] = 0x01; u[1] = 0x07; u[2] = 0x02; u[3] = 0x00;
    u[4] = 0x00; u[5] = 0x00; u[6] = 0x11; u[7] = 0x01;
  }

  // Write IMAGE_DEBUG_DIRECTORY (28 bytes) in .rdata after unwind info
  uint8_t *debugDir = rdataData + rsdsOffInRdata;
  uint32_t rsdsFileOff = rdataFileOff + rsdsRecordOff;
  *(uint32_t *)(debugDir + 0) = 0;                                   // Characteristics
  *(uint32_t *)(debugDir + 4) = (uint32_t)time(nullptr);             // TimeDateStamp
  *(uint16_t *)(debugDir + 8) = 0;                                   // MajorVersion
  *(uint16_t *)(debugDir + 10) = 0;                                  // MinorVersion
  *(uint32_t *)(debugDir + 12) = 2;                                  // Type = IMAGE_DEBUG_TYPE_CODEVIEW
  *(uint32_t *)(debugDir + 16) = rsdsRecordSize;                     // SizeOfData
  *(uint32_t *)(debugDir + 20) = rdataVAddr + rsdsRecordOff;         // AddressOfRawData (RVA)
  *(uint32_t *)(debugDir + 24) = rsdsFileOff;                        // PointerToRawData (file offset)

  // Write RSDS record: signature + GUID + Age + PDB path placeholder
  uint8_t *rsds = rdataData + rsdsRecordOff;
  memcpy(rsds, "RSDS", 4);                                           // Signature
  // GUID (16 bytes) at rsds+4 — will be patched by reloadDll
  // Age at rsds+20
  *(uint32_t *)(rsds + 20) = 1;
  // PDB path placeholder at rsds+24 — will be patched by reloadDll
  const char *pdbPlaceholder = "placeholder.pdb";
  memcpy(rsds + 24, pdbPlaceholder, strlen(pdbPlaceholder) + 1);

  PE_JIT_RUNTIME_FUNCTION *pdataFuncs = (PE_JIT_RUNTIME_FUNCTION *)(ptr + pdataFileOff);
  for (uint32_t i = 0; i < numFunctions; i++) {
    uint32_t funcBegin = 0x1000 + firstFuncOffset + i * FUNCTION_ALIGN;
    pdataFuncs[i].BeginAddress = funcBegin;
    pdataFuncs[i].EndAddress = funcBegin + sizeof(funcCode);
    pdataFuncs[i].UnwindInfoAddress = rdataVAddr + i * 8;
  }

  // .reloc: minimal BASE_RELOCATION block (header only, no entries)
  *(uint32_t *)(ptr + relocFileOff) = 0x0000;
  *(uint32_t *)(ptr + relocFileOff + 4) = 0x0008;

  memset(&hck, 0, sizeof(hck));
  hck.SubSectionParent[0] = -1;
  hck.SubSectionParent[1] = -1;
  hck.SubSectionParent[2] = -1;
  hck.SubSectionParent[3] = 1;

  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::TEXT].HeaderPos = SECTION_HEADERS_OFFSET;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::TEXT].VirtualAddress = 0x1000;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::TEXT].Size = textRawSize;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::TEXT].FilePos = textFileOff;

  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::RDATA].HeaderPos = SECTION_HEADERS_OFFSET + 40;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::RDATA].VirtualAddress = rdataVAddr;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::RDATA].Size = rdataRawSize;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::RDATA].FilePos = rdataFileOff;

  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::PDATA].HeaderPos = SECTION_HEADERS_OFFSET + 80;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::PDATA].VirtualAddress = pdataVAddr;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::PDATA].Size = pdataRawSize;
  hck.SectionInfos[JITPDBMemoryManager::DllHackInfo::PDATA].FilePos = pdataFileOff;

  hck.TimeStampPos = COFF_HEADER_OFFSET + 4;
  hck.PdbGuidPos = rdataFileOff + rsdsRecordOff + 4;       // GUID at RSDS+4
  hck.PdbFileNamePos = rdataFileOff + rsdsRecordOff + 24;   // Path at RSDS+24
}
}

bool JITPDBMemoryManager::initDll(uintptr_t RequiredCode, uintptr_t RequiredROData, uintptr_t RequiredRWData) {
  if (IsInitialized)
    return true;

  // Ensure the total request to the template generator is large enough to
  // accommodate the per-section minimums (3 * 1024 = 3072 bytes).
  constexpr uintptr_t kMinSectionSize = 1024;
  uintptr_t totalRequired = RequiredCode + RequiredROData + RequiredRWData;
  uintptr_t minTotal = kMinSectionSize * 3;
  if (totalRequired < minTotal)
    totalRequired = minTotal;

  generateJITDLLTemplate(static_cast<uint32_t>(totalRequired), GeneratedDllBytes, DllHackInfoData);
  MemorySize = DllHackInfoData.SectionInfos[DllHackInfo::TEXT].Size;

  // We still need a PDB template for JITPDBFileBuilder.
  // We'll try to find it in the template root if specified.
  if (!DllTplPath.empty()) {
    PdbTplPath = selectDllTemplate(totalRequired, DllTplPath);
  } else {
    PdbTplPath.clear();
  }

  createDll();

  // Instead of loadDll, we use VirtualAlloc to reserve a stable address for JIT code.
  // We will later update the DLL template's ImageBase to match this address and LoadLibrary it.
  DllBaseAddress = VirtualAlloc(NULL, MemorySize + DllHackInfoData.SectionInfos[DllHackInfo::TEXT].VirtualAddress, 
                                MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
  if (!DllBaseAddress) {
      LLVM_JIT_PDB_LOG(Error, "VirtualAlloc failed: %lu", GetLastError());
      return false;
  }

  MemoryStart = (uint8_t*)(DllBaseAddress) +
    DllHackInfoData.SectionInfos[DllHackInfo::TEXT].VirtualAddress;

  // Split MemorySize based on actual requirements instead of fixed 50/25/25.
  // When reserveAllocationSpace was called, we have real sizes; otherwise
  // fall back to the old ratio as a safe default.
  size_t codeSize, roSize, rwSize;
  if (RequiredCode + RequiredROData + RequiredRWData > 0) {
    // Align each requirement up to 128 bytes for bump allocation.
    // Guarantee a minimum of 1024 bytes per section so that allocations
    // made without a prior reserveAllocationSpace still have room.
    constexpr size_t kAlign = 128;
    constexpr size_t kMinSection = 1024;
    size_t alignedCode = (RequiredCode + kAlign - 1) & ~(kAlign - 1);
    size_t alignedRO   = (RequiredROData + kAlign - 1) & ~(kAlign - 1);
    size_t alignedRW   = (RequiredRWData + kAlign - 1) & ~(kAlign - 1);
    codeSize = alignedCode > kMinSection ? alignedCode : kMinSection;
    roSize   = alignedRO > kMinSection ? alignedRO : kMinSection;
    rwSize   = alignedRW > kMinSection ? alignedRW : kMinSection;

    // Distribute any remaining space proportionally to code (it typically
    // grows more due to alignment padding during allocation).
    size_t used = codeSize + roSize + rwSize;
    if (used < MemorySize) {
      codeSize += MemorySize - used;
    }
  } else {
    // No size info (called from allocateCodeSection fallback) — use old ratio
    codeSize = MemorySize / 2;
    roSize   = MemorySize / 4;
    rwSize   = MemorySize / 4;
  }

  CodeSection.mem.addr = MemoryStart;
  CodeSection.mem.size = codeSize;
  CodeSection.cur = CodeSection.mem.addr;
  DataRSection.mem.addr = CodeSection.mem.addr + CodeSection.mem.size;
  DataRSection.mem.size = roSize;
  DataRSection.cur = DataRSection.mem.addr;
  DataRWSection.mem.addr = DataRSection.mem.addr + DataRSection.mem.size;
  DataRWSection.mem.size = rwSize;
  DataRWSection.cur = DataRWSection.mem.addr;

  IsInitialized = true;
  return true;
}

void JITPDBMemoryManager::createDll() {
  if (GeneratedDllBytes.empty()) {
    LLVM_JIT_PDB_LOG(Error, "No DLL template generated.");
    return;
  }

  FILE *DllFile = NULL;
  int remainingTries = 10;
  while (remainingTries--) {
#pragma warning(push, 0)
    if ((DllFile = fopen(DllPath.c_str(), "wb")))
#pragma warning(pop)
    {
      fwrite(GeneratedDllBytes.data(), 1, GeneratedDllBytes.size(), DllFile);
      fclose(DllFile);

      break;
    }
    Sleep(100);
  }
}

#define LLVM_JIT_PDB_STRING_AS_PRINTF_ARG(str) int(str.size()), str.data()

void JITPDBMemoryManager::reloadDll() {
  size_t codeUsed = CodeSection.cur - CodeSection.mem.addr;
  size_t dataRWUsed = DataRWSection.cur - DataRWSection.mem.addr;
  size_t dataRUsed = DataRSection.cur - DataRSection.mem.addr;
  
  LLVM_JIT_PDB_LOG(Information,
                   "\n\t%.*s Jit Status\n"
                   "\t\t-Code memory: %zu bytes used / %zu total (%.2f%%)\n"
                   "\t\t-DataRW memory: %zu bytes used / %zu total (%.2f%%)\n"
                   "\t\t-DataRO memory: %zu bytes used / %zu total (%.2f%%)\n",
                   LLVM_JIT_PDB_STRING_AS_PRINTF_ARG(DllPath),
                   codeUsed, CodeSection.mem.size,
                   100.0 * codeUsed / CodeSection.mem.size,
                   dataRWUsed, DataRWSection.mem.size,
                   100.0 * dataRWUsed / DataRWSection.mem.size,
                   dataRUsed, DataRSection.mem.size,
                   100.0 * dataRUsed / DataRSection.mem.size);

  ptrdiff_t codeOff = (char *)CodeSection.mem.addr - (char *)MemoryStart;
  ptrdiff_t dataROff = (char *)DataRSection.mem.addr - (char *)MemoryStart;
  ptrdiff_t dataRWOff = (char *)DataRWSection.mem.addr - (char *)MemoryStart;

  ptrdiff_t codeOffInFile =
      codeOff + DllHackInfoData.SectionInfos[DllHackInfo::TEXT].FilePos;
  ptrdiff_t dataROffInFile =
      dataROff + DllHackInfoData.SectionInfos[DllHackInfo::TEXT].FilePos;
  ptrdiff_t dataRWOffInFile =
      dataRWOff + DllHackInfoData.SectionInfos[DllHackInfo::TEXT].FilePos;

  // hack dll content
#pragma warning(disable : 4996)
  FILE *dllFD = fopen(DllPath.c_str(), "rb+");
#pragma warning(default : 4996)
  assert(dllFD);

  // rewrite ImageBase to the address where code was generated
  // This allows LoadLibrary to load it to the correct address directly.
  uint32_t peHeaderOffset = 0;
  fseek(dllFD, 0x3C, SEEK_SET);
  fread(&peHeaderOffset, 4, 1, dllFD);
  uint64_t imageBaseValue = (uint64_t)DllBaseAddress;
  // Offset to ImageBase in OptionalHeader for PE32+ (64-bit) is peHeaderOffset + 4 (Signature) + 20 (FileHeader) + 24
  fseek(dllFD, peHeaderOffset + 4 + 20 + 24, SEEK_SET);
  fwrite(&imageBaseValue, 8, 1, dllFD);

  // rewrite time stamp
  time_t currTime;
  time(&currTime);
  fseek(dllFD, DllHackInfoData.TimeStampPos, 0);
  fwrite(&currTime, 4, 1, dllFD);

  // 设置 TEXT 段权限为可读可写可执行
  // 因为 DataRW 段也在 TEXT 段中，需要写权限
  // 0xE0 = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE
  uint8_t writeHack = 0xE0;
  fseek(dllFD, DllHackInfoData.SectionInfos[DllHackInfo::TEXT].HeaderPos + 39,
        0);
  fwrite(&writeHack, 1, 1, dllFD);

  // Allocation recorded these offsets relative to the image base.
  ULONG_PTR imageBase = (ULONG_PTR)DllBaseAddress;
  UNWIND_INFO *unwindInfos =
      (UNWIND_INFO *)((uint8_t *)imageBase + UWDataOffset);
  RUNTIME_FUNCTION *functions =
      (RUNTIME_FUNCTION *)((uint8_t *)imageBase + RFDataOffset);

  // copy old unwind infos from .dll .pdata section (this allows us to see where
  // unwind infos start)
  fseek(dllFD, DllHackInfoData.SectionInfos[DllHackInfo::PDATA].FilePos, 0);
  RUNTIME_FUNCTION oldTableFirstFunc{};
  const bool readTemplateEntry =
      fread(&oldTableFirstFunc, sizeof(RUNTIME_FUNCTION), 1, dllFD) == 1;
  const auto &rdata = DllHackInfoData.SectionInfos[DllHackInfo::RDATA];
  const auto &pdata = DllHackInfoData.SectionInfos[DllHackInfo::PDATA];
  const uint32_t textRVA = DllHackInfoData.SectionInfos[DllHackInfo::TEXT].VirtualAddress;
  const uint32_t unwindFileOffset = oldTableFirstFunc.UnwindData - rdata.VirtualAddress;
  std::vector<RUNTIME_FUNCTION> runtimeFunctions;

  // RuntimeDyld's Win64 ADDR32NB fields are relative to the start of its
  // allocation. Translate function ranges to image RVAs and the unwind RVA
  // to the copy of .xdata in the backing DLL.
  if (readTemplateEntry && UWDataSize && UWDataOffset >= textRVA &&
      oldTableFirstFunc.UnwindData >= static_cast<uint32_t>(rdata.VirtualAddress) &&
      unwindFileOffset <= static_cast<uint32_t>(rdata.Size) &&
      UWDataSize <= static_cast<uint32_t>(rdata.Size) - unwindFileOffset) {
    const uint64_t firstJITUnwindRVA = UWDataOffset - textRVA;
    for (size_t I = 0; I < RFDataSize / sizeof(RUNTIME_FUNCTION); ++I) {
      RUNTIME_FUNCTION Entry = functions[I];
      if (Entry.BeginAddress >= Entry.EndAddress || Entry.EndAddress > codeUsed ||
          Entry.UnwindInfoAddress < firstJITUnwindRVA ||
          Entry.UnwindInfoAddress - firstJITUnwindRVA >= UWDataSize)
        continue;
      Entry.BeginAddress += textRVA;
      Entry.EndAddress += textRVA;
      Entry.UnwindInfoAddress = static_cast<DWORD>(
          oldTableFirstFunc.UnwindData + Entry.UnwindInfoAddress - firstJITUnwindRVA);
      runtimeFunctions.push_back(Entry);
    }
    fseek(dllFD, rdata.FilePos + unwindFileOffset, SEEK_SET);
    fwrite(unwindInfos, 1, UWDataSize, dllFD);
  }

  std::sort(runtimeFunctions.begin(), runtimeFunctions.end(),
            [](const RUNTIME_FUNCTION &A, const RUNTIME_FUNCTION &B) {
              return A.BeginAddress < B.BeginAddress;
            });
  const size_t maxCount = pdata.Size / sizeof(RUNTIME_FUNCTION);
  if (runtimeFunctions.size() > maxCount) {
    LLVM_JIT_PDB_LOG(
        Warning, ".pdata section is not big enough to store every unwind data");
    runtimeFunctions.resize(maxCount);
  }

  if (!runtimeFunctions.empty()) {
    fseek(dllFD, pdata.FilePos, SEEK_SET);
    fwrite(runtimeFunctions.data(), sizeof(RUNTIME_FUNCTION),
           runtimeFunctions.size(), dllFD);
  }

  // The loader binary-searches this directory. Exclude the unused template
  // records rather than leaving them visible after the real function ranges.
  IMAGE_DATA_DIRECTORY exceptionDirectory{};
  if (!runtimeFunctions.empty()) {
    exceptionDirectory.VirtualAddress = pdata.VirtualAddress;
    exceptionDirectory.Size = static_cast<DWORD>(runtimeFunctions.size() * sizeof(RUNTIME_FUNCTION));
  }
  const long directoryOffset = peHeaderOffset + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) +
      offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
      IMAGE_DIRECTORY_ENTRY_EXCEPTION * sizeof(IMAGE_DATA_DIRECTORY);
  fseek(dllFD, directoryOffset, SEEK_SET);
  fwrite(&exceptionDirectory, sizeof(exceptionDirectory), 1, dllFD);

  // 移除 COMDAT 标记：修复 PE 头中的段特征
  // 这解决了静态变量地址重定向问题
  // 对于每个段（TEXT, RDATA, DATA），需要修改其 PE 头描述符中的 Characteristics
  for (int i = 0; i < DllHackInfo::SECTION_COUNT; ++i) {
    if (DllHackInfoData.SectionInfos[i].HeaderPos > 0) {
      // 读取该段的 PE Header
      fseek(dllFD, DllHackInfoData.SectionInfos[i].HeaderPos, SEEK_SET);
      uint8_t sectionHeader[40]; // COFF Section Header 大小
      fread(sectionHeader, sizeof(sectionHeader), 1, dllFD);
      
      // Characteristics 字段在偏移 36 处（4 字节）
      uint32_t *characteristics = (uint32_t *)(sectionHeader + 36);
      uint32_t oldCharacteristics = *characteristics;
      
      // 清除 COMDAT 相关标记
      // 0x1000 = IMAGE_SCN_LNK_COMDAT
      // 0x0800 = IMAGE_SCN_LNK_REMOVE
      *characteristics &= ~(0x1000 | 0x0800);
      
      LLVM_JIT_PDB_LOG(Information, 
          "Section %d: Characteristics 0x%08X -> 0x%08X (removed COMDAT)",
          i, oldCharacteristics, *characteristics);
      
      // 写回修改后的 header
      fseek(dllFD, DllHackInfoData.SectionInfos[i].HeaderPos, SEEK_SET);
      fwrite(sectionHeader, sizeof(sectionHeader), 1, dllFD);
    }
  }

  // insert code
  if (CodeSection.mem.addr) {
    fseek(dllFD, long(codeOffInFile), 0);
    fwrite(CodeSection.mem.addr, CodeSection.mem.size, 1, dllFD);
  }
  if (DataRSection.mem.addr) {
    fseek(dllFD, long(dataROffInFile), 0);
    fwrite(DataRSection.mem.addr, DataRSection.mem.size, 1, dllFD);
  }
  if (DataRWSection.mem.addr) {
    fseek(dllFD, long(dataRWOffInFile), 0);
    fwrite(DataRWSection.mem.addr, DataRWSection.mem.size, 1, dllFD);
  }

  // rewrite GUID (look for RSDS in .dll, guid is just after)
  if (DllHackInfoData.PdbGuidPos >= 0) {
    fseek(dllFD, DllHackInfoData.PdbGuidPos, 0);
    fwrite(Guid.Guid, 1, 16, dllFD);
  }

  // rewrite PDB/DLL matching guid
  std::string guidStr(guidToStr(Guid));

  // rewrite PDB path
  if (DllHackInfoData.PdbFileNamePos >= 0) {
    std::string WinPdbPath = PdbPath;
    for (auto &c : WinPdbPath)
      if (c == '/')
        c = '\\';
    fseek(dllFD, DllHackInfoData.PdbFileNamePos, 0);
    fwrite(WinPdbPath.data(), WinPdbPath.size() + 1, 1, dllFD);
  }

  fclose(dllFD);

  // Release the temporary VirtualAlloc and load the DLL at the same address
  void* temporaryAddress = DllBaseAddress;
  VirtualFree(temporaryAddress, 0, MEM_RELEASE);
  
  loadDll();

  if (DllBaseAddress != temporaryAddress) {
      LLVM_JIT_PDB_LOG(Warning, "DLL loaded at 0x%p instead of expected 0x%p. Debugging might not work.", DllBaseAddress, temporaryAddress);
  }

  imageBase = (ULONG_PTR)DllBaseAddress;
  if (!runtimeFunctions.empty() &&
      !RtlLookupFunctionEntry(uint64_t(reinterpret_cast<uint8_t *>(DllBaseAddress) +
                                       runtimeFunctions.front().BeginAddress),
                              &imageBase, NULL)) {
    LLVM_JIT_PDB_LOG(
        Error, "Rtl Lookup failed, unwind infos was not exported correctly");
  }
}

void JITPDBMemoryManager::loadDll() {
  DllBaseAddress = LoadLibraryA(DllPath.c_str());
  assert(DllBaseAddress);
}

void JITPDBMemoryManager::unloadDll() {
  BOOL res = FreeLibrary((HMODULE)DllBaseAddress);
  (void)res;
  assert(res);
}

void JITPDBMemoryManager::reserveAllocationSpace(uintptr_t CodeSize,
    Align CodeAlign, uintptr_t RODataSize, Align RODataAlign,
    uintptr_t RWDataSize, Align RWDataAlign) {
  // 记录系统"预估"的大小
  LLVM_JIT_PDB_LOG(Info, "RESERVE_CALC: Code=%zu, ROData=%zu, RWData=%zu", CodeSize, RODataSize, RWDataSize);
  
  // 计算对齐后的实际需要大小
  uintptr_t alignedCodeSize = (CodeSize + CodeAlign.value() - 1) & ~(CodeAlign.value() - 1);
  uintptr_t alignedRODataSize = (RODataSize + RODataAlign.value() - 1) & ~(RODataAlign.value() - 1);
  uintptr_t alignedRWDataSize = (RWDataSize + RWDataAlign.value() - 1) & ~(RWDataAlign.value() - 1);
  
  // 记录预留的空间大小
  ReservedCodeSize = alignedCodeSize;
  ReservedRODataSize = alignedRODataSize;
  ReservedRWDataSize = alignedRWDataSize;
  
  uintptr_t totalRequired = alignedCodeSize + alignedRODataSize + alignedRWDataSize;
  
  LLVM_JIT_PDB_LOG(Information, 
                   "Reserving allocation space: code=%zu, rodata=%zu, rwdata=%zu, total=%zu bytes",
                   alignedCodeSize, alignedRODataSize, alignedRWDataSize, totalRequired)
  
  // 初始化或切换 DLL 模板
  if (!initDll(alignedCodeSize, alignedRODataSize, alignedRWDataSize)) {
      StatusValue = Status::OutOfMemory;
      return;
  }

  // Check if total memory is sufficient
  if (alignedCodeSize + alignedRODataSize + alignedRWDataSize > MemorySize) {
    NeedsResize = true;
    LLVM_JIT_PDB_LOG(Warning, 
                     "Insufficient memory space for allocation: "
                     "code=%zu + rodata=%zu + rwdata=%zu = %zu > %zu available.",
                     alignedCodeSize, alignedRODataSize, alignedRWDataSize,
                     alignedCodeSize + alignedRODataSize + alignedRWDataSize,
                     MemorySize);
  } else {
    NeedsResize = false;
  }
}

uint8_t *JITPDBMemoryManager::allocateCodeSection(uintptr_t Size,
                                                  unsigned Alignment,
                                                  unsigned SectionID,
                                                  StringRef SectionName) {
  // 记录实际"申请"的大小
  LLVM_JIT_PDB_LOG(Debug, "ALLOC_CODE_REQ: %s, Size=%zu, Align=%u", SectionName.data(), Size, Alignment);
  
  if (!IsInitialized) {
      // If reserveAllocationSpace wasn't called (unlikely in ORC), try to init with default size
      if (!initDll(Size, 0, 0)) return nullptr;
  }

  return CodeSection.allocate(this, Size, Alignment);
}

uint8_t *JITPDBMemoryManager::allocateDataSection(uintptr_t Size,
                                                  unsigned Alignment,
                                                  unsigned SectionID,
                                                  StringRef SectionName,
                                                  bool IsReadOnly) {
  // 记录实际"申请"的大小
  LLVM_JIT_PDB_LOG(Debug, "ALLOC_DATA_REQ: %s, Size=%zu, Align=%u, RO=%d", SectionName.data(), Size, Alignment, IsReadOnly);

  if (!IsInitialized) {
      if (!initDll(0, IsReadOnly ? Size : 0, IsReadOnly ? 0 : Size)) return nullptr;
  }

  uint8_t *mem;
  if (IsReadOnly)
    mem = DataRSection.allocate(this, Size, Alignment);
  else
    mem = DataRWSection.allocate(this, Size, Alignment);

  if (SectionName == ".pdata") {
    RFDataOffset = mem - (uint8_t *)DllBaseAddress;
    RFDataSize = Size;
  } else if (SectionName == ".xdata") {
    UWDataOffset = mem - (uint8_t *)DllBaseAddress;
    UWDataSize = Size;
  }
  return mem;
}

void JITPDBMemoryManager::notifyObjectLoaded(ExecutionEngine *EE,
                                             const object::ObjectFile &Obj) {
  if (StatusValue == Status::Allocating) {
    StatusValue = Status::ObjectFileEmitted;
    if (Obj.isCOFF()) {
      if (!PDBDontEmit) {
        bool result = PDBBuilder.commit(
            getPdbPath(), Guid,
            static_cast<object::COFFObjectFile const &>(Obj), PdbTplPath);
        if (!result) {
          StatusValue = Status::FailedToWritePDB;
          LLVM_JIT_PDB_LOG(Error, "Failed to write PDB on disk");
        }
      }
    } else {
      StatusValue = Status::COFFObjectFileRequired;
      LLVM_JIT_PDB_LOG(
          Error,
          "Emitted object file is not a pure COFF/CodeView file, no PDB can be "
          "emitted.");
    }
  }
}

void JITPDBMemoryManager::notifyObjectLoaded(RuntimeDyld& RTDyld,
    const object::ObjectFile& Obj) {
  RTDyldMemoryManager::notifyObjectLoaded(RTDyld, Obj);
  if (StatusValue == Status::Allocating) {
    StatusValue = Status::ObjectFileEmitted;
    if (Obj.isCOFF()) {
      if (!PDBDontEmit) {
        if (DeferredLoads) {
          std::lock_guard<std::mutex> Lock(DeferredLoads->Mutex);
          DeferredLoads->Pending[&Obj] = this;
          PendingObject = &Obj;
          return;
        }
        bool result = PDBBuilder.commit(
            getPdbPath(), Guid,
            static_cast<object::COFFObjectFile const &>(Obj), PdbTplPath);
        if (!result) {
          StatusValue = Status::FailedToWritePDB;
          LLVM_JIT_PDB_LOG(Error, "Failed to write PDB on disk");
        }
      }
    } else {
      StatusValue = Status::COFFObjectFileRequired;
      LLVM_JIT_PDB_LOG(
          Error,
          "Emitted object file is not a pure COFF/CodeView file, no PDB can be "
          "emitted.");
    }
  }
}

void JITPDBMemoryManager::DeferredPDBLoads::emit(
    const object::ObjectFile &Obj, const RuntimeDyld::LoadedObjectInfo &Loaded) {
  JITPDBMemoryManager *Manager;
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    auto I = Pending.find(&Obj);
    if (I == Pending.end())
      return;
    Manager = I->second;
    Manager->PendingObject = nullptr;
    Pending.erase(I);
  }
  // The object linking layer owns the memory manager until emission completes.
  Manager->emitLoadedPDB(static_cast<const object::COFFObjectFile &>(Obj), Loaded);
}

void JITPDBMemoryManager::emitLoadedPDB(
    const object::COFFObjectFile &Obj, const RuntimeDyld::LoadedObjectInfo &Loaded) {
  auto Contents = StringRef(reinterpret_cast<const char *>(GeneratedDllBytes.data()),
                            GeneratedDllBytes.size());
  auto Image = object::COFFObjectFile::create(MemoryBufferRef(Contents, DllPath));
  if (!Image) {
    auto Message = toString(Image.takeError());
    StatusValue = Status::FailedToWritePDB;
    LLVM_JIT_PDB_LOG(Error, "Failed to read JIT image section headers: %s",
                     Message.c_str());
    return;
  }
  SmallVector<object::coff_section, 4> SectionHeaders;
  for (const auto &Section : (*Image)->sections())
    SectionHeaders.push_back(*(*Image)->getCOFFSection(Section));

  if (!PDBBuilder.commit(getPdbPath(), Guid, Obj, PdbTplPath, &Loaded,
                         reinterpret_cast<uintptr_t>(DllBaseAddress), SectionHeaders)) {
    StatusValue = Status::FailedToWritePDB;
    LLVM_JIT_PDB_LOG(Error, "Failed to write PDB on disk");
  }
}

bool JITPDBMemoryManager::finalizeMemory(std::string *ErrMsg) {
  if (StatusValue == Status::OK) // already finalized once
    return false;
  assert((StatusValue == Status::ObjectFileEmitted ||
          StatusValue == Status::OutOfMemory ||
          StatusValue == Status::COFFObjectFileRequired) &&
         "cannot finalize while object file not emitted/loaded yet");
  if (StatusValue == Status::OutOfMemory) {
    if (ErrMsg)
      *ErrMsg = "JITPDBMemoryManager: Out of memory in DLL template";
    LLVM_JIT_PDB_LOG(Error, "Out of memory in DLL template");
    return true;
  }
  if (StatusValue == Status::COFFObjectFileRequired) {
    if (ErrMsg)
      *ErrMsg = "JITPDBMemoryManager: COFF object file required";
    LLVM_JIT_PDB_LOG(Error, "COFF object file required");
    // Continue anyway, just without PDB
  }
  if (StatusValue == Status::MemoryNotReady) {
    if (ErrMsg)
      *ErrMsg = "JITPDBMemoryManager: Memory not ready";
    return true;
  }
  reloadDll();
  
  uint8_t *expectedAddr = reinterpret_cast<uint8_t *>(DllBaseAddress) +
       DllHackInfoData.SectionInfos[DllHackInfo::TEXT].VirtualAddress;
  
  LLVM_JIT_PDB_LOG(Information,
      "DLL reloaded: MemoryStart=0x%p, DllBaseAddress=0x%p, Expected=0x%p",
      MemoryStart, DllBaseAddress, expectedAddr);
  
  if (MemoryStart != expectedAddr) {
    LLVM_JIT_PDB_LOG(
        Error, "memory not available : unable to reload backing dll in same "
               "virtual space, retry required");
    if (ErrMsg)
      *ErrMsg = "Unable to reload DLL at same virtual address";
    StatusValue = Status::MemoryNotReady;
    return true;
  } else {
    if (NotifyModuleEmitted)
      NotifyModuleEmitted(DllBaseAddress);
    StatusValue = Status::OK;
    return false;
  }
}

namespace {
inline uint8_t *AlignUp(uint8_t *value, size_t alignment) {
  size_t mask = alignment - 1;
  return reinterpret_cast<uint8_t *>((size_t(value) + mask) & ~mask);
}
} // namespace

uint8_t *JITPDBMemoryManager::Section::allocate(JITPDBMemoryManager *mgr,
                                                size_t size, size_t align) {
  assert(mgr->StatusValue == Status::Allocating);
  assert(cur != nullptr);
  cur = AlignUp(cur, align);
  if ((cur + size) < (mem.addr + mem.size)) {
    uint8_t *ptr = cur;
    cur = ptr + size;
    return ptr;
  } else {
    mgr->StatusValue = Status::OutOfMemory;
    return nullptr;
  }
}

void MemoryManagerNotifier::notifyObjectLoaded(JITEventListener::ObjectKey K, const llvm::object::ObjectFile& Obj,
  const llvm::RuntimeDyld::LoadedObjectInfo& LO)
{
  // Forward to MemoryManager
  MemMgr->notifyObjectLoaded(nullptr, Obj);
}
} // namespace llvm
