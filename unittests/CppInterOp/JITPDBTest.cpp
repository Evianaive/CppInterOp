#include "CppInterOp/CppInterOp.h"

#include "gtest/gtest.h"

#ifdef _WIN32
#include "JITPDBMemoryManager.h"

// Test helper class to access protected members of JITPDBMemoryManager
class JITPDBMemoryManagerTestAccess : public llvm::JITPDBMemoryManager {
public:
  JITPDBMemoryManagerTestAccess(const std::string &pdbPath)
      : llvm::JITPDBMemoryManager(pdbPath) {}

  // Expose protected methods for testing
  using llvm::JITPDBMemoryManager::allocateCodeSection;
  using llvm::JITPDBMemoryManager::allocateDataSection;
  using llvm::JITPDBMemoryManager::reserveAllocationSpace;
};

#endif

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"

#include <cstdio>
#include <string>

#ifdef _WIN32

// Helper function to get a temporary PDB path
static std::string getTempPdbPath() {
  llvm::SmallString<128> tempDir;
  llvm::sys::fs::createUniqueDirectory("jitpdb_test", tempDir);
  llvm::sys::path::append(tempDir, "test.pdb");
  return std::string(tempDir.str());
}

// Helper function to clean up test files
static void cleanupTestFiles(const std::string &pdbPath) {
  std::string dllPath = pdbPath.substr(0, pdbPath.find_last_of('.')) + ".dll";
  std::remove(pdbPath.c_str());
  std::remove(dllPath.c_str());
  std::string dir = pdbPath.substr(0, pdbPath.find_last_of("/\\"));
  llvm::sys::fs::remove_directories(dir);
}

// ============================================================================
// Unit Tests for JITPDBMemoryManager (no interpreter needed)
// ============================================================================

TEST(JITPDBTest, BasicMemoryAllocation) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    // Allocate code section - triggers initDll with default size
    uint8_t *code = mgr.allocateCodeSection(1024, 16, 0, ".text");
    EXPECT_NE(code, nullptr);
    EXPECT_EQ(mgr.getStatus(),
              llvm::JITPDBMemoryManager::Status::Allocating);

    // Allocate read-only data section
    uint8_t *rodata = mgr.allocateDataSection(512, 8, 1, ".rdata", true);
    EXPECT_NE(rodata, nullptr);

    // Allocate read-write data section
    uint8_t *data = mgr.allocateDataSection(256, 8, 2, ".data", false);
    EXPECT_NE(data, nullptr);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, ReserveAllocationSpaceTracking) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    // Initially all sizes should be 0
    EXPECT_EQ(mgr.getReservedCodeSize(), 0u);
    EXPECT_EQ(mgr.getReservedRODataSize(), 0u);
    EXPECT_EQ(mgr.getReservedRWDataSize(), 0u);
    EXPECT_FALSE(mgr.needsResize());

    // reserveAllocationSpace triggers initDll and tracks sizes
    mgr.reserveAllocationSpace(1024, llvm::Align(16), 512, llvm::Align(8),
                               256, llvm::Align(8));

    // Verify tracking
    EXPECT_EQ(mgr.getReservedCodeSize(), 1024u);
    EXPECT_EQ(mgr.getReservedRODataSize(), 512u);
    EXPECT_EQ(mgr.getReservedRWDataSize(), 256u);
    EXPECT_EQ(mgr.getReservedTotalSize(), 1792u);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, ReserveAllocationAlignmentRounding) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    // Non-aligned sizes should be rounded up
    mgr.reserveAllocationSpace(1000, llvm::Align(16), 500, llvm::Align(16),
                               300, llvm::Align(16));

    // 1000 rounded up to next multiple of 16 = 1008
    EXPECT_EQ(mgr.getReservedCodeSize(), 1008u);
    // 500 rounded up to next multiple of 16 = 512
    EXPECT_EQ(mgr.getReservedRODataSize(), 512u);
    // 300 rounded up to next multiple of 16 = 304
    EXPECT_EQ(mgr.getReservedRWDataSize(), 304u);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, ResizeDetection) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    // The template generator always produces a .text section larger than the
    // total requested size, so NeedsResize should not trigger even for large
    // but single-section-heavy allocations (the split is now dynamic).
    mgr.reserveAllocationSpace(100 * 1024 * 1024, llvm::Align(16), // 100MB
                               0, llvm::Align(1), 0, llvm::Align(1));

    EXPECT_FALSE(mgr.needsResize());
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, SmallAllocationNoResize) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    // Small allocation that fits in the generated DLL template
    mgr.reserveAllocationSpace(256, llvm::Align(8), 128, llvm::Align(8), 64,
                               llvm::Align(8));

    EXPECT_FALSE(mgr.needsResize());
    EXPECT_EQ(mgr.getStatus(),
              llvm::JITPDBMemoryManager::Status::Allocating);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, GUIDGeneration) {
  std::string pdbPath1 = getTempPdbPath();
  std::string pdbPath2 = getTempPdbPath();

  {
    llvm::JITPDBMemoryManager mgr1(pdbPath1);
    llvm::JITPDBMemoryManager mgr2(pdbPath2);

    // Each manager should have a unique GUID
    const auto &guid1 = mgr1.getGuid();
    const auto &guid2 = mgr2.getGuid();

    // GUIDs should be different (extremely unlikely to collide)
    bool guidsEqual = (memcmp(guid1.Guid, guid2.Guid, 16) == 0);
    EXPECT_FALSE(guidsEqual);
  }

  cleanupTestFiles(pdbPath1);
  cleanupTestFiles(pdbPath2);
}

TEST(JITPDBTest, GUIDNonZero) {
  std::string pdbPath = getTempPdbPath();
  {
    llvm::JITPDBMemoryManager mgr(pdbPath);
    const auto &guid = mgr.getGuid();

    // GUID should not be all zeros
    bool allZero = true;
    for (int i = 0; i < 16; i++) {
      if (guid.Guid[i] != 0) {
        allZero = false;
        break;
      }
    }
    EXPECT_FALSE(allZero);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, PathSetup) {
  std::string pdbPath = getTempPdbPath();
  {
    llvm::JITPDBMemoryManager mgr(pdbPath);

    // PDB path should be set correctly
    EXPECT_EQ(mgr.getPdbPath(), pdbPath);

    // DLL path should have .dll extension instead of .pdb
    std::string expectedDll =
        pdbPath.substr(0, pdbPath.find_last_of('.')) + ".dll";
    EXPECT_EQ(mgr.getDllPath(), expectedDll);

    // Output path should be the directory containing the PDB
    std::string expectedOutput =
        pdbPath.substr(0, pdbPath.find_last_of("/\\"));
    EXPECT_EQ(mgr.getOutputPath(), expectedOutput);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, InitialStatusIsAllocating) {
  std::string pdbPath = getTempPdbPath();
  {
    llvm::JITPDBMemoryManager mgr(pdbPath);
    EXPECT_EQ(mgr.getStatus(),
              llvm::JITPDBMemoryManager::Status::Allocating);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, MultipleAllocationsSequential) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    // Reserve space first
    mgr.reserveAllocationSpace(4096, llvm::Align(16), 2048, llvm::Align(8),
                               1024, llvm::Align(8));

    // Multiple code allocations should return different addresses
    uint8_t *code1 = mgr.allocateCodeSection(256, 16, 0, ".text");
    uint8_t *code2 = mgr.allocateCodeSection(256, 16, 1, ".text$mn");
    ASSERT_NE(code1, nullptr);
    ASSERT_NE(code2, nullptr);
    EXPECT_NE(code1, code2);
    // code2 should come after code1
    EXPECT_GT(code2, code1);

    // Multiple data allocations
    uint8_t *ro1 = mgr.allocateDataSection(128, 8, 2, ".rdata", true);
    uint8_t *ro2 = mgr.allocateDataSection(128, 8, 3, ".rdata$r", true);
    ASSERT_NE(ro1, nullptr);
    ASSERT_NE(ro2, nullptr);
    EXPECT_NE(ro1, ro2);
    EXPECT_GT(ro2, ro1);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, CodeAndDataSectionsDoNotOverlap) {
  std::string pdbPath = getTempPdbPath();
  {
    JITPDBMemoryManagerTestAccess mgr(pdbPath);

    mgr.reserveAllocationSpace(4096, llvm::Align(16), 2048, llvm::Align(8),
                               1024, llvm::Align(8));

    uint8_t *code = mgr.allocateCodeSection(1024, 16, 0, ".text");
    uint8_t *rodata = mgr.allocateDataSection(512, 8, 1, ".rdata", true);
    uint8_t *rwdata = mgr.allocateDataSection(256, 8, 2, ".data", false);

    ASSERT_NE(code, nullptr);
    ASSERT_NE(rodata, nullptr);
    ASSERT_NE(rwdata, nullptr);

    // Code section should not overlap with data sections
    // In the layout: code(50%) | rodata(25%) | rwdata(25%)
    EXPECT_NE(code, rodata);
    EXPECT_NE(code, rwdata);
    EXPECT_NE(rodata, rwdata);

    // rodata should come after code region, rwdata after rodata
    EXPECT_GT(rodata, code);
    EXPECT_GT(rwdata, rodata);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, SelectDllTemplateSmall) {
  // Test the static template selection function
  std::string result = llvm::JITPDBMemoryManager::selectDllTemplate(
      512, "C:\\templates");
  // 512 bytes should select "1KB" template
  EXPECT_NE(result.find("1KB"), std::string::npos);
}

TEST(JITPDBTest, SelectDllTemplateLarge) {
  std::string result = llvm::JITPDBMemoryManager::selectDllTemplate(
      5 * 1024 * 1024, "C:\\templates");
  // 5MB should select "8MB" template
  EXPECT_NE(result.find("8MB"), std::string::npos);
}

TEST(JITPDBTest, SelectDllTemplateEmptyRoot) {
  // Empty root should return empty string
  std::string result =
      llvm::JITPDBMemoryManager::selectDllTemplate(1024, "");
  EXPECT_TRUE(result.empty());
}

TEST(JITPDBTest, VerboseFlag) {
  std::string pdbPath = getTempPdbPath();
  {
    llvm::JITPDBMemoryManager mgr(pdbPath);
    // setVerbose should return reference for chaining
    auto &ref = mgr.setVerbose(true);
    EXPECT_EQ(&ref, &mgr);
  }
  cleanupTestFiles(pdbPath);
}

TEST(JITPDBTest, DontEmitPDBFlag) {
  std::string pdbPath = getTempPdbPath();
  {
    llvm::JITPDBMemoryManager mgr(pdbPath);
    // setDontEmitPDBFile should return reference for chaining
    auto &ref = mgr.setDontEmitPDBFile(true);
    EXPECT_EQ(&ref, &mgr);
  }
  cleanupTestFiles(pdbPath);
}

// ============================================================================
// Integration Tests using CppInterpWrapper (interpreter + JITPDB)
// ============================================================================

TEST(JITPDBTest, InterpreterWithJITPDB) {
  Cpp::CppInterpWrapper wrapper;
  const char *args[] = {"-g", "-gcodeview", "-O0"};
  ASSERT_TRUE(wrapper.CreateInterpreter(args, 3));
  wrapper.EnableDebug(true);

  const char *code = R"(
    int testFunc(int x) {
      return x * 2;
    }
  )";

  EXPECT_EQ(wrapper.Process(code), 0);

  intptr_t result = wrapper.Evaluate("testFunc(5)");
  EXPECT_EQ(result, 10);

  wrapper.DeleteInterpreter();
}

TEST(JITPDBTest, DebugInfoCompilation) {
  Cpp::CppInterpWrapper wrapper;
  const char *args[] = {"-g", "-gcodeview", "-O0"};
  ASSERT_TRUE(wrapper.CreateInterpreter(args, 3));
  wrapper.EnableDebug(true);

  const char *code = R"(
    int add(int a, int b) {
      return a + b;
    }
  )";

  EXPECT_EQ(wrapper.Process(code), 0);

  intptr_t result = wrapper.Evaluate("add(10, 20)");
  EXPECT_EQ(result, 30);

  wrapper.DeleteInterpreter();
}

TEST(JITPDBTest, MultipleCompilations) {
  Cpp::CppInterpWrapper wrapper;
  const char *args[] = {"-g", "-gcodeview", "-O0"};
  ASSERT_TRUE(wrapper.CreateInterpreter(args, 3));
  wrapper.EnableDebug(true);

  // Multiple Process calls generate separate object files,
  // each going through the JITPDB pipeline
  EXPECT_EQ(wrapper.Process("int func1() { return 1; }"), 0);
  EXPECT_EQ(wrapper.Process("int func2() { return 2; }"), 0);
  EXPECT_EQ(wrapper.Process("int func3() { return 3; }"), 0);

  EXPECT_EQ(wrapper.Evaluate("func1()"), 1);
  EXPECT_EQ(wrapper.Evaluate("func2()"), 2);
  EXPECT_EQ(wrapper.Evaluate("func3()"), 3);

  wrapper.DeleteInterpreter();
}

TEST(JITPDBTest, StaticVariableInFunction) {
  Cpp::CppInterpWrapper wrapper;
  const char *args[] = {"-g", "-gcodeview", "-O0"};
  ASSERT_TRUE(wrapper.CreateInterpreter(args, 3));
  wrapper.EnableDebug(true);

  const char *code = R"(
    int counter() {
      static int count = 0;
      return ++count;
    }
  )";

  EXPECT_EQ(wrapper.Process(code), 0);
  EXPECT_EQ(wrapper.Evaluate("counter()"), 1);
  EXPECT_EQ(wrapper.Evaluate("counter()"), 2);
  EXPECT_EQ(wrapper.Evaluate("counter()"), 3);

  wrapper.DeleteInterpreter();
}

TEST(JITPDBTest, FibonacciRecursion) {
  Cpp::CppInterpWrapper wrapper;
  const char *args[] = {"-g", "-gcodeview", "-O0"};
  ASSERT_TRUE(wrapper.CreateInterpreter(args, 3));
  wrapper.EnableDebug(true);

  const char *code = R"(
    int fibonacci(int n) {
      if (n <= 1) return n;
      return fibonacci(n - 1) + fibonacci(n - 2);
    }
  )";

  EXPECT_EQ(wrapper.Process(code), 0);
  EXPECT_EQ(wrapper.Evaluate("fibonacci(10)"), 55);

  wrapper.DeleteInterpreter();
}

TEST(JITPDBTest, StructWithMethods) {
  Cpp::CppInterpWrapper wrapper;
  const char *args[] = {"-g", "-gcodeview", "-O0"};
  ASSERT_TRUE(wrapper.CreateInterpreter(args, 3));
  wrapper.EnableDebug(true);

  const char *code = R"(
    struct Point {
      int x, y;
      int sum() { return x + y; }
    };
  )";

  EXPECT_EQ(wrapper.Process(code), 0);
  EXPECT_EQ(wrapper.Evaluate("Point{3, 4}.sum()"), 7);

  wrapper.DeleteInterpreter();
}

#else // Non-Windows platforms

TEST(JITPDBTest, NotSupportedOnThisPlatform) {
  GTEST_SKIP() << "JITPDB is only supported on Windows with MSVC";
}

#endif // _WIN32

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
