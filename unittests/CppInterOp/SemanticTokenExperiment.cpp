#include "CppInterOp/CppInterOp.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using CppWrapper = Cpp::CppInterpWrapper;

struct ActiveRegion {
  unsigned StartLine = 1U;
  unsigned EndLine = 0U;
  bool Enabled = false;
};

struct ExperimentCase {
  std::string Name;
  std::string SourceCode;
  std::string VirtualFileName;
  std::string DeclareCode;
  ActiveRegion Active;
  std::vector<std::string> IncludePaths;
};

struct TokenRunResult {
  size_t TotalTokenCount = 0U;
  size_t ActiveTokenCount = 0U;
};

std::string getEnvOrDefault(const char* Name, const char* Fallback = "") {
  const char* Value = std::getenv(Name);
  if (!Value)
    return Fallback;
  return Value;
}

bool getEnvFlag(const char* Name, bool Fallback = false) {
  const std::string Value = getEnvOrDefault(Name);
  if (Value.empty())
    return Fallback;

  if (Value == "1" || Value == "true" || Value == "TRUE" || Value == "on" ||
      Value == "ON")
    return true;
  if (Value == "0" || Value == "false" || Value == "FALSE" || Value == "off" ||
      Value == "OFF")
    return false;
  return Fallback;
}

std::vector<std::string> splitArgs(const std::string& Value,
                                   char Separator = '|') {
  std::vector<std::string> Parts;
  if (Value.empty())
    return Parts;

  std::stringstream Stream(Value);
  std::string Item;
  while (std::getline(Stream, Item, Separator)) {
    if (!Item.empty())
      Parts.push_back(Item);
  }
  return Parts;
}

std::vector<std::string> tokenizeCommandLine(const std::string& Line) {
  std::vector<std::string> Tokens;
  std::string Current;
  bool InQuotes = false;

  for (char Ch : Line) {
    if (Ch == '"') {
      InQuotes = !InQuotes;
      continue;
    }

    if (!InQuotes && (Ch == ' ' || Ch == '\t')) {
      if (!Current.empty()) {
        Tokens.push_back(Current);
        Current.clear();
      }
      continue;
    }

    Current.push_back(Ch);
  }

  if (!Current.empty())
    Tokens.push_back(Current);
  return Tokens;
}

bool loadTextFile(const std::string& Path, std::string& OutText) {
  if (Path.empty())
    return false;

  std::ifstream Input(Path, std::ios::binary);
  if (!Input)
    return false;

  std::ostringstream Buffer;
  Buffer << Input.rdbuf();
  OutText = Buffer.str();
  return true;
}

std::string getTextEnvOrFile(const char* ValueEnv, const char* FileEnv,
                             const char* Fallback = "") {
  std::string Text;
  if (loadTextFile(getEnvOrDefault(FileEnv), Text))
    return Text;
  return getEnvOrDefault(ValueEnv, Fallback);
}

bool ensureDirectory(const std::filesystem::path& Directory) {
  std::error_code Error;
  if (Directory.empty())
    return false;
  if (std::filesystem::exists(Directory, Error))
    return true;
  return std::filesystem::create_directories(Directory, Error);
}

bool writeTextFile(const std::filesystem::path& Path, const std::string& Text) {
  std::error_code Error;
  const std::filesystem::path Parent = Path.parent_path();
  if (!Parent.empty() && !ensureDirectory(Parent))
    return false;

  std::ofstream Output(Path, std::ios::binary);
  if (!Output)
    return false;
  Output << Text;
  return Output.good();
}

void appendArgsFromFile(const std::string& Path,
                        std::vector<std::string>& Args) {
  if (Path.empty())
    return;

  std::ifstream Input(Path);
  if (!Input) {
    std::cerr << "[SemanticTokenExperiment] Failed to open arg file: " << Path
              << std::endl;
    return;
  }

  std::vector<std::string> FileArgs;
  std::string Line;
  while (std::getline(Input, Line)) {
    if (!Line.empty() && Line.back() == '\r')
      Line.pop_back();
    if (Line.empty())
      continue;
    const std::vector<std::string> LineTokens = tokenizeCommandLine(Line);
    for (const std::string& Token : LineTokens)
      FileArgs.push_back(Token);
  }

  for (size_t Index = 0; Index < FileArgs.size(); ++Index) {
    const std::string& Arg = FileArgs[Index];

    if (Index == 0 && Arg.size() >= 9 &&
        Arg.substr(Arg.size() - 9) == "clang.exe") {
      continue;
    }

    if (Arg == "-x") {
      ++Index;
      continue;
    }

    if (Arg == "-x c++-header" || Arg == "c++-header" || Arg == "-v")
      continue;

    if (Arg == "-o") {
      ++Index;
      continue;
    }

    const bool IsTrailingSourceInput =
        Index + 1 == FileArgs.size() &&
        (Arg.size() >= 2 && Arg[1] == ':' ||
         (!Arg.empty() && (Arg[0] == '/' || Arg[0] == '.')));
    if (IsTrailingSourceInput)
      continue;

    Args.push_back(Arg);
  }
}

std::string normalizeNewlines(std::string Text) {
  std::string Result;
  Result.reserve(Text.size());

  for (size_t Index = 0; Index < Text.size(); ++Index) {
    if (Text[Index] == '\r') {
      if (Index + 1 < Text.size() && Text[Index + 1] == '\n')
        continue;
      Result.push_back('\n');
      continue;
    }
    Result.push_back(Text[Index]);
  }

  return Result;
}

unsigned nextAppendLine(const std::string& Text) {
  if (Text.empty())
    return 1U;

  unsigned LineCount = 1U;
  for (char Ch : Text) {
    if (Ch == '\n')
      ++LineCount;
  }
  return LineCount;
}

void ensureTrailingNewline(std::string& Text) {
  if (!Text.empty() && Text.back() != '\n')
    Text.push_back('\n');
}

unsigned countLines(const std::string& Text) {
  if (Text.empty())
    return 0U;

  unsigned LineCount = 1U;
  for (char Ch : Text) {
    if (Ch == '\n')
      ++LineCount;
  }
  return LineCount;
}

void appendCodeBlock(std::ostringstream& Out, const std::string& Code) {
  std::string Normalized = normalizeNewlines(Code);
  ensureTrailingNewline(Normalized);
  Out << Normalized;
}

void printToken(const CppWrapper::SemanticTokenInfo& Token,
                unsigned RemappedLine = 0U) {
  std::cerr << "token line=" << Token.line << " column=" << Token.column;
  if (RemappedLine != 0U)
    std::cerr << " remapped_line=" << RemappedLine;
  std::cerr << " length=" << Token.length << " kind="
            << static_cast<int>(Token.kind) << " spelling="
            << (Token.spelling ? Token.spelling : "<null>") << std::endl;
}

bool isTokenInActiveRegion(const CppWrapper::SemanticTokenInfo& Token,
                           const ActiveRegion& Region) {
  if (!Region.Enabled)
    return true;
  return Token.line >= Region.StartLine && Token.line <= Region.EndLine;
}

ExperimentCase makeDraftOnlyCase(const std::string& VirtualFile,
                                 const std::string& DraftCode) {
  ExperimentCase Case;
  Case.Name = "draft-only";
  Case.VirtualFileName = VirtualFile;
  Case.SourceCode = normalizeNewlines(DraftCode);
  ensureTrailingNewline(Case.SourceCode);
  return Case;
}

ExperimentCase makeDeclareParentCase(const std::string& VirtualFile,
                                     const std::string& ParentCode,
                                     const std::string& DraftCode) {
  ExperimentCase Case = makeDraftOnlyCase(VirtualFile, DraftCode);
  Case.Name = "declare-parent";
  Case.DeclareCode = normalizeNewlines(ParentCode);
  ensureTrailingNewline(Case.DeclareCode);
  return Case;
}

ExperimentCase makeCombinedPrefixCase(const std::string& VirtualFile,
                                      const std::string& ParentCode,
                                      const std::string& DraftCode) {
  ExperimentCase Case;
  Case.Name = "combined-prefix-tu";
  Case.VirtualFileName = VirtualFile;

  std::ostringstream Buffer;
  Buffer << "// combined prefix translation unit\n";
  appendCodeBlock(Buffer, ParentCode);
  Buffer << "\n// active draft begins here\n";

  const unsigned ActiveStartLine = nextAppendLine(Buffer.str());
  appendCodeBlock(Buffer, DraftCode);

  Case.SourceCode = Buffer.str();
  const unsigned DraftLineCount = countLines(normalizeNewlines(DraftCode));
  Case.Active = {ActiveStartLine, ActiveStartLine + DraftLineCount - 1U, true};
  return Case;
}

ExperimentCase makeNotebookShapeCase(const std::string& VirtualFile,
                                     const std::string& ParentCode,
                                     const std::string& DraftCode,
                                     bool DeclareParentAlso) {
  ExperimentCase Case;
  Case.Name = DeclareParentAlso ? "notebook-shape-ast" : "notebook-shape-text-only";
  Case.VirtualFileName = VirtualFile;
  if (DeclareParentAlso) {
    Case.DeclareCode = normalizeNewlines(ParentCode);
    ensureTrailingNewline(Case.DeclareCode);
  }

  std::ostringstream Buffer;
  Buffer << "#undef COMPILE\n";
  Buffer << "#define COMPILE 1\n\n";
  Buffer << "#if !defined(COMPILE) || COMPILE == 0\n";
  appendCodeBlock(Buffer, ParentCode);
  Buffer << "#endif\n\n";
  Buffer << "#if !defined(COMPILE) || COMPILE == 1\n";

  const unsigned ActiveStartLine = nextAppendLine(Buffer.str());
  appendCodeBlock(Buffer, DraftCode);
  Buffer << "#endif\n";

  Case.SourceCode = Buffer.str();
  const unsigned DraftLineCount = countLines(normalizeNewlines(DraftCode));
  Case.Active = {ActiveStartLine, ActiveStartLine + DraftLineCount - 1U, true};
  return Case;
}

ExperimentCase makeSeparateParentIncludeCase(const std::string& WorkDir,
                                             const std::string& ParentCode,
                                             const std::string& DraftCode) {
  ExperimentCase Case;
  Case.Name = "separate-parent-include";

  const std::filesystem::path Root =
      std::filesystem::path(WorkDir.empty() ? ".tmp_research/semantic_token_experiment"
                                            : WorkDir);
  const std::filesystem::path ParentPath = Root / "parent_cell.hpp";
  const std::filesystem::path DraftPath = Root / "active_draft.cpp";

  std::string ParentText = normalizeNewlines(ParentCode);
  ensureTrailingNewline(ParentText);
  if (!writeTextFile(ParentPath, ParentText)) {
    std::cerr << "[SemanticTokenExperiment] Failed to write parent file: "
              << ParentPath.string() << std::endl;
    std::exit(5);
  }

  std::ostringstream Buffer;
  Buffer << "#include \"" << ParentPath.filename().string() << "\"\n\n";
  const unsigned ActiveStartLine = nextAppendLine(Buffer.str());
  appendCodeBlock(Buffer, DraftCode);

  Case.SourceCode = Buffer.str();
  Case.VirtualFileName = DraftPath.string();
  const unsigned DraftLineCount = countLines(normalizeNewlines(DraftCode));
  Case.Active = {ActiveStartLine, ActiveStartLine + DraftLineCount - 1U, true};
  Case.IncludePaths.push_back(Root.string());

  if (!writeTextFile(DraftPath, Case.SourceCode)) {
    std::cerr << "[SemanticTokenExperiment] Failed to write draft file: "
              << DraftPath.string() << std::endl;
    std::exit(6);
  }

  return Case;
}

TokenRunResult runCase(CppWrapper& Wrapper, const ExperimentCase& Case,
                       bool PrintActiveOnly, bool DeleteInterpreterOnExit) {
  if (!Case.DeclareCode.empty()) {
    const int DeclareResult = Wrapper.Declare(Case.DeclareCode.c_str(), false);
    std::cerr << "[SemanticTokenExperiment] case=" << Case.Name
              << " declare_result=" << DeclareResult << std::endl;
    if (DeclareResult != 0) {
      if (DeleteInterpreterOnExit)
        Wrapper.DeleteInterpreter();
      std::exit(3);
    }
  }

  TokenRunResult Result;
  Wrapper.GetSemanticTokensForCode(
      [&](const CppWrapper::SemanticTokenInfo* Tokens, size_t Count) {
        Result.TotalTokenCount = Count;
        std::cerr << "[SemanticTokenExperiment] case=" << Case.Name
                  << " token_count=" << Count << std::endl;
        for (size_t Index = 0; Index < Count; ++Index) {
          const CppWrapper::SemanticTokenInfo& Token = Tokens[Index];
          const bool InActive = isTokenInActiveRegion(Token, Case.Active);
          if (InActive)
            ++Result.ActiveTokenCount;

          if (PrintActiveOnly && !InActive)
            continue;

          unsigned RemappedLine = 0U;
          if (Case.Active.Enabled && InActive)
            RemappedLine = Token.line - Case.Active.StartLine + 1U;
          printToken(Token, RemappedLine);
        }
      },
      Case.SourceCode.c_str(), Case.VirtualFileName.c_str(), 0U, 0U);

  std::cerr << "[SemanticTokenExperiment] case=" << Case.Name
            << " final_token_count=" << Result.TotalTokenCount
            << " active_token_count=" << Result.ActiveTokenCount << std::endl;
  return Result;
}

} // namespace

int main() {
  const std::string ParentCode = getTextEnvOrFile(
      "CPPINTEROP_EXPERIMENT_PARENT_CODE",
      "CPPINTEROP_EXPERIMENT_PARENT_CODE_FILE", "int stable_value = 12;");
  const std::string DraftCode = getTextEnvOrFile(
      "CPPINTEROP_EXPERIMENT_DRAFT_CODE",
      "CPPINTEROP_EXPERIMENT_DRAFT_CODE_FILE",
      "int draft_only_symbol = stable_value;");
  const std::string VirtualFile =
      getEnvOrDefault("CPPINTEROP_EXPERIMENT_VIRTUAL_FILE",
                      "semantic-experiment.cc");
  const std::string ForcedInclude =
      getEnvOrDefault("CPPINTEROP_EXPERIMENT_FORCE_INCLUDE");
  const std::string IncludePath =
      getEnvOrDefault("CPPINTEROP_EXPERIMENT_INCLUDE_PATH");
  const std::string WorkDir =
      getEnvOrDefault("CPPINTEROP_EXPERIMENT_WORK_DIR",
                      "D:/UnrealProject/ClingTest5_5/Plugins/UECling/.tmp_research/semantic_token_experiment");
  const std::vector<std::string> Modes = splitArgs(
      getEnvOrDefault("CPPINTEROP_EXPERIMENT_MODES",
                      "draft-only|declare-parent|combined-prefix-tu|separate-parent-include|notebook-shape-text-only|notebook-shape-ast"));
  const bool PrintActiveOnly =
      getEnvFlag("CPPINTEROP_EXPERIMENT_PRINT_ACTIVE_ONLY", false);

  std::vector<std::string> ExtraArgs =
      splitArgs(getEnvOrDefault("CPPINTEROP_EXPERIMENT_EXTRA_ARGS"));
  appendArgsFromFile(getEnvOrDefault("CPPINTEROP_EXPERIMENT_EXTRA_ARGS_FILE"),
                     ExtraArgs);
  const bool DeleteInterpreter =
      getEnvOrDefault("CPPINTEROP_EXPERIMENT_DELETE_INTERPRETER") == "1";

  std::vector<ExperimentCase> Cases;
  for (const std::string& Mode : Modes) {
    if (Mode == "draft-only") {
      Cases.push_back(makeDraftOnlyCase(VirtualFile, DraftCode));
    } else if (Mode == "declare-parent") {
      Cases.push_back(makeDeclareParentCase(VirtualFile, ParentCode, DraftCode));
    } else if (Mode == "combined-prefix-tu") {
      Cases.push_back(makeCombinedPrefixCase(VirtualFile, ParentCode, DraftCode));
    } else if (Mode == "separate-parent-include") {
      Cases.push_back(makeSeparateParentIncludeCase(WorkDir, ParentCode, DraftCode));
    } else if (Mode == "notebook-shape-text-only") {
      Cases.push_back(makeNotebookShapeCase(VirtualFile, ParentCode, DraftCode, false));
    } else if (Mode == "notebook-shape-ast") {
      Cases.push_back(makeNotebookShapeCase(VirtualFile, ParentCode, DraftCode, true));
    } else if (Mode == "notebook-shape") {
      Cases.push_back(makeNotebookShapeCase(VirtualFile, ParentCode, DraftCode, true));
    } else {
      std::cerr << "[SemanticTokenExperiment] Unknown mode: " << Mode
                << std::endl;
      return 4;
    }
  }

  std::vector<std::string> OwnedArgs;
  std::vector<const char*> Args;
  OwnedArgs.emplace_back("-std=c++20");
  if (!ForcedInclude.empty()) {
    OwnedArgs.emplace_back("-include");
    OwnedArgs.push_back(ForcedInclude);
  }
  for (const std::string& Arg : ExtraArgs)
    OwnedArgs.push_back(Arg);
  for (const std::string& Arg : OwnedArgs)
    Args.push_back(Arg.c_str());

  for (const ExperimentCase& Case : Cases) {
    std::cerr << "============================================================"
              << std::endl;
    std::cerr << "[SemanticTokenExperiment] starting_case=" << Case.Name
              << " source_len=" << Case.SourceCode.size()
              << " declare_len=" << Case.DeclareCode.size()
              << " active_enabled=" << (Case.Active.Enabled ? 1 : 0);
    if (Case.Active.Enabled) {
      std::cerr << " active_line_range=" << Case.Active.StartLine << "-"
                << Case.Active.EndLine;
    }
    std::cerr << std::endl;

    CppWrapper Wrapper;
    std::cerr << "[SemanticTokenExperiment] Creating interpreter with "
              << Args.size() << " arg(s)" << std::endl;
    if (!Wrapper.CreateInterpreter(Args.data(), static_cast<int>(Args.size()),
                                   nullptr, 0)) {
      std::cerr << "[SemanticTokenExperiment] CreateInterpreter failed" << '\n';
      return 2;
    }

    if (!IncludePath.empty()) {
      Wrapper.AddIncludePath(IncludePath.c_str());
      std::cerr << "[SemanticTokenExperiment] Added include path: "
                << IncludePath << std::endl;
    }
    for (const std::string& CaseIncludePath : Case.IncludePaths) {
      Wrapper.AddIncludePath(CaseIncludePath.c_str());
      std::cerr << "[SemanticTokenExperiment] Added case include path: "
                << CaseIncludePath << std::endl;
    }

    runCase(Wrapper, Case, PrintActiveOnly, DeleteInterpreter);

    if (DeleteInterpreter)
      Wrapper.DeleteInterpreter();
  }

  return 0;
}
