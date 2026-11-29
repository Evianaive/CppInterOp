#ifndef GEN_DLL_TEMPLATE_H
#define GEN_DLL_TEMPLATE_H

#include <stdint.h>
#include <windows.h>

#pragma pack(push, 1)

// JIT_RUNTIME_FUNCTION: Describes a single JIT-compiled function for exception handling.
// x64 Windows uses this structure in the .pdata section to locate unwind info.
// - BeginAddress: RVA where the function code starts
// - EndAddress: RVA where the function code ends (exclusive)
// - UnwindInfoAddress: RVA pointing to UNWIND_INFO in the .rdata section
struct JIT_RUNTIME_FUNCTION {
    uint32_t BeginAddress;
    uint32_t EndAddress;
    uint32_t UnwindInfoAddress;
};

// DLL_HACK_INFO: Holds positions and metadata used by JITPDB's reloadDll() to
// patch the embedded DLL at runtime after LoadLibrary(). This is NOT part of the
// PE format -- it is a side-channel structure that tells the reload logic where
// to write what when the template DLL is loaded at a different base address.
// - SubSectionParent: CodeView debug info subsection type indices (used for rebuilding debug info)
// - SectionInfos: Per-section metadata (header file offset, VA, size, raw file offset)
// - TimeStampPos: File offset of the COFF TimeDateStamp field (0xC8) for rebasing
// - PdbFileNamePos, PdbGuidPos: Offsets within the RSDS record for PDB path/GUID patching
struct DLL_HACK_INFO {
    int SubSectionParent[4];
    struct SectionInfo {
        int HeaderPos;    // File offset of the IMAGE_SECTION_HEADER
        int VirtualAddress; // Section's starting RVA
        int Size;         // Size of the section (raw data size)
        int FilePos;      // File offset where raw data begins
    } SectionInfos[4];
    int TimeStampPos;
    int PdbFileNamePos;
    int PdbGuidPos;
};

#pragma pack(pop)

// Aggregated result of template generation: raw bytes of the PE DLL and MSF PDB,
// plus the DLL_HACK_INFO for runtime patching.
struct DLLTemplateResult {
    uint8_t* dllBuffer;
    uint32_t dllSize;
    uint8_t* pdbBuffer;
    uint32_t pdbSize;
    DLL_HACK_INFO hck;
};

// Rounds `size` up to the nearest multiple of `alignment` (power of 2).
uint32_t Align(uint32_t size, uint32_t alignment);

// Computes the number of JIT stub functions and the offset of the first function
// within the .text section, based on the requested .text virtual size.
// The heuristics were derived from analyzing real jitmemgen output across
// multiple size tiers (1KB–512KB), matching function count and first-offset patterns.
void computeFuncCountAndOffset(uint32_t requestedTextSize, uint32_t& numFunctions, uint32_t& firstFuncOffset);

// Generates the raw bytes of a valid PE32+ DLL that can be loaded by LoadLibrary().
// The DLL contains:
//   .text   — INT3 padding + repeating x64 function stubs (sub rsp,0x88 / imul / add / ret)
//   .rdata  — unwind info entries (8 bytes each, referencing UNWIND_INFO)
//   .pdata  — RUNTIME_FUNCTION array for exception handling
//   .reloc  — BASE_RELOCATION block
// Outputs:
//   - dllBuffer (caller owns), dllSize, rdataFileOff, rsdsFileOffset, pdbPathFileOffset
//   - hck (DLL_HACK_INFO filled in for runtime patching)
uint8_t* generateDLLTemplateBody(uint32_t requestedTextSize, uint32_t& totalFileSize,
                                  uint32_t& rdataFileOff, uint32_t& rsdsFileOffset,
                                  uint32_t& pdbPathFileOffset, uint32_t numFunctions,
                                  uint32_t firstFuncOffset, DLL_HACK_INFO& hck);

// Generates a minimal Microsoft PDB ( MSF 7.00 format ) containing:
//   - Standard MSF header and block directory
//   - A root stream pointing to a name stream
//   - A placeholder PDB path string (to be patched at runtime)
uint8_t* generatePDBTemplate(uint32_t& pdbSize, uint32_t& pdbPathOffset);

// Convenience wrapper: generates both DLL and PDB templates in one call.
DLLTemplateResult generateAllTemplates(uint32_t requestedTextSize);

// Frees both buffers in a DLLTemplateResult.
void freeTemplateResult(DLLTemplateResult& result);

// Emits the raw DLL bytes and DLL_HACK_INFO as C++ arrays (JITPDB_DLL / JITPDB_HCK).
// The output .cpp can be compiled and linked to embed the template into the binary.
void emitEmbeddedDLL_CPP(const char* outputPath, const uint8_t* dllBuffer, uint32_t dllSize,
                        const DLL_HACK_INFO& hck);

// Emits the raw PDB bytes as a C++ array (JITPDB_PDB).
void emitEmbeddedPDB_CPP(const char* outputPath, const uint8_t* pdbBuffer, uint32_t pdbSize);

// Writes jitmem.dll, jitmem.pdb, jitmem.hck, EMBEDDED_DLL.cpp, EMBEDDED_PDB.cpp
// to `outputDir`.
void emitTemplateFiles(const char* outputDir, const uint8_t* dllBuffer, uint32_t dllSize,
                       const uint8_t* pdbBuffer, uint32_t pdbSize, const DLL_HACK_INFO& hck);

#endif
