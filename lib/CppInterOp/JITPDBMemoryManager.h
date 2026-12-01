// license [
// This file is part of the LLVMJITPDB project. Copyright 2020 Vivien Millet.
// Distributed under the Apache License 2.0. Text available here at
// https://github.com/vlmillet/llvmjitpdb
// ]

#pragma once

#pragma warning(push, 0)
#include <llvm/DebugInfo/CodeView/GUID.h>
#include <llvm/ExecutionEngine/RTDyldMemoryManager.h>
#pragma warning(pop)
#include <llvm/ExecutionEngine/JITEventListener.h>
#include <memory>
#include <mutex>
#include <vector>
#include "JITPDBFileBuilder.h"

namespace llvm {
class JITPDBMemoryManager : public RTDyldMemoryManager {
public:
  class DeferredPDBLoads {
  public:
    void emit(const object::ObjectFile &Obj,
              const RuntimeDyld::LoadedObjectInfo &Loaded);

  private:
    friend class JITPDBMemoryManager;
    std::mutex Mutex;
    DenseMap<const object::ObjectFile *, JITPDBMemoryManager *> Pending;
  };

  enum class Status {
    Allocating,
    ObjectFileEmitted,
    FailedToWritePDB,
    COFFObjectFileRequired,
    UnableToWriteDLL,
    OK,
    MemoryNotReady,
    OutOfMemory,
  };

  JITPDBMemoryManager(StringRef PdbOutputPath, StringRef DllTemplatePath = StringRef(),
                      std::function<void(void *)> NotifyModuleEmittedCB =
                          std::function<void(void *)>(),
                      std::shared_ptr<DeferredPDBLoads> DeferredLoads = nullptr);
  ~JITPDBMemoryManager();

  static std::string selectDllTemplate(size_t RequiredSize, StringRef BaseTemplatePath);

  codeview::GUID const &getGuid() const { return Guid; }
  std::string const &getPdbPath() const { return PdbPath; }
  std::string const &getDllPath() const { return DllPath; }
  std::string const &getOutputPath() const { return OutputPath; }

  JITPDBMemoryManager &setVerbose(bool Verbose) {
    this->Verbose = Verbose;
    return *this;
  }
  JITPDBMemoryManager &setDontEmitPDBFile(bool Dont) {
    this->PDBDontEmit = Dont;
    return *this;
  }

  pdb::JITPDBFileBuilder &getPDBFileBuilder() { return PDBBuilder; }
  pdb::JITPDBFileBuilder const &getPDBFileBuilder() const { return PDBBuilder; }

  Status getStatus() const { return StatusValue; }

  // Get the reserved allocation space requirements
  uintptr_t getReservedCodeSize() const { return ReservedCodeSize; }
  uintptr_t getReservedRODataSize() const { return ReservedRODataSize; }
  uintptr_t getReservedRWDataSize() const { return ReservedRWDataSize; }
  uintptr_t getReservedTotalSize() const { return ReservedCodeSize + ReservedRODataSize + ReservedRWDataSize; }
  bool needsResize() const { return NeedsResize; }

  struct DllHackInfo {
    enum SectionID { TEXT, RDATA, PDATA, XDATA, SECTION_COUNT };

    int SubSectionParent[SECTION_COUNT] = {-1, -1, -1, 1};

    struct SectionInfo {
      int HeaderPos;
      int VirtualAddress;
      int Size;
      int FilePos;
    } SectionInfos[SECTION_COUNT];

    int TimeStampPos = 0;
    int PdbFileNamePos = 0;
    int PdbGuidPos = 0;

  };

protected:
  // choose the size of dll template
  bool needsToReserveAllocationSpace() override { return true; }
  void reserveAllocationSpace(uintptr_t CodeSize, Align CodeAlign, uintptr_t RODataSize, Align RODataAlign, uintptr_t RWDataSize, Align RWDataAlign) override;
  
  uint8_t *allocateCodeSection(uintptr_t Size, unsigned Alignment,
                               unsigned SectionID,
                               StringRef SectionName) override;
  uint8_t *allocateDataSection(uintptr_t Size, unsigned Alignment,
                               unsigned SectionID, StringRef SectionName,
                               bool IsReadOnly) override;
  void notifyObjectLoaded(ExecutionEngine *EE,
                          const object::ObjectFile &) override;
  void notifyObjectLoaded(RuntimeDyld& RTDyld,
                          const object::ObjectFile& Obj) override;
  bool finalizeMemory(std::string *) override;

private:
  void createDll();
  void loadDll();
  void reloadDll();
  void unloadDll();
  bool initDll(uintptr_t RequiredCode, uintptr_t RequiredROData, uintptr_t RequiredRWData);
  void emitLoadedPDB(const object::COFFObjectFile &Obj,
                     const RuntimeDyld::LoadedObjectInfo &Loaded);

private:
  struct Section {
    struct MemBlock {
      uint8_t *addr;
      size_t size;
    };
    MemBlock mem = MemBlock{0, 0};
    uint8_t *cur = nullptr;

    uint8_t *allocate(JITPDBMemoryManager *mgr, size_t size, size_t align);
  };
  DllHackInfo DllHackInfoData;
  Section CodeSection;
  Section DataRSection;
  Section DataRWSection;
  uint64_t RFDataOffset = 0;
  uint64_t RFDataSize = 0;
  uint64_t UWDataOffset = 0;
  uint64_t UWDataSize = 0;
  void *DllBaseAddress = nullptr;
  uint8_t *MemoryStart = nullptr;
  size_t MemorySize = 0;
  codeview::GUID Guid;
  pdb::JITPDBFileBuilder PDBBuilder;
  std::string PdbPath;
  std::string PdbName;
  std::string OutputPath;
  std::string DllPath;
  std::string PdbTplPath;
  std::string DllTplPath;
  std::function<void(void*)> NotifyModuleEmitted;
  std::shared_ptr<DeferredPDBLoads> DeferredLoads;
  const object::ObjectFile *PendingObject = nullptr;
  Status StatusValue = Status::Allocating;
  bool Verbose = false;
  bool PDBDontEmit = false;
  bool IsInitialized = false;
  std::vector<uint8_t> GeneratedDllBytes;
  
  // Reserved allocation space tracking for dynamic DLL size selection
  uintptr_t ReservedCodeSize = 0;
  uintptr_t ReservedRODataSize = 0;
  uintptr_t ReservedRWDataSize = 0;
  bool NeedsResize = false;
  
  friend class MemoryManagerNotifier;
};
  
  class MemoryManagerNotifier : public JITEventListener {
    JITPDBMemoryManager* MemMgr;
  public:
    MemoryManagerNotifier(JITPDBMemoryManager* MM) : MemMgr(MM) {}
    
  public:
    void notifyObjectLoaded(
        JITEventListener::ObjectKey K,
        const llvm::object::ObjectFile &Obj,
        const llvm::RuntimeDyld::LoadedObjectInfo &LO) override;
  };
  
} // namespace llvm
