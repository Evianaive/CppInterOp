#include "GenDllPDBTemplate.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ========== PE 文件布局常量 ==========
// PE 签名位于文件偏移 0xC0（标准位置）
const uint32_t PE_SIGNATURE_OFFSET = 0xC0;
// COFF Header 紧跟在 PE 签名之后（0xC4）
const uint32_t COFF_HEADER_OFFSET = PE_SIGNATURE_OFFSET + 4;
// Optional Header 紧跟在 COFF Header 之后（0xD8）
// COFF Header 大小固定 20 字节
const uint32_t OPTIONAL_HEADER_OFFSET = COFF_HEADER_OFFSET + 20;
// Section Headers 紧跟在 Optional Header 之后（0x1C8）
// Optional Header (PE32+) 大小固定 240 字节
const uint32_t SECTION_HEADERS_OFFSET = OPTIONAL_HEADER_OFFSET + 240;

// ========== 对齐常量 ==========
const uint32_t FILE_ALIGN = 0x200;      // 文件数据对齐粒度（512 字节）
const uint32_t SECTION_ALIGN = 0x1000; // 虚拟内存对齐粒度（4KB 页）

// ========== 函数码布局 ==========
// 每个 JIT stub 函数的大小（字节）：41 字节代码 + 7 字节 NOP padding = 48 字节对齐
const uint32_t FUNCTION_SIZE = 41;
const uint32_t FUNCTION_ALIGN = 48;

// ========== PDB MSF 格式常量 ==========
const uint32_t PDB_BLOCK_SIZE = 0x1000; // PDB 文件每块大小为 4KB

// ========== COFF Header 字段偏移 ==========
const uint32_t COFF_CHAR_OFFSET = COFF_HEADER_OFFSET + 0x12;
const uint32_t COFF_TIMESTAMP = COFF_HEADER_OFFSET + 0x08;

// ========== Optional Header (PE32+) 字段偏移 ==========
// 使用 MSVC winnt.h 的结构布局（而非 PE 规范）。
// 关键差异：MSVC 在 0x08 处有 SizeOfInitializedData，在 0x14 处有 BaseOfCode；
// PE 规范在 0x08 处是 SizeOfInitializedData，但 BaseOfCode 在 0x1C。
// 参考 DLL 确认使用的是 MSVC 布局。
const uint32_t OPT_MAGIC = OPTIONAL_HEADER_OFFSET + 0x00;    // 0x020B = PE32+
const uint32_t OPT_LINKER_VER = OPTIONAL_HEADER_OFFSET + 0x02;
const uint32_t OPT_SIZE_OF_CODE = OPTIONAL_HEADER_OFFSET + 0x04;
const uint32_t OPT_SIZE_OF_INIT_DATA = OPTIONAL_HEADER_OFFSET + 0x08;
const uint32_t OPT_SIZE_OF_UNINIT_DATA = OPTIONAL_HEADER_OFFSET + 0x0C;
const uint32_t OPT_ADDR_OF_ENTRY = OPTIONAL_HEADER_OFFSET + 0x10; // 入口点 RVA
const uint32_t OPT_BASE_OF_CODE = OPTIONAL_HEADER_OFFSET + 0x14;   // 代码段起始 RVA
const uint32_t OPT_IMAGE_BASE = OPTIONAL_HEADER_OFFSET + 0x18;    // 镜像加载基址（64 位）
const uint32_t OPT_SECTION_ALIGN = OPTIONAL_HEADER_OFFSET + 0x20; // 虚拟对齐
const uint32_t OPT_FILE_ALIGN = OPTIONAL_HEADER_OFFSET + 0x24;   // 文件对齐
const uint32_t OPT_OS_VER = OPTIONAL_HEADER_OFFSET + 0x28;
const uint32_t OPT_SUBSYS_VER = OPTIONAL_HEADER_OFFSET + 0x2C;
const uint32_t OPT_MAJOR_IMAGE_VER = OPTIONAL_HEADER_OFFSET + 0x2E;
const uint32_t OPT_MINOR_IMAGE_VER = OPTIONAL_HEADER_OFFSET + 0x30;
const uint32_t OPT_MAJOR_SUBSYS_VER = OPTIONAL_HEADER_OFFSET + 0x32;
const uint32_t OPT_MINOR_SUBSYS_VER = OPTIONAL_HEADER_OFFSET + 0x34;
const uint32_t OPT_WIN32_VER = OPTIONAL_HEADER_OFFSET + 0x38; // 未使用
const uint32_t OPT_SIZE_OF_IMAGE = OPTIONAL_HEADER_OFFSET + 0x38; // 镜像总大小（对齐后）
const uint32_t OPT_SIZE_OF_HEADERS = OPTIONAL_HEADER_OFFSET + 0x3C; // 头总大小（对齐后）
const uint32_t OPT_CHECKSUM = OPTIONAL_HEADER_OFFSET + 0x40;
const uint32_t OPT_SUBSYSTEM = OPTIONAL_HEADER_OFFSET + 0x44;    // 2 = WINDOWS_CUI
const uint32_t OPT_DLL_CHAR = OPTIONAL_HEADER_OFFSET + 0x46;     // DLL 特性标志
const uint32_t OPT_STACK_RESERVE = OPTIONAL_HEADER_OFFSET + 0x48; // 栈保留大小
const uint32_t OPT_STACK_COMMIT = OPTIONAL_HEADER_OFFSET + 0x50;  // 栈初始提交大小
const uint32_t OPT_HEAP_RESERVE = OPTIONAL_HEADER_OFFSET + 0x58; // 堆保留大小
const uint32_t OPT_HEAP_COMMIT = OPTIONAL_HEADER_OFFSET + 0x60; // 堆初始提交大小
const uint32_t OPT_LOADER_FLAGS = OPTIONAL_HEADER_OFFSET + 0x68;
const uint32_t OPT_NUM_RVA = OPTIONAL_HEADER_OFFSET + 0x6C;     // DataDirectory 条目数
const uint32_t OPT_DATA_DIR = OPTIONAL_HEADER_OFFSET + 0x70;     // DataDirectory 数组起始

// 对齐函数：向上对齐到 alignment 的倍数（要求 alignment 是 2 的幂）
uint32_t Align(uint32_t size, uint32_t alignment) {
    return (size + alignment - 1) & ~(alignment - 1);
}

// 根据请求的 .text 虚拟大小，计算函数数量和第一个函数的偏移。
// 这些经验公式来自对 jitmemgen.exe 输出（1KB/4KB/8KB/16KB/512KB）的逆向分析。
// 不同大小区间有不同的填充策略：INT3 padding 越多，函数越靠后。
void computeFuncCountAndOffset(uint32_t requestedTextSize, uint32_t& numFunctions, uint32_t& firstFuncOffset) {
    if (requestedTextSize <= 1024) {
        numFunctions = 42;
        firstFuncOffset = 0xB0; // 函数从 .text 偏移 0xB0 开始，前面是 INT3 padding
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
}

// 生成 DLL 模板主体：构建一个完整的 PE32+ DLL 字节缓冲区。
// 返回值：malloc 分配的缓冲区（由调用者负责 free），以及多个通过引用返回的偏移量。
uint8_t* generateDLLTemplateBody(uint32_t requestedTextSize, uint32_t& totalFileSize,
                                  uint32_t& rdataFileOff, uint32_t& rsdsFileOffset,
                                  uint32_t& pdbPathFileOffset, uint32_t numFunctions,
                                  uint32_t firstFuncOffset, DLL_HACK_INFO& hck) {
    // ---------- 计算各节的大小 ----------

    // .text 节
    // 虚拟大小 = INT3 padding (firstFuncOffset) + 所有函数占用 (numFunctions * FUNCTION_ALIGN)
    uint32_t textVSize = firstFuncOffset + numFunctions * FUNCTION_ALIGN;
    // 原始大小（文件中的大小）必须按 FILE_ALIGN (0x200) 对齐
    uint32_t textRawSize = Align(textVSize, FILE_ALIGN);

    // .rdata 节：存储 unwind info（每个函数 8 字节）
    uint32_t rdataVSize = numFunctions * 8;
    uint32_t rdataRawSize = Align(rdataVSize, FILE_ALIGN);

    // .pdata 节：存储 RUNTIME_FUNCTION（每个函数 12 字节）
    uint32_t pdataVSize = numFunctions * sizeof(JIT_RUNTIME_FUNCTION);
    uint32_t pdataRawSize = Align(pdataVSize, FILE_ALIGN);

    // .reloc 节：BASE_RELOCATION 块（只有 1 个页条目：pageVA=0, size=8）
    uint32_t relocVSize = 0x8;
    uint32_t relocRawSize = FILE_ALIGN; // 按文件对齐填充到 0x200

    // ---------- 计算文件布局 ----------

    // 头部总大小（DOS stub + PE sig + COFF + OptHdr + SecHdrs），按 FILE_ALIGN 对齐
    uint32_t headersSize = Align(SECTION_HEADERS_OFFSET + 4 * 40, FILE_ALIGN);

    // 各节的文件偏移（每个节按 FILE_ALIGN 边界对齐）
    uint32_t textFileOff = headersSize;
    rdataFileOff = Align(textFileOff + textRawSize, FILE_ALIGN);
    uint32_t pdataFileOff = Align(rdataFileOff + rdataRawSize, FILE_ALIGN);
    uint32_t relocFileOff = Align(pdataFileOff + pdataRawSize, FILE_ALIGN);
    totalFileSize = relocFileOff + relocRawSize;

    // 各节的虚拟地址（VA），按 SECTION_ALIGN (0x1000) 对齐
    // .text 从固定地址 0x1000 开始（与参考 DLL 一致）
    uint32_t rdataVA = Align(0x1000 + textVSize, SECTION_ALIGN);
    uint32_t pdataVA = Align(rdataVA + rdataVSize, SECTION_ALIGN);
    uint32_t relocVA = Align(pdataVA + pdataVSize, SECTION_ALIGN);

    // SizeOfImage：整个镜像总大小（按 SECTION_ALIGN 对齐）
    uint32_t sizeOfImage = Align(relocVA + relocVSize, SECTION_ALIGN);

    // ---------- 分配缓冲区并初始化为零 ----------
    uint8_t* buffer = (uint8_t*)calloc(totalFileSize, 1);
    if (!buffer) return nullptr;

    // ---------- 写入 DOS Header ----------
    PIMAGE_DOS_HEADER dosHdr = (PIMAGE_DOS_HEADER)buffer;
    dosHdr->e_magic = IMAGE_DOS_SIGNATURE; // "MZ"
    dosHdr->e_lfanew = PE_SIGNATURE_OFFSET; // 指向 PE 签名的偏移

    // DOS stub：标准 MS-DOS 兼容代码（打印 "This program cannot be run in DOS mode"）
    uint8_t* dosStub = buffer + 0x40;
    dosStub[0] = 0x0E; dosStub[1] = 0x1F; dosStub[2] = 0xBA; dosStub[3] = 0x0E;
    dosStub[4] = 0x00; dosStub[5] = 0xB4; dosStub[6] = 0x09; dosStub[7] = 0xCD;
    dosStub[8] = 0x21; dosStub[9] = 0xB8; dosStub[10] = 0x01; dosStub[11] = 0x4C;
    dosStub[12] = 0xCD; dosStub[13] = 0x21;
    memcpy(dosStub + 14, "This program cannot be run in DOS mode.\r\r\n$", 43);

    // ---------- 写入 PE 签名 ----------
    *(uint32_t*)(buffer + PE_SIGNATURE_OFFSET) = IMAGE_NT_SIGNATURE; // "PE\0\0"

    // ---------- 写入 COFF Header ----------
    *(uint16_t*)(buffer + COFF_HEADER_OFFSET + 0x00) = IMAGE_FILE_MACHINE_AMD64; // 0x8664
    *(uint16_t*)(buffer + COFF_HEADER_OFFSET + 0x02) = 4; // 节数量
    *(uint32_t*)(buffer + COFF_HEADER_OFFSET + 0x04) = (uint32_t)time(nullptr); // 时间戳
    *(uint32_t*)(buffer + COFF_HEADER_OFFSET + 0x08) = 0; // PointerToSymbolTable（未用）
    *(uint32_t*)(buffer + COFF_HEADER_OFFSET + 0x0C) = 0; // NumberOfSymbols（未用）
    *(uint16_t*)(buffer + COFF_HEADER_OFFSET + 0x10) = 240; // SizeOfOptionalHeader（PE32+ 固定 240）
    *(uint16_t*)(buffer + COFF_CHAR_OFFSET) = 0x2022; // Characteristics

    // ---------- 写入 Optional Header (PE32+) ----------
    *(uint16_t*)(buffer + OPT_MAGIC) = 0x020B; // PE32+
    buffer[OPT_LINKER_VER + 0] = 14; // Linker version major
    buffer[OPT_LINKER_VER + 1] = 42; // Linker version minor
    *(uint32_t*)(buffer + OPT_SIZE_OF_CODE) = textRawSize;
    *(uint32_t*)(buffer + OPT_SIZE_OF_INIT_DATA) = rdataRawSize + pdataRawSize;
    *(uint32_t*)(buffer + OPT_SIZE_OF_UNINIT_DATA) = 0;
    *(uint32_t*)(buffer + OPT_ADDR_OF_ENTRY) = 0; // 无入口点（由调用者决定）
    *(uint32_t*)(buffer + OPT_BASE_OF_CODE) = 0x1000; // 代码段起始 RVA
    *(uint64_t*)(buffer + OPT_IMAGE_BASE) = 0x180000000ULL; // 加载基址（jitmemgen 使用的值）
    *(uint32_t*)(buffer + OPT_SECTION_ALIGN) = SECTION_ALIGN;
    *(uint32_t*)(buffer + OPT_FILE_ALIGN) = FILE_ALIGN;
    *(uint16_t*)(buffer + OPT_OS_VER) = 1;       // MajorOSVersion
    *(uint16_t*)(buffer + OPT_OS_VER + 2) = 0;   // MinorOSVersion
    *(uint16_t*)(buffer + OPT_SUBSYS_VER) = 6;   // MajorSubsystemVersion
    *(uint16_t*)(buffer + OPT_SUBSYS_VER + 2) = 0; // MinorSubsystemVersion
    *(uint16_t*)(buffer + OPT_MAJOR_IMAGE_VER) = 0;
    *(uint16_t*)(buffer + OPT_MAJOR_IMAGE_VER + 2) = 0;
    *(uint16_t*)(buffer + OPT_MAJOR_SUBSYS_VER) = 6;
    *(uint16_t*)(buffer + OPT_MAJOR_SUBSYS_VER + 2) = 0;
    *(uint16_t*)(buffer + OPT_MINOR_SUBSYS_VER) = 0;
    *(uint32_t*)(buffer + OPT_WIN32_VER) = 0;
    *(uint32_t*)(buffer + OPT_SIZE_OF_IMAGE) = sizeOfImage;
    *(uint32_t*)(buffer + OPT_SIZE_OF_HEADERS) = headersSize;
    *(uint32_t*)(buffer + OPT_CHECKSUM) = 0;
    *(uint16_t*)(buffer + OPT_SUBSYSTEM) = 2; // WINDOWS_CUI
    *(uint16_t*)(buffer + OPT_DLL_CHAR) = 0x0160; // DYNAMIC_BASE | NX_COMPAT | TERMINAL_SERVER_AWARE
    *(uint64_t*)(buffer + OPT_STACK_RESERVE) = 0x100000ULL;
    *(uint64_t*)(buffer + OPT_STACK_COMMIT) = 0x1000ULL;
    *(uint64_t*)(buffer + OPT_HEAP_RESERVE) = 0x100000ULL;
    *(uint64_t*)(buffer + OPT_HEAP_COMMIT) = 0x1000ULL;
    *(uint32_t*)(buffer + OPT_LOADER_FLAGS) = 0;
    *(uint32_t*)(buffer + OPT_NUM_RVA) = 16; // DataDirectory 条目数量（固定 16）

    // ---------- 写入 DataDirectory ----------
    // 16 个 DataDirectory 条目，每个 8 字节（RVA + Size）。
    // LoadLibrary() 要求 BASE_RELOC (entry 5) 和 DEBUG (entry 6) 必须存在且指向有效数据。
    uint8_t* dataDir = buffer + OPT_DATA_DIR;
    for (int i = 0; i < 16; i++) {
        *(uint32_t*)(dataDir + i * 8) = 0;     // RVA = 0
        *(uint32_t*)(dataDir + i * 8 + 4) = 0; // Size = 0
    }
    // Entry 5: IMAGE_DIRECTORY_ENTRY_BASERELOC
    // 指向 .reloc 节（relocVA 是节起始 RVA）
    uint32_t relocRVA = relocVA;
    uint32_t relocSize = relocVSize;
    *(uint32_t*)(dataDir + 5 * 8 + 0) = relocRVA;
    *(uint32_t*)(dataDir + 5 * 8 + 4) = relocSize;
    // Entry 6: IMAGE_DIRECTORY_ENTRY_DEBUG
    // 指向 .rdata 中 RSDS 记录所在位置（rdataVA + 0x144）
    uint32_t debugRVA = rdataVA + 0x144;
    uint32_t debugSize = 0x38; // DEBUG_DIRECTORY 结构大小
    *(uint32_t*)(dataDir + 6 * 8 + 0) = debugRVA;
    *(uint32_t*)(dataDir + 6 * 8 + 4) = debugSize;

    // ---------- 写入 Section Headers ----------
    // 每个 IMAGE_SECTION_HEADER 固定 40 字节

    uint8_t* sections = buffer + SECTION_HEADERS_OFFSET;

    // .text 节
    uint8_t* textSec = sections + 0 * 40;
    memcpy(textSec + 0, ".text\0\0\0", 8);
    *(uint32_t*)(textSec + 8) = textVSize;
    *(uint32_t*)(textSec + 12) = 0x1000; // VirtualAddress
    *(uint32_t*)(textSec + 16) = textRawSize;
    *(uint32_t*)(textSec + 20) = textFileOff;
    *(uint32_t*)(textSec + 24) = 0; // PointerToRelocations
    *(uint32_t*)(textSec + 28) = 0; // NumberOfRelocations
    *(uint16_t*)(textSec + 32) = 0; // NumberOfLinenumbers
    *(uint16_t*)(textSec + 34) = 0; // Characteristics 前面部分
    *(uint32_t*)(textSec + 36) = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE;

    // .rdata 节
    uint8_t* rdataSec = sections + 1 * 40;
    memcpy(rdataSec + 0, ".rdata\0\0", 8);
    *(uint32_t*)(rdataSec + 8) = rdataVSize;
    *(uint32_t*)(rdataSec + 12) = rdataVA;
    *(uint32_t*)(rdataSec + 16) = rdataRawSize;
    *(uint32_t*)(rdataSec + 20) = rdataFileOff;
    *(uint32_t*)(rdataSec + 24) = 0;
    *(uint32_t*)(rdataSec + 28) = 0;
    *(uint16_t*)(rdataSec + 32) = 0;
    *(uint16_t*)(rdataSec + 34) = 0;
    *(uint32_t*)(rdataSec + 36) = IMAGE_SCN_MEM_READ | IMAGE_SCN_CNT_INITIALIZED_DATA;

    // .pdata 节
    uint8_t* pdataSec = sections + 2 * 40;
    memcpy(pdataSec + 0, ".pdata\0\0", 8);
    *(uint32_t*)(pdataSec + 8) = pdataVSize;
    *(uint32_t*)(pdataSec + 12) = pdataVA;
    *(uint32_t*)(pdataSec + 16) = pdataRawSize;
    *(uint32_t*)(pdataSec + 20) = pdataFileOff;
    *(uint32_t*)(pdataSec + 24) = 0;
    *(uint32_t*)(pdataSec + 28) = 0;
    *(uint16_t*)(pdataSec + 32) = 0;
    *(uint16_t*)(pdataSec + 34) = 0;
    *(uint32_t*)(pdataSec + 36) = IMAGE_SCN_MEM_READ | IMAGE_SCN_CNT_INITIALIZED_DATA;

    // .reloc 节
    uint8_t* relocSec = sections + 3 * 40;
    memcpy(relocSec + 0, ".reloc\0\0", 8);
    *(uint32_t*)(relocSec + 8) = relocVSize;
    *(uint32_t*)(relocSec + 12) = relocVA;
    *(uint32_t*)(relocSec + 16) = relocRawSize;
    *(uint32_t*)(relocSec + 20) = relocFileOff;
    *(uint32_t*)(relocSec + 24) = 0;
    *(uint32_t*)(relocSec + 28) = 0;
    *(uint16_t*)(relocSec + 32) = 0;
    *(uint16_t*)(relocSec + 34) = 0;
    *(uint32_t*)(relocSec + 36) = 0x42000040; // IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_INITIALIZED_DATA | 0x00400000

    // ---------- 写入 .text 节数据 ----------
    // 每个 JIT 函数 stub（41 字节）：
    //   48 81 EC 88 00 00 00     sub rsp, 0x88        ; 分配 136 字节栈帧（8 个 i32）
    //   89 C8                    mov eax, ecx         ; r0 = x
    //   0F AF C2 44 01 C0        imul eax, edx        ; r0 *= y
    //   0F AF C2 44 01 C0        imul eax, edx        ; r0 *= y
    //   0F AF C2 44 01 C0        imul eax, edx        ; r0 *= y
    //   0F AF C2 44 01 C0        imul eax, edx        ; r0 *= y (×4 = x*y^4)
    //   48 81 C4 88 00 00 00     add rsp, 0x88        ; 释放栈帧
    //   C3                        ret                  ; 返回 (x*y^4 + z*?)
    // 注意：实际 LLVM IR 中的模式是 mul(x,y)+add(+z)×4 循环，
    // x64 汇编使用 rax (累积) + rdx (y) + r8d (z) 的寄存器约定。
    uint8_t* textData = buffer + textFileOff;

    uint8_t funcCode[] = {
        0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00,
        0x89, 0xC8,
        0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0,
        0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0,
        0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0,
        0x0F, 0xAF, 0xC2, 0x44, 0x01, 0xC0,
        0x48, 0x81, 0xC4, 0x88, 0x00, 0x00, 0x00,
        0xC3
    };

    // 每个函数后面填充 7 字节 NOP，使总大小达到 48 字节对齐
    uint8_t funcPadding[] = { 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 };

    // .text 开头填充 3 字节 INT3（0xCC）
    textData[0] = 0xCC;
    textData[1] = 0xCC;
    textData[2] = 0xCC;

    // 写入所有函数
    for (uint32_t i = 0; i < numFunctions; i++) {
        uint8_t* funcSlot = textData + firstFuncOffset + i * FUNCTION_ALIGN;
        memcpy(funcSlot, funcCode, FUNCTION_SIZE);
        memcpy(funcSlot + FUNCTION_SIZE, funcPadding, 7);
    }

    // ---------- 写入 .rdata 节数据 ----------
    // 每个函数的 unwind info：8 字节 = 4 字节 RVA 指针 + 4 字节 UNWIND_INFO magic
    // RVA 指向同一个 8 字节条目（自引用），UNWIND_INFO 字节为 00 00 50 69
    // 这对应一个简单的 prologue (sub rsp,88h) 的 unwind 描述
    uint8_t* rdataData = buffer + rdataFileOff;

    for (uint32_t i = 0; i < numFunctions; i++) {
        uint8_t* u = rdataData + i * 8;
        uint32_t unwindRef = rdataVA + i * 8;
        u[0] = (unwindRef >> 0) & 0xFF;
        u[1] = (unwindRef >> 8) & 0xFF;
        u[2] = (unwindRef >> 16) & 0xFF;
        u[3] = (unwindRef >> 24) & 0xFF;
        u[4] = 0x00;
        u[5] = 0x00;
        u[6] = 0x50;
        u[7] = 0x69;
    }

    // ---------- 写入 .pdata 节数据 ----------
    // 每个函数的 RUNTIME_FUNCTION：Begin/End Address + UnwindInfoAddress (RVA)
    JIT_RUNTIME_FUNCTION* pdataFuncs = (JIT_RUNTIME_FUNCTION*)(buffer + pdataFileOff);

    for (uint32_t i = 0; i < numFunctions; i++) {
        uint32_t funcBegin = 0x1000 + firstFuncOffset + i * FUNCTION_ALIGN;
        pdataFuncs[i].BeginAddress = funcBegin;
        pdataFuncs[i].EndAddress = funcBegin + FUNCTION_SIZE;
        pdataFuncs[i].UnwindInfoAddress = rdataVA + i * 8;
    }

    // ---------- 写入 .reloc 节数据 ----------
    // BASE_RELOCATION 块：仅包含一个条目（pageVA=0, blockSize=8）
    // pageVA=0 表示相对于镜像基址 0 的重定位（实际由 LoadLibrary 调整）
    *(uint32_t*)(buffer + relocFileOff + 0) = 0x0000; // PageOffset (RVA)
    *(uint32_t*)(buffer + relocFileOff + 4) = 0x0008; // BlockSize (8 = header only, no entries)

    // ---------- 计算 RSDS / PDB 路径在 .rdata 中的偏移 ----------
    // RSDS 记录位于 .rdata 节偏移 0x144 处
    // 格式: 4(RSDS签名) + 16(GUID) + 4(年龄) + 变长(路径+'\0')
    rsdsFileOffset = rdataFileOff + 0x144;
    pdbPathFileOffset = rsdsFileOffset + 4 + 16 + 4;

    // ---------- 填充 DLL_HACK_INFO ----------
    // 这个结构体记录了 reloadDll() 运行时需要修改的字节位置和节信息。
    // 用于：重定位基址、更新时间戳、重写调试信息路径。
    memset(&hck, 0, sizeof(hck));
    hck.SubSectionParent[0] = -1;
    hck.SubSectionParent[1] = -1;
    hck.SubSectionParent[2] = -1;
    hck.SubSectionParent[3] = 1;

    hck.SectionInfos[0].HeaderPos = SECTION_HEADERS_OFFSET;
    hck.SectionInfos[0].VirtualAddress = 0x1000;
    hck.SectionInfos[0].Size = textRawSize;
    hck.SectionInfos[0].FilePos = textFileOff;

    hck.SectionInfos[1].HeaderPos = SECTION_HEADERS_OFFSET + 40;
    hck.SectionInfos[1].VirtualAddress = rdataVA;
    hck.SectionInfos[1].Size = rdataRawSize;
    hck.SectionInfos[1].FilePos = rdataFileOff;

    hck.SectionInfos[2].HeaderPos = SECTION_HEADERS_OFFSET + 80;
    hck.SectionInfos[2].VirtualAddress = pdataVA;
    hck.SectionInfos[2].Size = pdataRawSize;
    hck.SectionInfos[2].FilePos = pdataFileOff;

    hck.SectionInfos[3].HeaderPos = 0;
    hck.SectionInfos[3].VirtualAddress = 0;
    hck.SectionInfos[3].Size = 0;
    hck.SectionInfos[3].FilePos = 0;

    hck.TimeStampPos = COFF_TIMESTAMP;
    hck.PdbFileNamePos = -1;
    hck.PdbGuidPos = -1;

    return buffer;
}

// 生成 PDB 模板（MSF 7.00 格式）。
// 这是一个最小的 PDB 文件，包含标准 MSF header、block directory 和基本流结构。
// 内容大多为空（数据块清零），只有 RSDS 记录占位符和路径字符串会被保留。
// 运行时由 reloadDll() 填充真实的 GUID 和 PDB 路径。
uint8_t* generatePDBTemplate(uint32_t& pdbSize, uint32_t& pdbPathOffset) {
    pdbSize = 86016; // 固定 84KB PDB
    uint8_t* buffer = (uint8_t*)calloc(pdbSize, 1);
    if (!buffer) return nullptr;

    // MSF signature
    memcpy(buffer, "Microsoft C/C++ MSF 7.00\r\n", 22);
    buffer[22] = 0x1A;
    buffer[23] = 'D';
    buffer[24] = 'S';

    // MSF header fields
    *(uint32_t*)(buffer + 32) = PDB_BLOCK_SIZE; // block size = 4096
    *(uint32_t*)(buffer + 36) = 1;             // free block map page
    *(uint32_t*)(buffer + 40) = 21;            // num directory bytes
    *(uint32_t*)(buffer + 44) = 112;           // root stream cell size

    // Block directory: 4 entries pointing to 4 pages of stream data
    // Entry 0: page 1 (stream data at 0x1000)
    *(uint32_t*)(buffer + 0x80) = 1;
    *(uint32_t*)(buffer + 0x84) = 0;
    *(uint32_t*)(buffer + 0x88) = 0x13; // stream #19 = name stream
    *(uint32_t*)(buffer + 0x8C) = 0x15; // stream #21 = PDB stream

    // Stream directory: 分配 4 个 4KB 数据页
    uint32_t dataOffset = 0x1000;
    // Stream #0: TPI (type info) — 空
    *(uint32_t*)(buffer + 0x90) = dataOffset;
    *(uint32_t*)(buffer + 0x94) = 0x1000;
    // Stream #1: IPI (type info) — 空
    *(uint32_t*)(buffer + 0xA0) = dataOffset + 0x1000;
    *(uint32_t*)(buffer + 0xA4) = 0x1000;
    // Stream #2: PDB stream — 空
    *(uint32_t*)(buffer + 0xB0) = dataOffset + 0x2000;
    *(uint32_t*)(buffer + 0xB4) = 0x1000;

    // Stream #3: Name/PDB stream
    uint32_t nameStreamOffset = dataOffset + 0x3000;
    *(uint32_t*)(buffer + 0xC0) = nameStreamOffset;
    *(uint32_t*)(buffer + 0xC4) = 0x1000;

    // Stream #4: empty
    *(uint32_t*)(buffer + 0xD0) = dataOffset + 0x4000;
    *(uint32_t*)(buffer + 0xD4) = 0x1000;

    // Root stream: 指向 stream #3 (name stream)
    uint32_t rootOffset = dataOffset + 0x5000;
    *(uint32_t*)(buffer + 0xE0) = rootOffset;
    *(uint32_t*)(buffer + 0xE4) = 0x1000;

    // Page map: 64 个条目，指向所有 4KB 数据页
    uint32_t pageMapOffset = dataOffset + 0x6000;
    *(uint32_t*)(buffer + 0xF0) = pageMapOffset;
    *(uint32_t*)(buffer + 0xF4) = 0x1000;

    for (uint32_t i = 0; i < 64; i++) {
        *(uint32_t*)(buffer + pageMapOffset + i * 4) = i + 1;
    }

    // Root stream content
    *(uint32_t*)(buffer + rootOffset) = 1;     // num name stream refs
    *(uint32_t*)(buffer + rootOffset + 4) = 1; // reserved

    uint32_t nameListOffset = nameStreamOffset + 0x100;
    *(uint32_t*)(buffer + rootOffset + 8) = nameListOffset; // name list cell

    *(uint32_t*)(buffer + nameListOffset) = 0;
    *(uint32_t*)(buffer + nameListOffset + 4) = 0;
    *(uint32_t*)(buffer + nameListOffset + 8) = 0;

    // 占位符路径：运行时会被 reloadDll() 替换为真实 PDB 路径
    const char* pdbPlaceholderPath = "D:\\C++\\LLVM\\llvm-project\\build\\Debug\\bin\\";
    uint32_t pathLen = (uint32_t)strlen(pdbPlaceholderPath) + 1;
    memcpy(buffer + nameListOffset + 12, pdbPlaceholderPath, pathLen);
    pdbPathOffset = nameListOffset + 12;

    // 清零所有数据页
    for (uint32_t i = 0; i < 9; i++) {
        memset(buffer + dataOffset + i * 0x1000, 0, 0x1000);
    }

    return buffer;
}

// 一次性生成 DLL 和 PDB 两个模板的便捷包装函数。
DLLTemplateResult generateAllTemplates(uint32_t requestedTextSize) {
    DLLTemplateResult result = {nullptr, 0, nullptr, 0, {}};

    uint32_t numFunctions, firstFuncOffset;
    computeFuncCountAndOffset(requestedTextSize, numFunctions, firstFuncOffset);

    uint32_t dllSize, rdataFileOff, rsdsFileOffset, pdbPathFileOffset;
    result.dllBuffer = generateDLLTemplateBody(requestedTextSize, dllSize, rdataFileOff,
                                               rsdsFileOffset, pdbPathFileOffset, numFunctions,
                                               firstFuncOffset, result.hck);
    if (!result.dllBuffer) return result;
    result.dllSize = dllSize;

    result.pdbBuffer = generatePDBTemplate(result.pdbSize, pdbPathFileOffset);
    if (!result.pdbBuffer) {
        free(result.dllBuffer);
        result.dllBuffer = nullptr;
        return result;
    }

    return result;
}

// 释放 DLLTemplateResult 中的两个缓冲区。
void freeTemplateResult(DLLTemplateResult& result) {
    if (result.dllBuffer) { free(result.dllBuffer); result.dllBuffer = nullptr; }
    if (result.pdbBuffer) { free(result.pdbBuffer); result.pdbBuffer = nullptr; }
}

// 将 DLL 字节数组和 DLL_HACK_INFO 写入 .cpp 文件（可编译嵌入）。
// 输出两个数组：JITPDB_DLL (DLL 字节) 和 JITPDB_HCK (HACK_INFO 字节)。
void emitEmbeddedDLL_CPP(const char* outputPath, const uint8_t* dllBuffer, uint32_t dllSize,
                        const DLL_HACK_INFO& hck) {
    FILE* cppFile = fopen(outputPath, "w");
    if (!cppFile) return;

    fprintf(cppFile, "#pragma warning(push, 0)\n");
    fprintf(cppFile, "char JITPDB_DLL[] = {\n");
    for (uint32_t i = 0; i < dllSize; i++) {
        if (i % 20 == 0) fprintf(cppFile, "  ");
        fprintf(cppFile, "0x%02X", dllBuffer[i]);
        if (i < dllSize - 1) fprintf(cppFile, ",");
        if ((i + 1) % 20 == 0) fprintf(cppFile, "\n");
    }
    if (dllSize % 20 != 0) fprintf(cppFile, "\n");
    fprintf(cppFile, "};\n");
    fprintf(cppFile, "unsigned long long JITPDB_DLL_SIZE = sizeof(JITPDB_DLL);\n");
    fprintf(cppFile, "#pragma warning(pop)\n");

    fprintf(cppFile, "#pragma warning(push, 0)\n");
    fprintf(cppFile, "char JITPDB_HCK[] = {\n");
    const uint8_t* hckBytes = (const uint8_t*)&hck;
    for (size_t i = 0; i < sizeof(DLL_HACK_INFO); i++) {
        if (i % 20 == 0) fprintf(cppFile, "  ");
        fprintf(cppFile, "0x%02X", hckBytes[i]);
        if (i < sizeof(DLL_HACK_INFO) - 1) fprintf(cppFile, ",");
        if ((i + 1) % 20 == 0) fprintf(cppFile, "\n");
    }
    if (sizeof(DLL_HACK_INFO) % 20 != 0) fprintf(cppFile, "\n");
    fprintf(cppFile, "};\n");
    fprintf(cppFile, "unsigned long long JITPDB_HCK_SIZE = sizeof(JITPDB_HCK);\n");
    fprintf(cppFile, "#pragma warning(pop)\n");

    fclose(cppFile);
}

// 将 PDB 字节数组写入 .cpp 文件（可编译嵌入）。
// 输出数组：JITPDB_PDB (PDB 字节)。
void emitEmbeddedPDB_CPP(const char* outputPath, const uint8_t* pdbBuffer, uint32_t pdbSize) {
    FILE* cppFile = fopen(outputPath, "w");
    if (!cppFile) return;

    fprintf(cppFile, "#pragma warning(push, 0)\n");
    fprintf(cppFile, "char JITPDB_PDB[] = {\n");
    for (uint32_t i = 0; i < pdbSize; i++) {
        if (i % 20 == 0) fprintf(cppFile, "  ");
        fprintf(cppFile, "0x%02X", pdbBuffer[i]);
        if (i < pdbSize - 1) fprintf(cppFile, ",");
        if ((i + 1) % 20 == 0) fprintf(cppFile, "\n");
    }
    if (pdbSize % 20 != 0) fprintf(cppFile, "\n");
    fprintf(cppFile, "};\n");
    fprintf(cppFile, "unsigned long long JITPDB_PDB_SIZE = sizeof(JITPDB_PDB);\n");
    fprintf(cppFile, "#pragma warning(pop)\n");

    fclose(cppFile);
}

// 将 DLL/PDB/HACK 文件和 C++ 嵌入文件全部写入 outputDir。
void emitTemplateFiles(const char* outputDir, const uint8_t* dllBuffer, uint32_t dllSize,
                       const uint8_t* pdbBuffer, uint32_t pdbSize, const DLL_HACK_INFO& hck) {
    CreateDirectoryA(outputDir, NULL);

    char path[MAX_PATH];

    snprintf(path, MAX_PATH, "%s/jitmem.dll", outputDir);
    FILE* f = fopen(path, "wb");
    if (f) { fwrite(dllBuffer, 1, dllSize, f); fclose(f); }

    snprintf(path, MAX_PATH, "%s/jitmem.pdb", outputDir);
    f = fopen(path, "wb");
    if (f) { fwrite(pdbBuffer, 1, pdbSize, f); fclose(f); }

    snprintf(path, MAX_PATH, "%s/jitmem.hck", outputDir);
    f = fopen(path, "wb");
    if (f) { fwrite(&hck, sizeof(DLL_HACK_INFO), 1, f); fclose(f); }

    char dllcpp[MAX_PATH], pdbcpp[MAX_PATH];
    snprintf(dllcpp, MAX_PATH, "%s/EMBEDDED_DLL.cpp", outputDir);
    snprintf(pdbcpp, MAX_PATH, "%s/EMBEDDED_PDB.cpp", outputDir);
    emitEmbeddedDLL_CPP(dllcpp, dllBuffer, dllSize, hck);
    emitEmbeddedPDB_CPP(pdbcpp, pdbBuffer, pdbSize);
}

int main(int argc, char* argv[]) {
    bool genFilesMode = false;
    int sizeArgIndex = 1;

    if (argc > 1 && strcmp(argv[1], "--gen-files") == 0) {
        genFilesMode = true;
        sizeArgIndex = 2;
    }

    if (argc < sizeArgIndex + 1) {
        printf("Usage: %s [--gen-files] <text_size> [output_dir]\n", argv[0]);
        printf("  --gen-files: Generate .dll/.pdb/.hck files and .cpp embed files\n");
        printf("  Default:    Generate EMBEDDED_DLL.cpp and EMBEDDED_PDB.cpp\n");
        return 1;
    }

    uint32_t requestedTextSize = (uint32_t)atoi(argv[sizeArgIndex]);
    const char* outputDir = (argc >= sizeArgIndex + 2) ? argv[sizeArgIndex + 1] : ".";

    DLLTemplateResult result = generateAllTemplates(requestedTextSize);
    if (!result.dllBuffer || !result.pdbBuffer) {
        printf("Failed to generate templates\n");
        return 1;
    }

    uint32_t numFunctions, firstFuncOffset;
    computeFuncCountAndOffset(requestedTextSize, numFunctions, firstFuncOffset);
    uint32_t textVSize = firstFuncOffset + numFunctions * FUNCTION_ALIGN;
    uint32_t textRawSize = Align(textVSize, FILE_ALIGN);
    uint32_t rdataVSize = numFunctions * 8;
    uint32_t rdataRawSize = Align(rdataVSize, FILE_ALIGN);
    uint32_t pdataVSize = numFunctions * sizeof(JIT_RUNTIME_FUNCTION);

    uint32_t rdataVA = Align(0x1000 + textVSize, SECTION_ALIGN);
    uint32_t pdataVA = Align(rdataVA + rdataVSize, SECTION_ALIGN);

    printf("Generating DLL template:\n");
    printf("  Requested text size: %u bytes\n", requestedTextSize);
    printf("  Number of functions: %u\n", numFunctions);
    printf("  .text: VAddr=0x1000, VSize=0x%06X, RawSize=0x%06X\n", textVSize, textRawSize);
    printf("  .rdata: VAddr=0x%04X, VSize=0x%06X, RawSize=0x%06X\n", rdataVA, rdataVSize, rdataRawSize);
    printf("  .pdata: VAddr=0x%04X, VSize=0x%06X\n", pdataVA, pdataVSize);
    printf("  Total DLL size: %u bytes (0x%X)\n", result.dllSize, result.dllSize);

    if (genFilesMode) {
        emitTemplateFiles(outputDir, result.dllBuffer, result.dllSize,
                         result.pdbBuffer, result.pdbSize, result.hck);
        printf("Generated files in: %s/\n", outputDir);
    } else {
        char dllcpp[MAX_PATH], pdbcpp[MAX_PATH];
        snprintf(dllcpp, MAX_PATH, "%s/EMBEDDED_DLL.cpp", outputDir);
        snprintf(pdbcpp, MAX_PATH, "%s/EMBEDDED_PDB.cpp", outputDir);
        emitEmbeddedDLL_CPP(dllcpp, result.dllBuffer, result.dllSize, result.hck);
        emitEmbeddedPDB_CPP(pdbcpp, result.pdbBuffer, result.pdbSize);
        printf("Generated: %s\n", dllcpp);
        printf("Generated: %s\n", pdbcpp);
    }

    freeTemplateResult(result);
    printf("\nDone!\n");
    return 0;
}
