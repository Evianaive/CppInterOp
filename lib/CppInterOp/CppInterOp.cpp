//--------------------------------------------------------------------*- C++ -*-
// CLING - the C++ LLVM-based InterpreterG :)
// author:  Vassil Vassilev <vvasilev@cern.ch>
//
// This file is dual-licensed: you can choose to license it under the University
// of Illinois Open Source License or the GNU Lesser General Public License. See
// LICENSE.TXT for details.
//------------------------------------------------------------------------------

#include "CppInterOp/CppInterOp.h"

#include "JITPDBMemoryManager.h"
#include "Compatibility.h"

#include "clang/AST/Attrs.inc"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTImporter.h"
#include "clang/AST/CXXInheritance.h"
#include "clang/AST/Comment.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclAccessPair.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/DeclLookups.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclarationName.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/GlobalDecl.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/NestedNameSpecifier.h"
#include "clang/AST/QualTypeNames.h"
#include "clang/AST/RawCommentList.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/RecordLayout.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/AST/TypeLoc.h"
#include "clang/AST/ExternalASTSource.h"
#include "clang/Basic/DiagnosticSema.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/Linkage.h"
#include "clang/Basic/OperatorKinds.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Basic/Specifiers.h"
#include "clang/Basic/Version.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendOptions.h"
#include "clang/Interpreter/Interpreter.h"
#include "clang/Parse/ParseAST.h"
#include "clang/Sema/Lookup.h"
#include "clang/Sema/Overload.h"
#include "clang/Sema/Ownership.h"
#include "clang/Sema/Redeclaration.h"
#include "clang/Sema/Sema.h"
#include "clang/Sema/TemplateDeduction.h"
#include "clang/Lex/HeaderSearch.h"
#include "clang/Lex/HeaderSearchOptions.h"
#include "clang/Lex/Lexer.h"
#include "clang/Lex/PreprocessorOptions.h"

#include "clang/Driver/Driver.h"
#include "clang/Driver/Compilation.h"
#include "clang/Driver/Job.h"
#include "clang/CodeGen/ObjectFilePCHContainerWriter.h"
#include "clang/Serialization/ObjectFilePCHContainerReader.h"
#include "clang/Serialization/PCHContainerOperations.h"
#include "clang/FrontendTool/Utils.h"
#include "clang/Frontend/TextDiagnosticBuffer.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/Utils.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "clang/Options/OptionUtils.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Demangle/Demangle.h"
#if CLANG_VERSION_MAJOR >= 20
#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/CoreContainers.h"
#endif
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/Shared/ExecutorAddress.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/ManagedStatic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stack>
#include <string>
#include <sys/types.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <utility>
// Stream redirect.
#ifdef _WIN32
#include <io.h>
#ifndef STDOUT_FILENO
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
// For exec().
#include <stdio.h>
#define popen(x, y) (_popen(x, y))
#define pclose (_pclose)
#endif
#else
#include <dlfcn.h>
#include <unistd.h>
#endif // WIN32
#include "IncrementalParser.h"

#include "DefinePrivateMemberPtr.h"
// Private accessor for CppInternal::Interpreter::inner
struct InterpreterInnerAccess {
  using Type = std::unique_ptr<clang::Interpreter> CppInternal::Interpreter::*;
};
template struct TStaticPtrInit<InterpreterInnerAccess, &CppInternal::Interpreter::inner>;

// Private accessor for clang::Interpreter::IncrParser
struct InterpreterPTUsAccess {
  using Type = std::list<clang::PartialTranslationUnit> clang::Interpreter::*;
};
template struct TStaticPtrInit<InterpreterPTUsAccess, &clang::Interpreter::PTUs>;

//  Runtime symbols required if the library using JIT (Cpp::Evaluate) does
//  not link to llvm
#if !defined(CPPINTEROP_USE_CLING) && !defined(EMSCRIPTEN)
struct __clang_Interpreter_NewTag {
} __ci_newtag;
#if CLANG_VERSION_MAJOR > 21
extern "C" void* __clang_Interpreter_SetValueWithAlloc(void* This, void* OutVal,
                                                       void* OpaqueType);
#else
void* __clang_Interpreter_SetValueWithAlloc(void* This, void* OutVal,
                                            void* OpaqueType);
#endif

extern "C" void __clang_Interpreter_SetValueNoAlloc(void* This, void* OutVal,
                                                    void* OpaqueType, ...);
#endif // CPPINTEROP_USE_CLING

namespace CppImpl {

using namespace clang;
using namespace llvm;

// InterpreterInfo removed - CppInterpWrapper manages the interpreter directly

template<typename T>
compat::Interpreter& getInterp(T&& Wrapper) {
  return *static_cast<compat::Interpreter*>(Wrapper.GetInterpreter());
}
template<typename T>
clang::Sema& getSema(T&& Wrapper) { return getInterp(std::forward<T>(Wrapper)).getCI()->getSema(); }
template<typename T>
clang::ASTContext& getASTContext(T&& Wrapper) { return getSema(std::forward<T>(Wrapper)).getASTContext(); }


static void ForceCodeGen(Decl* D, compat::Interpreter& I) {
  // The decl was deferred by CodeGen. Force its emission.
  // FIXME: In ASTContext::DeclMustBeEmitted we should check if the
  // Decl::isUsed is set or we should be able to access CodeGen's
  // addCompilerUsedGlobal.
  ASTContext& C = I.getSema().getASTContext();

  D->addAttr(UsedAttr::CreateImplicit(C));
#ifdef CPPINTEROP_USE_CLING
  cling::Interpreter::PushTransactionRAII RAII(&I);
  I.getCI()->getASTConsumer().HandleTopLevelDecl(DeclGroupRef(D));
#else // CLANG_REPL
  I.getCI()->getASTConsumer().HandleTopLevelDecl(DeclGroupRef(D));
  // Take the newest llvm::Module produced by CodeGen and send it to JIT.
  auto GeneratedPTU = I.Parse("");
  if (!GeneratedPTU)
    llvm::logAllUnhandledErrors(GeneratedPTU.takeError(), llvm::errs(),
                                "[ForceCodeGen] Failed to generate PTU:");

  // From cling's BackendPasses.cpp
  // FIXME: We need to upstream this code in IncrementalExecutor::addModule
  for (auto& GV : GeneratedPTU->TheModule->globals()) {
    llvm::GlobalValue::LinkageTypes LT = GV.getLinkage();
    if (GV.isDeclaration() || !GV.hasName() ||
        GV.getName().starts_with(".str") ||
        !llvm::GlobalVariable::isDiscardableIfUnused(LT) ||
        LT != llvm::GlobalValue::InternalLinkage)
      continue; // nothing to do
    GV.setLinkage(llvm::GlobalValue::WeakAnyLinkage);
  }
  if (auto Err = I.Execute(*GeneratedPTU))
    llvm::logAllUnhandledErrors(std::move(Err), llvm::errs(),
                                "[ForceCodeGen] Failed to execute PTU:");
#endif
}

#define DEBUG_TYPE "jitcall"
bool JitCall::AreArgumentsValid(void* result, ArgList args, void* self,
                                size_t nary) const {
  bool Valid = true;
  const auto* D = static_cast<const Decl*>(m_FD);
  const auto* FD = cast<FunctionDecl>(D);
  const bool isCtor = isa<CXXConstructorDecl>(D);
  const bool isDtor = isa<CXXDestructorDecl>(D);
  if (isCtor) {
    assert(result && "Must pass the location of the created object!");
    Valid &= (bool)result;
  }
  if (FD->getMinRequiredArguments() > args.m_ArgSize) {
    assert(0 && "Must pass at least the minimal number of args!");
    Valid = false;
  }
  if (args.m_ArgSize) {
    assert(args.m_Args != nullptr && "Must pass an argument list!");
    Valid &= (bool)args.m_Args;
  }
  if (!isCtor && !isDtor) {
    if (const auto* MD = dyn_cast<CXXMethodDecl>(D)) {
      if (!MD->isStatic()) {
        assert(self && "Must pass the pointer to object");
        Valid &= (bool)self;
      }
    }
  }
  if (!FD->getReturnType()->isVoidType() && !result) {
    assert(0 && "We are discarding the return type of the function!");
    Valid = false;
  }
  if (isCtor && nary == 0UL) {
    assert(0 && "Number of objects to construct should be atleast 1");
    Valid = false;
  }
  if (isCtor) {
    const auto* CD = cast<CXXConstructorDecl>(D);
    if (CD->getMinRequiredArguments() != 0 && nary > 1) {
      assert(0 &&
             "Cannot pass initialization parameters to array new construction");
      Valid = false;
    }
  }
  assert(m_Kind != kDestructorCall && "Wrong overload!");
  Valid &= m_Kind != kDestructorCall;
  return Valid;
}

void JitCall::ReportInvokeStart(void* result, ArgList args, void* self) const {
  std::string Name;
  llvm::raw_string_ostream OS(Name);
  auto FD = (const FunctionDecl*)m_FD;
  FD->getNameForDiagnostic(OS, FD->getASTContext().getPrintingPolicy(),
                           /*Qualified=*/true);
  LLVM_DEBUG(dbgs() << "Run '" << Name << "', compiled at: "
                    << (void*)m_GenericCall << " with result at: " << result
                    << " , args at: " << args.m_Args << " , arg count: "
                    << args.m_ArgSize << " , self at: " << self << "\n");
}

void JitCall::ReportInvokeStart(void* object, unsigned long nary,
                                int withFree) const {
  std::string Name;
  llvm::raw_string_ostream OS(Name);
  auto FD = (const FunctionDecl*)m_FD;
  FD->getNameForDiagnostic(OS, FD->getASTContext().getPrintingPolicy(),
                           /*Qualified=*/true);
  LLVM_DEBUG(dbgs() << "Finish '" << Name
                    << "', compiled at: " << (void*)m_DestructorCall);
}

#undef DEBUG_TYPE

int CppInterpWrapper::GetPTUCounts() const {
  auto& Inner = (m_Interpreter->*(TPrivateAccessor<InterpreterInnerAccess>::MemberPtr));
  return (Inner.get()->*(TPrivateAccessor<InterpreterPTUsAccess>::MemberPtr)).size();
}
// int CppInterpWrapper::GetPTUCounts() const {
//   
//   return m_Interpreter->inner->IncrParser->PTUs.size();
// }

static std::string GetVersionImpl() {
const char* const VERSION = CPPINTEROP_VERSION;
  std::string fullVersion = "CppInterOp version";
  fullVersion += VERSION;
  fullVersion += "\n (based on "
#ifdef CPPINTEROP_USE_CLING
                 "cling ";
#else
                 "clang-repl";
#endif // CPPINTEROP_USE_CLING
  return fullVersion + "[" + clang::getClangFullVersion() + "])\n";
}

void CppInterpWrapper::GetVersion(CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetVersionImpl().c_str());
}

std::string Demangle(const std::string& mangled_name) {
#ifdef _WIN32
  std::string demangle = microsoftDemangle(mangled_name, nullptr, nullptr);
#else
  std::string demangle = itaniumDemangle(mangled_name);
#endif
  return demangle;
}

void CppInterpWrapper::Demangle(const char* mangled_name,
              CppCallback<void(const char*)> callback) {
  std::string demangled = CppImpl::Demangle(std::string(mangled_name));
  callback(demangled.c_str());
}

void CppInterpWrapper::EnableDebugOutput(bool value /* =true*/) { llvm::DebugFlag = value; }

bool CppInterpWrapper::IsDebugOutputEnabled() { return llvm::DebugFlag; }

static void InstantiateFunctionDefinition(Decl* D, CppInterpWrapper& Wrapper) {
  compat::SynthesizingCodeRAII RAII(&getInterp(Wrapper));
  if (auto* FD = llvm::dyn_cast_or_null<FunctionDecl>(D)) {
    getSema(Wrapper).InstantiateFunctionDefinition(SourceLocation(), FD,
                                            /*Recursive=*/true,
                                            /*DefinitionRequired=*/true);
    // FIXME: this can go into a RAII object
    clang::DiagnosticsEngine& Diags = getSema(Wrapper).getDiagnostics();
    if (!FD->isDefined() && Diags.hasErrorOccurred()) {
      // instantiation failed, need to reset DiagnosticsEngine
      Diags.Reset(/*soft=*/true);
      Diags.getClient()->clear();
    }
  }
}

bool CppInterpWrapper::IsAggregate(TCppScope_t scope) {
  Decl* D = static_cast<Decl*>(scope);

  // Aggregates are only arrays or tag decls.
  if (ValueDecl* ValD = dyn_cast<ValueDecl>(D))
    if (ValD->getType()->isArrayType())
      return true;

  // struct, class, union
  if (CXXRecordDecl* CXXRD = dyn_cast<CXXRecordDecl>(D))
    return CXXRD->isAggregate();

  return false;
}

bool CppInterpWrapper::IsNamespace(TCppScope_t scope) {
  Decl* D = static_cast<Decl*>(scope);
  return isa<NamespaceDecl>(D);
}

bool CppInterpWrapper::IsClass(TCppScope_t scope) {
  Decl* D = static_cast<Decl*>(scope);
  return isa<CXXRecordDecl>(D);
}

bool CppInterpWrapper::IsFunction(TCppScope_t scope) {
  Decl* D = static_cast<Decl*>(scope);
  return isa<FunctionDecl>(D);
}

bool CppInterpWrapper::IsFunctionPointerType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT->isFunctionPointerType();
}

bool CppInterpWrapper::IsClassPolymorphic(TCppScope_t klass) {
  Decl* D = static_cast<Decl*>(klass);
  if (auto* CXXRD = llvm::dyn_cast<CXXRecordDecl>(D))
    if (auto* CXXRDD = CXXRD->getDefinition())
      return CXXRDD->isPolymorphic();
  return false;
}

static SourceLocation GetValidSLoc(Sema& semaRef) {
  auto& SM = semaRef.getSourceManager();
  return SM.getLocForStartOfFile(SM.getMainFileID());
}

// See TClingClassInfo::IsLoaded
bool CppInterpWrapper::IsComplete(TCppScope_t scope) {
  if (!scope)
    return false;

  Decl* D = static_cast<Decl*>(scope);

  if (isa<ClassTemplateSpecializationDecl>(D)) {
    QualType QT = QualType::getFromOpaquePtr(GetTypeFromScope(scope));
    clang::Sema& S = getSema(*this);
    SourceLocation fakeLoc = GetValidSLoc(S);
    compat::SynthesizingCodeRAII RAII(&getInterp(*this));
    return S.isCompleteType(fakeLoc, QT);
  }

  if (auto* CXXRD = dyn_cast<CXXRecordDecl>(D))
    return CXXRD->hasDefinition();
  else if (auto* TD = dyn_cast<TagDecl>(D))
    return TD->getDefinition();

  // Everything else is considered complete.
  return true;
}

size_t CppInterpWrapper::SizeOf(TCppScope_t scope) {
  assert(scope);
  if (!IsComplete(scope))
    return 0;

  if (auto* RD = dyn_cast<RecordDecl>(static_cast<Decl*>(scope))) {
    ASTContext& Context = RD->getASTContext();
    const ASTRecordLayout& Layout = Context.getASTRecordLayout(RD);
    return Layout.getSize().getQuantity();
  }

  return 0;
}

bool CppInterpWrapper::IsBuiltin(TCppType_t type) {
  QualType Ty = QualType::getFromOpaquePtr(type);
  if (Ty->isBuiltinType() || Ty->isAnyComplexType())
    return true;
  // FIXME: Figure out how to avoid the string comparison.
  return llvm::StringRef(Ty.getAsString()).contains("complex");
}

bool CppInterpWrapper::IsTemplate(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  return llvm::isa_and_nonnull<clang::TemplateDecl>(D);
}

bool CppInterpWrapper::IsTemplateSpecialization(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  return llvm::isa_and_nonnull<clang::ClassTemplateSpecializationDecl>(D);
}

bool CppInterpWrapper::IsTypedefed(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  return llvm::isa_and_nonnull<clang::TypedefNameDecl>(D);
}

bool CppInterpWrapper::IsAbstract(TCppType_t klass) {
  auto* D = (clang::Decl*)klass;
  if (auto* CXXRD = llvm::dyn_cast_or_null<clang::CXXRecordDecl>(D))
    return CXXRD->isAbstract();

  return false;
}

bool CppInterpWrapper::IsEnumScope(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  return llvm::isa_and_nonnull<clang::EnumDecl>(D);
}

bool CppInterpWrapper::IsEnumConstant(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  return llvm::isa_and_nonnull<clang::EnumConstantDecl>(D);
}

bool CppInterpWrapper::IsEnumType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT->isEnumeralType();
}

static bool isSmartPointer(const RecordType* RT) {
  auto IsUseCountPresent = [](const RecordDecl* Record) {
    ASTContext& C = Record->getASTContext();
    return !Record->lookup(&C.Idents.get("use_count")).empty();
  };
  auto IsOverloadedOperatorPresent = [](const RecordDecl* Record,
                                        OverloadedOperatorKind Op) {
    ASTContext& C = Record->getASTContext();
    DeclContextLookupResult Result =
        Record->lookup(C.DeclarationNames.getCXXOperatorName(Op));
    return !Result.empty();
  };

  const RecordDecl* Record = RT->getDecl();
  if (IsUseCountPresent(Record))
    return true;

  bool foundStarOperator = IsOverloadedOperatorPresent(Record, OO_Star);
  bool foundArrowOperator = IsOverloadedOperatorPresent(Record, OO_Arrow);
  if (foundStarOperator && foundArrowOperator)
    return true;

  const CXXRecordDecl* CXXRecord = dyn_cast<CXXRecordDecl>(Record);
  if (!CXXRecord)
    return false;

  auto FindOverloadedOperators = [&](const CXXRecordDecl* Base) {
    // If we find use_count, we are done.
    if (IsUseCountPresent(Base))
      return false; // success.
    if (!foundStarOperator)
      foundStarOperator = IsOverloadedOperatorPresent(Base, OO_Star);
    if (!foundArrowOperator)
      foundArrowOperator = IsOverloadedOperatorPresent(Base, OO_Arrow);
    if (foundStarOperator && foundArrowOperator)
      return false; // success.
    return true;
  };

  return !CXXRecord->forallBases(FindOverloadedOperators);
}

static std::string GetTypeAsStringImpl(TCppType_t var);
bool CppInterpWrapper::IsSmartPtrType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  if (const RecordType* RT = QT->getAs<RecordType>()) {
    // Add quick checks for the std smart prts to cover most of the cases.
    std::string typeString = GetTypeAsStringImpl(type);
    llvm::StringRef tsRef(typeString);
    if (tsRef.starts_with("std::unique_ptr") ||
        tsRef.starts_with("std::shared_ptr") ||
        tsRef.starts_with("std::weak_ptr"))
      return true;
    return isSmartPointer(RT);
  }
  return false;
}

TCppType_t CppInterpWrapper::GetIntegerTypeFromEnumScope(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  if (auto* ED = llvm::dyn_cast_or_null<clang::EnumDecl>(D)) {
    return ED->getIntegerType().getAsOpaquePtr();
  }

  return 0;
}

TCppType_t CppInterpWrapper::GetIntegerTypeFromEnumType(TCppType_t enum_type) {
  if (!enum_type)
    return nullptr;

  QualType QT = QualType::getFromOpaquePtr(enum_type);
  if (auto* ET = QT->getAs<EnumType>())
    return ET->getDecl()->getIntegerType().getAsOpaquePtr();

  return nullptr;
}

void CppInterpWrapper::GetEnumConstants(TCppScope_t scope,
                      CppCallback<void(const TCppScope_t*, size_t)> callback) {
  if (!callback)
    return;

  auto* D = (clang::Decl*)scope;

  if (auto* ED = llvm::dyn_cast_or_null<clang::EnumDecl>(D)) {
    std::vector<TCppScope_t> enum_constants;
    for (auto* ECD : ED->enumerators()) {
      enum_constants.push_back((TCppScope_t)ECD);
    }

    callback(enum_constants.data(), enum_constants.size());
    return;
  }

  callback(nullptr, 0);
}

TCppType_t CppInterpWrapper::GetEnumConstantType(TCppScope_t handle) {
  if (!handle)
    return nullptr;

  auto* D = (clang::Decl*)handle;
  if (auto* ECD = llvm::dyn_cast<clang::EnumConstantDecl>(D))
    return ECD->getType().getAsOpaquePtr();

  return 0;
}

TCppIndex_t CppInterpWrapper::GetEnumConstantValue(TCppScope_t handle) {
  auto* D = (clang::Decl*)handle;
  if (auto* ECD = llvm::dyn_cast_or_null<clang::EnumConstantDecl>(D)) {
    const llvm::APSInt& Val = ECD->getInitVal();
    return Val.getExtValue();
  }
  return 0;
}

size_t CppInterpWrapper::GetSizeOfType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  if (const TagType* TT = QT->getAs<TagType>())
    return SizeOf(TT->getDecl());

  // FIXME: Can we get the size of a non-tag type?
  auto TI = getSema(*this).getASTContext().getTypeInfo(QT);
  size_t TypeSize = TI.Width;
  return TypeSize / 8;
}

bool CppInterpWrapper::IsVariable(TCppScope_t scope) {
  auto* D = (clang::Decl*)scope;
  return llvm::isa_and_nonnull<clang::VarDecl>(D);
}

static std::string GetNameImpl(TCppScope_t klass) {
  auto* D = (clang::NamedDecl*)klass;

  if (llvm::isa_and_nonnull<TranslationUnitDecl>(D)) {
    return "";
  }

  if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(D)) {
    return ND->getNameAsString();
  }

  return "<unnamed>";
}

void CppInterpWrapper::GetName(TCppScope_t klass, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetNameImpl(klass).c_str());
}

static std::string GetCompleteNameImpl(TCppScope_t klass, CppInterpWrapper& Wrapper) {
  auto& C = getSema(Wrapper).getASTContext();
  auto* D = (Decl*)klass;
  // auto& C = D->getASTContext();

  PrintingPolicy Policy = C.getPrintingPolicy();
  Policy.SuppressUnwrittenScope = true;
  Policy.SuppressScope = true;
  Policy.AnonymousTagLocations = false;
  Policy.SuppressTemplateArgsInCXXConstructors = false;
  Policy.SuppressDefaultTemplateArgs = false;
  Policy.AlwaysIncludeTypeForTemplateArgument = true;

  if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(D)) {
    if (auto* TD = llvm::dyn_cast<TagDecl>(ND)) {
      std::string type_name;
#if GET_TAG_DECL_TYPE_AVAILABLE
      QualType QT = C.getTagDeclType(TD);
#else
      QualType QT = C.getTagType(clang::ElaboratedTypeKeyword::None, std::nullopt, TD, false);
#endif
      QT.getAsStringInternal(type_name, Policy);
      return type_name;
    }
    if (auto* FD = llvm::dyn_cast<FunctionDecl>(ND)) {
      std::string func_name;
      llvm::raw_string_ostream name_stream(func_name);
      FD->getNameForDiagnostic(name_stream, Policy, false);
      name_stream.flush();
      return func_name;
    }

    return ND->getNameAsString();
  }

  if (llvm::isa_and_nonnull<TranslationUnitDecl>(D)) {
    return "";
  }

  return "<unnamed>";
}

void CppInterpWrapper::GetCompleteName(TCppScope_t klass, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetCompleteNameImpl(klass, *this).c_str());
}

static std::string GetQualifiedNameImpl(TCppScope_t klass) {
  auto* D = (Decl*)klass;
  if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(D)) {
    return ND->getQualifiedNameAsString();
  }

  if (llvm::isa_and_nonnull<TranslationUnitDecl>(D)) {
    return "";
  }

  return "<unnamed>";
}

void CppInterpWrapper::GetQualifiedName(TCppScope_t klass, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetQualifiedNameImpl(klass).c_str());
}

// FIXME: Figure out how to merge with GetCompleteName.
static std::string GetQualifiedCompleteNameImpl(TCppScope_t klass, CppInterpWrapper& Wrapper) {
  auto& C = getSema(Wrapper).getASTContext();
  auto* D = (Decl*)klass;

  if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(D)) {
    if (auto* TD = llvm::dyn_cast<TagDecl>(ND)) {
      std::string type_name;
#if GET_TAG_DECL_TYPE_AVAILABLE
      QualType QT = C.getTagDeclType(TD);
#else
      QualType QT = C.getTagType(clang::ElaboratedTypeKeyword::None, std::nullopt, TD, false);
#endif
      PrintingPolicy PP = C.getPrintingPolicy();
      PP.FullyQualifiedName = true;
      PP.SuppressUnwrittenScope = true;
#if SUPPPRESS_ELABORATION_AVAILABLE
      PP.SuppressElaboration = true;
#endif
      QT.getAsStringInternal(type_name, PP);

      return type_name;
    }

    return ND->getQualifiedNameAsString();
  }

  if (llvm::isa_and_nonnull<TranslationUnitDecl>(D)) {
    return "";
  }

  return "<unnamed>";
}

void CppInterpWrapper::GetQualifiedCompleteName(TCppScope_t klass, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetQualifiedCompleteNameImpl(klass, *this).c_str());
}

std::string GetDoxygenCommentImpl(TCppScope_t scope, bool strip_comment_markers) {
  auto* D = static_cast<Decl*>(scope);
  if (!D)
    return "";

  D = D->getCanonicalDecl();
  ASTContext& C = D->getASTContext();

  const RawComment* RC = C.getRawCommentForAnyRedecl(D);
  if (!RC)
    return "";

  (void)C.getCommentForDecl(D, /*PP=*/nullptr);

  const SourceManager& SM = C.getSourceManager();

  if (!strip_comment_markers)
    return RC->getRawText(SM).str();

  return RC->getFormattedText(SM, C.getDiagnostics());
}

void CppInterpWrapper::GetDoxygenComment(TCppScope_t scope, CppCallback<void(const char*)> callback, bool strip_comment_markers) {
  if (callback)
    callback(GetDoxygenCommentImpl(scope, strip_comment_markers).c_str());
}

void CppInterpWrapper::GetUsingNamespaces(TCppScope_t scope,
                        CppCallback<void(const TCppScope_t*, size_t)> callback) {
  if (!callback)
    return;

  auto* D = (clang::Decl*)scope;

  if (auto* DC = llvm::dyn_cast_or_null<clang::DeclContext>(D)) {
    std::vector<TCppScope_t> namespaces;
    for (auto UD : DC->using_directives()) {
      namespaces.push_back((TCppScope_t)UD->getNominatedNamespace());
    }
    callback(namespaces.data(), namespaces.size());
    return;
  }

  callback(nullptr, 0);
}

TCppScope_t CppInterpWrapper::GetGlobalScope() {
  return getSema(*this).getASTContext().getTranslationUnitDecl()->getFirstDecl();
}

TCppScope_t CppInterpWrapper::GetUnitScope(int Index) {
  auto& Inner = (m_Interpreter->*(TPrivateAccessor<InterpreterInnerAccess>::MemberPtr));
  auto& PTUs = (Inner.get()->*(TPrivateAccessor<InterpreterPTUsAccess>::MemberPtr));
  auto it = PTUs.begin();
  if (Index < 0) {
    it = PTUs.end();
    std::advance(it, Index);
  } else {
    std::advance(it, Index);
  }
  return it->TUPart;
}

static Decl* GetScopeFromTypeQT(QualType QT) {
  if (auto* Type = QT.getCanonicalType().getTypePtrOrNull()) {
    Type = Type->getPointeeOrArrayElementType();
    Type = Type->getUnqualifiedDesugaredType();
    if (auto* ET = llvm::dyn_cast<EnumType>(Type))
      return ET->getDecl();
    CXXRecordDecl* CXXRD = Type->getAsCXXRecordDecl();
    if (CXXRD)
      return CXXRD->getCanonicalDecl();
  }
  return 0;
}

TCppScope_t CppInterpWrapper::GetScopeFromType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return (TCppScope_t)GetScopeFromTypeQT(QT);
}

static clang::Decl* GetUnderlyingScopeDecl(clang::Decl* D) {
  if (auto* TND = dyn_cast_or_null<TypedefNameDecl>(D)) {
    if (auto* Scope = GetScopeFromTypeQT(TND->getUnderlyingType()))
      D = Scope;
  } else if (auto* USS = dyn_cast_or_null<UsingShadowDecl>(D)) {
    if (auto* Scope = USS->getTargetDecl())
      D = Scope;
  }

  return D->getCanonicalDecl();
}

TCppScope_t CppInterpWrapper::GetUnderlyingScope(TCppScope_t scope) {
  if (!scope)
    return 0;
  return GetUnderlyingScopeDecl((clang::Decl*)scope);
}

TCppScope_t CppInterpWrapper::GetScope(const char* name, TCppScope_t parent) {
  if (!name)
    return GetGlobalScope();

  std::string name_str(name);
  // FIXME: GetScope should be replaced by a general purpose lookup
  // and filter function. The function should be like GetNamed but
  // also take in a filter parameter which determines which results
  // to pass back
  if (name_str == "")
    return GetGlobalScope();

  auto* ND = (NamedDecl*)GetNamed(name_str.c_str(), parent);

  if (!ND || ND == (NamedDecl*)-1)
    return 0;

  if (llvm::isa<NamespaceDecl>(ND) || llvm::isa<RecordDecl>(ND) ||
      llvm::isa<ClassTemplateDecl>(ND) || llvm::isa<TypedefNameDecl>(ND) ||
      llvm::isa<TypeAliasTemplateDecl>(ND) || llvm::isa<TypeAliasDecl>(ND))
    return (TCppScope_t)(ND->getCanonicalDecl());

  return 0;
}

TCppScope_t CppInterpWrapper::GetScopeFromCompleteName(const char* raw_name) {
  std::string name(raw_name);
  std::string delim = "::";
  size_t start = 0;
  size_t end = name.find(delim);
  TCppScope_t curr_scope = 0;
  while (end != std::string::npos) {
    curr_scope = GetScope(name.substr(start, end - start).c_str(), curr_scope);
    start = end + delim.length();
    end = name.find(delim, start);
  }
  return GetScope(name.substr(start, end).c_str(), curr_scope);
}

TCppScope_t CppInterpWrapper::GetNamed(const char* name,
                     TCppScope_t parent /*= nullptr*/) {
  if (!name)
    return 0;

  clang::DeclContext* Within = 0;
  if (parent) {
    auto* D = (clang::Decl*)parent;
    D = GetUnderlyingScopeDecl(D);
    Within = llvm::dyn_cast<clang::DeclContext>(D);
  }
#ifdef CPPINTEROP_USE_CLING
  if (Within)
    Within->getPrimaryContext()->buildLookup();
#endif
  compat::SynthesizingCodeRAII RAII(&getInterp(*this));
  auto* ND = CppInternal::utils::Lookup::Named(&getSema(*this), name, Within);
  if (ND && ND != (clang::NamedDecl*)-1) {
    return (TCppScope_t)(ND->getCanonicalDecl());
  }

  return 0;
}

TCppScope_t CppInterpWrapper::GetParentScope(TCppScope_t scope) {
  auto* D = (clang::Decl*)scope;

  if (llvm::isa_and_nonnull<TranslationUnitDecl>(D)) {
    return 0;
  }
  auto* ParentDC = D->getDeclContext();

  if (!ParentDC)
    return 0;

  auto* P = clang::Decl::castFromDeclContext(ParentDC)->getCanonicalDecl();

  if (auto* TU = llvm::dyn_cast_or_null<TranslationUnitDecl>(P))
    return (TCppScope_t)TU->getFirstDecl();

  return (TCppScope_t)P;
}

TCppIndex_t CppInterpWrapper::GetNumBases(TCppScope_t klass) {
  auto* D = (Decl*)klass;

  if (auto* CTSD = llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(D))
    if (!CTSD->hasDefinition())
      compat::InstantiateClassTemplateSpecialization(getInterp(*this), CTSD);
  if (auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D)) {
    if (CXXRD->hasDefinition())
      return CXXRD->getNumBases();
  }

  return 0;
}

TCppScope_t CppInterpWrapper::GetBaseClass(TCppScope_t klass, TCppIndex_t ibase) {
  auto* D = (Decl*)klass;
  auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D);
  if (!CXXRD || CXXRD->getNumBases() <= ibase)
    return 0;

  auto type = (CXXRD->bases_begin() + ibase)->getType();
  if (auto RT = type->getAs<RecordType>())
    return (TCppScope_t)RT->getDecl()->getCanonicalDecl();

  return 0;
}

// FIXME: Consider dropping this interface as it seems the same as
// IsTypeDerivedFrom.
bool CppInterpWrapper::IsSubclass(TCppScope_t derived, TCppScope_t base) {
  if (derived == base)
    return true;

  if (!derived || !base)
    return false;

  auto* derived_D = (clang::Decl*)derived;
  auto* base_D = (clang::Decl*)base;

  if (!isa<CXXRecordDecl>(derived_D) || !isa<CXXRecordDecl>(base_D))
    return false;

  auto Derived = cast<CXXRecordDecl>(derived_D);
  auto Base = cast<CXXRecordDecl>(base_D);
  return IsTypeDerivedFrom(GetTypeFromScope(Derived), GetTypeFromScope(Base));
}

// Copied from VTableBuilder.cpp
// This is an internal helper function for the CppInterOp library (as evident
// by the 'static' declaration), while the similar GetBaseClassOffset()
// function below is exposed to library users.
static unsigned ComputeBaseOffset(const ASTContext& Context,
                                  const CXXRecordDecl* DerivedRD,
                                  const CXXBasePath& Path) {
  CharUnits NonVirtualOffset = CharUnits::Zero();

  unsigned NonVirtualStart = 0;
  const CXXRecordDecl* VirtualBase = nullptr;

  // First, look for the virtual base class.
  for (int I = Path.size(), E = 0; I != E; --I) {
    const CXXBasePathElement& Element = Path[I - 1];

    if (Element.Base->isVirtual()) {
      NonVirtualStart = I;
      QualType VBaseType = Element.Base->getType();
      VirtualBase = VBaseType->getAsCXXRecordDecl();
      break;
    }
  }

  // Now compute the non-virtual offset.
  for (unsigned I = NonVirtualStart, E = Path.size(); I != E; ++I) {
    const CXXBasePathElement& Element = Path[I];

    // Check the base class offset.
    const ASTRecordLayout& Layout = Context.getASTRecordLayout(Element.Class);

    const CXXRecordDecl* Base = Element.Base->getType()->getAsCXXRecordDecl();

    NonVirtualOffset += Layout.getBaseClassOffset(Base);
  }

  // FIXME: This should probably use CharUnits or something. Maybe we should
  // even change the base offsets in ASTRecordLayout to be specified in
  // CharUnits.
  // return BaseOffset(DerivedRD, VirtuaBose, aBlnVirtualOffset);
  if (VirtualBase) {
    const ASTRecordLayout& Layout = Context.getASTRecordLayout(DerivedRD);
    CharUnits VirtualOffset = Layout.getVBaseClassOffset(VirtualBase);
    return (NonVirtualOffset + VirtualOffset).getQuantity();
  }
  return NonVirtualOffset.getQuantity();
}

int64_t CppInterpWrapper::GetBaseClassOffset(TCppScope_t derived, TCppScope_t base) {
  if (base == derived)
    return 0;

  assert(derived || base);

  auto* DD = (Decl*)derived;
  auto* BD = (Decl*)base;
  if (!isa<CXXRecordDecl>(DD) || !isa<CXXRecordDecl>(BD))
    return -1;
  CXXRecordDecl* DCXXRD = cast<CXXRecordDecl>(DD);
  CXXRecordDecl* BCXXRD = cast<CXXRecordDecl>(BD);
  CXXBasePaths Paths(/*FindAmbiguities=*/false, /*RecordPaths=*/true,
                     /*DetectVirtual=*/false);
  DCXXRD->isDerivedFrom(BCXXRD, Paths);

  // FIXME: We might want to cache these requests as they seem expensive.
  return ComputeBaseOffset(getSema(*this).getASTContext(), DCXXRD, Paths.front());
}

template <typename DeclType>
static void GetClassDecls(TCppScope_t klass,
                          std::vector<TCppFunction_t>& methods,
                          CppInterpWrapper& Wrapper) {
  if (!klass)
    return;

  auto* D = (clang::Decl*)klass;

  if (auto* TD = dyn_cast<TypedefNameDecl>(D))
    D = GetScopeFromTypeQT(TD->getUnderlyingType());

  if (!D || !isa<CXXRecordDecl>(D))
    return;

  auto* CXXRD = dyn_cast<CXXRecordDecl>(D);
  compat::SynthesizingCodeRAII RAII(&getInterp(Wrapper));
  if (CXXRD->hasDefinition())
    CXXRD = CXXRD->getDefinition();
  getSema(Wrapper).ForceDeclarationOfImplicitMembers(CXXRD);
  for (Decl* DI : CXXRD->decls()) {
    if (auto* MD = dyn_cast<DeclType>(DI))
      methods.push_back(MD);
    else if (auto* USD = dyn_cast<UsingShadowDecl>(DI)) {
      auto* MD = dyn_cast<DeclType>(USD->getTargetDecl());
      if (!MD)
        continue;

      auto* CUSD = dyn_cast<ConstructorUsingShadowDecl>(DI);
      if (!CUSD) {
        methods.push_back(MD);
        continue;
      }

      auto* CXXCD = dyn_cast_or_null<CXXConstructorDecl>(CUSD->getTargetDecl());
      if (!CXXCD) {
        methods.push_back(MD);
        continue;
      }
      if (CXXCD->isDeleted())
        continue;

      // Result is appended to the decls, i.e. CXXRD, iterator
      // non-shadowed decl will be push_back later
      // methods.push_back(Result);
      getSema(Wrapper).findInheritingConstructor(SourceLocation(), CXXCD, CUSD);
    }
  }
}

void CppInterpWrapper::GetClassMethods(TCppScope_t klass,
                     CppCallback<void(const TCppFunction_t*, size_t)> callback) {
  if (!callback)
    return;
  std::vector<TCppFunction_t> methods;
  GetClassDecls<CXXMethodDecl>(klass, methods, *this);
  callback(methods.data(), methods.size());
}

void CppInterpWrapper::GetFunctionTemplatedDecls(TCppScope_t klass,
                              CppCallback<void(const TCppFunction_t*, size_t)> callback) {
  if (!callback)
    return;
  std::vector<TCppFunction_t> methods;
  GetClassDecls<FunctionTemplateDecl>(klass, methods, *this);
  callback(methods.data(), methods.size());
}

bool CppInterpWrapper::HasDefaultConstructor(TCppScope_t scope) {
  auto* D = (clang::Decl*)scope;

  if (auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D))
    return CXXRD->hasDefaultConstructor();

  return false;
}

TCppFunction_t LookupDefaultConstructor(compat::Interpreter& interp,
                                        TCppScope_t scope) {
  auto* D = (clang::Decl*)scope;
  auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D);
  if (!CXXRD || !CXXRD->hasDefaultConstructor())
    return nullptr;
  compat::SynthesizingCodeRAII RAII(&interp);
  return interp.getCI()->getSema().LookupDefaultConstructor(CXXRD);
}

TCppFunction_t CppInterpWrapper::GetDefaultConstructor(TCppScope_t scope) {
  return LookupDefaultConstructor(getInterp(*this), scope);
}

TCppFunction_t CppInterpWrapper::GetDestructor(TCppScope_t scope) {
  auto* D = (clang::Decl*)scope;

  if (auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D)) {
    getSema(*this).ForceDeclarationOfImplicitMembers(CXXRD);
    return CXXRD->getDestructor();
  }

  return 0;
}

void CppInterpWrapper::DumpScope(TCppScope_t scope) {
  auto* D = (clang::Decl*)scope;
  D->dump();
}

void CppInterpWrapper::GetFunctionsUsingName(TCppScope_t scope, const char* name,
                          CppCallback<void(const TCppFunction_t*, size_t)> callback) {
  if (!callback)
    return;

  auto* D = (Decl*)scope;

  if (!scope || !name || !name[0]) {
    callback(nullptr, 0);
    return;
  }

  D = GetUnderlyingScopeDecl(D);

  std::vector<TCppFunction_t> funcs;
  auto& S = getSema(*this);
  DeclarationName DName = &getASTContext(*this).Idents.get(name);
  clang::LookupResult R(S, DName, SourceLocation(), Sema::LookupOrdinaryName,
                        RedeclarationKind::ForVisibleRedeclaration);

  CppInternal::utils::Lookup::Named(&S, R, Decl::castToDeclContext(D));

  if (R.empty()) {
    callback(nullptr, 0);
    return;
  }

  R.resolveKind();

  for (auto* Found : R)
    if (llvm::isa<FunctionDecl>(Found))
      funcs.push_back(Found);

  callback(funcs.data(), funcs.size());
}

TCppType_t CppInterpWrapper::GetFunctionReturnType(TCppFunction_t func) {
  auto* D = (clang::Decl*)func;
  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionDecl>(D)) {
    QualType Type = FD->getReturnType();
    if (Type->isUndeducedAutoType()) {
      bool needInstantiation = false;
      if (IsTemplatedFunction(FD) && !FD->isDefined())
        needInstantiation = true;
      if (auto* MD = llvm::dyn_cast<clang::CXXMethodDecl>(FD)) {
        if (IsTemplateSpecialization(MD->getParent()))
          needInstantiation = true;
      }

      if (needInstantiation) {
        InstantiateFunctionDefinition(FD, *this);
      }
      Type = FD->getReturnType();
    }
    return Type.getAsOpaquePtr();
  }

  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(D))
    return (FD->getTemplatedDecl())->getReturnType().getAsOpaquePtr();

  return 0;
}

TCppIndex_t CppInterpWrapper::GetFunctionNumArgs(TCppFunction_t func) {
  auto* D = (clang::Decl*)func;
  if (auto* FD = llvm::dyn_cast_or_null<FunctionDecl>(D))
    return FD->getNumParams();

  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(D))
    return (FD->getTemplatedDecl())->getNumParams();

  return 0;
}

TCppIndex_t CppInterpWrapper::GetFunctionRequiredArgs(TCppConstFunction_t func) {
  const auto* D = static_cast<const clang::Decl*>(func);
  if (auto* FD = llvm::dyn_cast_or_null<FunctionDecl>(D))
    return FD->getMinRequiredArguments();

  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(D))
    return (FD->getTemplatedDecl())->getMinRequiredArguments();

  return 0;
}

TCppType_t CppInterpWrapper::GetFunctionArgType(TCppFunction_t func, TCppIndex_t iarg) {
  auto* D = (clang::Decl*)func;

  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionDecl>(D)) {
    if (iarg < FD->getNumParams()) {
      auto* PVD = FD->getParamDecl(iarg);
      return PVD->getOriginalType().getAsOpaquePtr();
    }
  }

  return 0;
}

static std::string GetFunctionSignatureImpl(TCppFunction_t func, CppInterpWrapper& Wrapper) {
  if (!func)
    return "<unknown>";

  auto* D = (clang::Decl*)func;
  clang::FunctionDecl* FD;

  if (llvm::dyn_cast<FunctionDecl>(D))
    FD = llvm::dyn_cast<FunctionDecl>(D);
  else if (auto* FTD = llvm::dyn_cast<clang::FunctionTemplateDecl>(D))
    FD = FTD->getTemplatedDecl();
  else
    return "<unknown>";

  std::string Signature;
  raw_string_ostream SS(Signature);
  PrintingPolicy Policy = getASTContext(Wrapper).getPrintingPolicy();
  // Skip printing the body
  Policy.TerseOutput = true;
  Policy.FullyQualifiedName = true;
  Policy.SuppressDefaultTemplateArgs = false;
  FD->print(SS, Policy);
  SS.flush();
  return Signature;
}

void CppInterpWrapper::GetFunctionSignature(TCppFunction_t func, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetFunctionSignatureImpl(func, *this).c_str());
}

// Internal functions that are not needed outside the library are
// encompassed in an anonymous namespace as follows.
namespace {
bool IsTemplatedFunction(Decl* D) {
  return llvm::isa_and_nonnull<FunctionTemplateDecl>(D);
}

bool IsTemplateInstantiationOrSpecialization(Decl* D) {
  if (auto* FD = llvm::dyn_cast_or_null<FunctionDecl>(D)) {
    auto TK = FD->getTemplatedKind();
    return TK ==
               FunctionDecl::TemplatedKind::TK_FunctionTemplateSpecialization ||
           TK == FunctionDecl::TemplatedKind::
                     TK_DependentFunctionTemplateSpecialization ||
           TK == FunctionDecl::TemplatedKind::TK_FunctionTemplate;
  }

  return false;
}
} // namespace

bool CppInterpWrapper::IsFunctionDeleted(TCppConstFunction_t function) {
  const auto* FD =
      cast<const FunctionDecl>(static_cast<const clang::Decl*>(function));
  return FD->isDeleted();
}

bool CppInterpWrapper::IsTemplatedFunction(TCppFunction_t func) {
  auto* D = (Decl*)func;
  return IsTemplatedFunction(D) || IsTemplateInstantiationOrSpecialization(D);
}

// FIXME: This lookup is broken, and should no longer be used in favour of
// `GetClassTemplatedMethods` If the candidate set returned is =1, that means
// the template function exists and >1 means overloads
bool CppInterpWrapper::ExistsFunctionTemplate(const char* name, TCppScope_t parent) {
  if (!name)
    return false;

  DeclContext* Within = 0;
  if (parent) {
    auto* D = (Decl*)parent;
    Within = llvm::dyn_cast<DeclContext>(D);
  }

  auto* ND = CppInternal::utils::Lookup::Named(&getSema(*this), name, Within);

  if ((intptr_t)ND == (intptr_t)0)
    return false;

  if ((intptr_t)ND != (intptr_t)-1)
    return IsTemplatedFunction(ND) ||
           IsTemplateInstantiationOrSpecialization(ND);

  // FIXME: Cycle through the Decls and check if there is a templated function
  return true;
}

static void LookupConstructorsImpl(const char* name, TCppScope_t parent,
                                  std::vector<TCppFunction_t>& funcs,
                                  CppInterpWrapper& Wrapper) {
  auto* D = (Decl*)parent;

  if (auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D)) {
    getSema(Wrapper).ForceDeclarationOfImplicitMembers(CXXRD);
    DeclContextLookupResult Result = getSema(Wrapper).LookupConstructors(CXXRD);
    // Obtaining all constructors when we intend to lookup a method under a
    // scope can lead to crashes. We avoid that by accumulating constructors
    // only if the Decl matches the lookup name.
    for (auto* i : Result)
      if (GetNameImpl((TCppScope_t)i) == name)
        funcs.push_back(i);
  }
}

void CppInterpWrapper::LookupConstructors(const char* name, TCppScope_t parent,
                        CppCallback<void(const TCppFunction_t*, size_t)> callback) {
  if (!callback)
    return;
  std::vector<TCppFunction_t> funcs;
  LookupConstructorsImpl(name, parent, funcs, *this);
  callback(funcs.data(), funcs.size());
}

bool CppInterpWrapper::GetClassTemplatedMethods(const char* name, TCppScope_t parent,
                             CppCallback<void(const TCppFunction_t*, size_t)> callback) {
  if (!callback)
    return false;

  auto* D = (Decl*)parent;
  if (!D && (!name || !name[0]))
    return false;

  std::vector<TCppFunction_t> funcs;

  LookupConstructorsImpl(name, parent, funcs, *this);

  D = GetUnderlyingScopeDecl(D);
  auto& S = getSema(*this);
  DeclarationName DName = &getASTContext(*this).Idents.get(name);
  clang::LookupResult R(S, DName, SourceLocation(), Sema::LookupOrdinaryName,
                        RedeclarationKind::ForVisibleRedeclaration);
  auto* DC = clang::Decl::castToDeclContext(D);
  CppInternal::utils::Lookup::Named(&S, R, DC);

  if (R.getResultKind() == clang_LookupResult_Not_Found && funcs.empty())
    return false;

  // Distinct match, single Decl
  else if (R.getResultKind() == clang_LookupResult_Found) {
    if (IsTemplatedFunction(R.getFoundDecl()))
      funcs.push_back(R.getFoundDecl());
  }
  // Loop over overload set
  else if (R.getResultKind() == clang_LookupResult_Found_Overloaded) {
    for (auto* Found : R)
      if (IsTemplatedFunction(Found))
        funcs.push_back(Found);
  }

  callback(funcs.data(), funcs.size());
  return !funcs.empty();
}

// Adapted from inner workings of Sema::BuildCallExpr
TCppFunction_t
CppInterpWrapper::BestOverloadFunctionMatch(const TCppFunction_t* candidates,
                          size_t candidates_size,
                          const TemplateArgInfo* explicit_types,
                          size_t explicit_types_size,
                          const TemplateArgInfo* arg_types,
                          size_t arg_types_size) {
  auto& S = getSema(*this);
  auto& C = S.getASTContext();

  compat::SynthesizingCodeRAII RAII(&getInterp(*this));

  // The overload resolution interfaces in Sema require a list of expressions.
  // However, unlike handwritten C++, we do not always have a expression.
  // Here we synthesize a placeholder expression to be able to use
  // Sema::AddOverloadCandidate. Made up expressions are fine because the
  // interface uses the list size and the expression types.
  struct WrapperExpr : public OpaqueValueExpr {
    WrapperExpr() : OpaqueValueExpr(clang::Stmt::EmptyShell()) {}
  };
  auto* Exprs = new WrapperExpr[arg_types_size];
  llvm::SmallVector<Expr*> Args;
  Args.reserve(arg_types_size);
  for (size_t idx = 0; idx < arg_types_size; ++idx) {
    const auto& i = arg_types[idx];
    QualType Type = QualType::getFromOpaquePtr(i.m_Type);
    // XValue is an object that can be "moved" whereas PRValue is temporary
    // value. This enables overloads that require the object to be moved
    ExprValueKind ExprKind = ExprValueKind::VK_XValue;
    if (Type->isLValueReferenceType())
      ExprKind = ExprValueKind::VK_LValue;

    new (&Exprs[idx]) OpaqueValueExpr(SourceLocation::getFromRawEncoding(1),
                                      Type.getNonReferenceType(), ExprKind);
    Args.push_back(&Exprs[idx]);
  }

  // Create a list of template arguments.
  llvm::SmallVector<TemplateArgument> TemplateArgs;
  TemplateArgs.reserve(explicit_types_size);
  for (size_t idx = 0; idx < explicit_types_size; ++idx) {
    const auto& explicit_type = explicit_types[idx];
    QualType ArgTy = QualType::getFromOpaquePtr(explicit_type.m_Type);
    if (explicit_type.m_IntegralValue) {
      // We have a non-type template parameter. Create an integral value from
      // the string representation.
      auto Res = llvm::APSInt(explicit_type.m_IntegralValue);
      Res = Res.extOrTrunc(C.getIntWidth(ArgTy));
      TemplateArgs.push_back(TemplateArgument(C, Res, ArgTy));
    } else {
      TemplateArgs.push_back(ArgTy);
    }
  }

  TemplateArgumentListInfo ExplicitTemplateArgs{};
  for (auto TA : TemplateArgs)
    ExplicitTemplateArgs.addArgument(
        S.getTrivialTemplateArgumentLoc(TA, QualType(), SourceLocation()));

  OverloadCandidateSet Overloads(
      SourceLocation(), OverloadCandidateSet::CandidateSetKind::CSK_Normal);

  for (size_t idx = 0; idx < candidates_size; ++idx) {
    Decl* D = static_cast<Decl*>(candidates[idx]);
    if (auto* FD = dyn_cast<FunctionDecl>(D)) {
      S.AddOverloadCandidate(FD, DeclAccessPair::make(FD, FD->getAccess()),
                             Args, Overloads);
    } else if (auto* FTD = dyn_cast<FunctionTemplateDecl>(D)) {
      // AddTemplateOverloadCandidate is causing a memory leak
      // It is a known bug at clang
      // call stack: AddTemplateOverloadCandidate -> MakeDeductionFailureInfo
      // source:
      // https://github.com/llvm/llvm-project/blob/release/19.x/clang/lib/Sema/SemaOverload.cpp#L731-L756
      S.AddTemplateOverloadCandidate(
          FTD, DeclAccessPair::make(FTD, FTD->getAccess()),
          &ExplicitTemplateArgs, Args, Overloads);
    }
  }

  OverloadCandidateSet::iterator Best;
  Overloads.BestViableFunction(S, SourceLocation(), Best);

  FunctionDecl* Result = Best != Overloads.end() ? Best->Function : nullptr;
  delete[] Exprs;
  return Result;
}

// Gets the AccessSpecifier of the function and checks if it is equal to
// the provided AccessSpecifier.
bool CheckMethodAccess(TCppFunction_t method, AccessSpecifier AS) {
  auto* D = (Decl*)method;
  if (auto* CXXMD = llvm::dyn_cast_or_null<CXXMethodDecl>(D)) {
    return CXXMD->getAccess() == AS;
  }

  return false;
}

bool CppInterpWrapper::IsMethod(TCppConstFunction_t method) {
  return dyn_cast_or_null<CXXMethodDecl>(
      static_cast<const clang::Decl*>(method));
}

bool CppInterpWrapper::IsPublicMethod(TCppFunction_t method) {
  return CheckMethodAccess(method, AccessSpecifier::AS_public);
}

bool CppInterpWrapper::IsProtectedMethod(TCppFunction_t method) {
  return CheckMethodAccess(method, AccessSpecifier::AS_protected);
}

bool CppInterpWrapper::IsPrivateMethod(TCppFunction_t method) {
  return CheckMethodAccess(method, AccessSpecifier::AS_private);
}

bool CppInterpWrapper::IsConstructor(TCppConstFunction_t method) {
  const auto* D = static_cast<const Decl*>(method);
  if (const auto* FTD = dyn_cast<FunctionTemplateDecl>(D))
    return IsConstructor(FTD->getTemplatedDecl());
  return llvm::isa_and_nonnull<CXXConstructorDecl>(D);
}

bool CppInterpWrapper::IsDestructor(TCppConstFunction_t method) {
  const auto* D = static_cast<const Decl*>(method);
  return llvm::isa_and_nonnull<CXXDestructorDecl>(D);
}

bool CppInterpWrapper::IsStaticMethod(TCppConstFunction_t method) {
  const auto* D = static_cast<const Decl*>(method);
  if (auto* CXXMD = llvm::dyn_cast_or_null<CXXMethodDecl>(D)) {
    return CXXMD->isStatic();
  }

  return false;
}

bool CppInterpWrapper::IsExplicit(TCppConstFunction_t method) {
  if (!method)
    return false;

  const auto* D = static_cast<const Decl*>(method);

  if (const auto* FTD = llvm::dyn_cast_or_null<FunctionTemplateDecl>(D))
    D = FTD->getTemplatedDecl();

  if (const auto* CD = llvm::dyn_cast_or_null<CXXConstructorDecl>(D))
    return CD->isExplicit();

  if (const auto* CD = llvm::dyn_cast_or_null<CXXConversionDecl>(D))
    return CD->isExplicit();

  if (const auto* DGD = llvm::dyn_cast_or_null<CXXDeductionGuideDecl>(D))
    return DGD->isExplicit();

  return false;
}

TCppFuncAddr_t CppInterpWrapper::GetFunctionAddress(const char* mangled_name) {
  auto& I = getInterp(*this);
  auto FDAorErr = compat::getSymbolAddress(I, mangled_name);
  if (llvm::Error Err = FDAorErr.takeError())
    llvm::consumeError(std::move(Err)); // nullptr if missing
  else
    return llvm::jitTargetAddressToPointer<void*>(*FDAorErr);

  return nullptr;
}

static TCppFuncAddr_t GetFunctionAddressFD(const FunctionDecl* FD, CppInterpWrapper& Wrapper) {
  const auto get_mangled_name = [&Wrapper](const FunctionDecl* FD) {
    auto MangleCtxt = getASTContext(Wrapper).createMangleContext();

    if (!MangleCtxt->shouldMangleDeclName(FD)) {
      return FD->getNameInfo().getName().getAsString();
    }

    std::string mangled_name;
    llvm::raw_string_ostream ostream(mangled_name);

    MangleCtxt->mangleName(FD, ostream);

    ostream.flush();
    delete MangleCtxt;

    return mangled_name;
  };

  // Constructor and Destructors needs to be handled differently
  if (!llvm::isa<CXXConstructorDecl>(FD) && !llvm::isa<CXXDestructorDecl>(FD))
    return Wrapper.GetFunctionAddress(get_mangled_name(FD).c_str());

  return 0;
}

TCppFuncAddr_t CppInterpWrapper::GetFunctionAddress(TCppFunction_t method) {
  auto* D = static_cast<Decl*>(method);
  if (auto* FD = llvm::dyn_cast_or_null<FunctionDecl>(D)) {
    if ((IsTemplateInstantiationOrSpecialization(FD) ||
         FD->getTemplatedKind() == FunctionDecl::TK_MemberSpecialization) &&
        !FD->getDefinition())
      InstantiateFunctionDefinition(D, *this);
    ASTContext& C = getASTContext(*this);
    if (isDiscardableGVALinkage(C.GetGVALinkageForFunction(FD)))
      ForceCodeGen(FD, getInterp(*this));
    return GetFunctionAddressFD(FD, *this);
  }
  return nullptr;
}

bool CppInterpWrapper::IsVirtualMethod(TCppFunction_t method) {
  auto* D = (Decl*)method;
  if (auto* CXXMD = llvm::dyn_cast_or_null<CXXMethodDecl>(D)) {
    return CXXMD->isVirtual();
  }

  return false;
}

void CppInterpWrapper::GetDatamembers(TCppScope_t scope,
                    CppCallback<void(const TCppScope_t*, size_t)> callback) {
  if (!callback)
    return;

  std::vector<TCppScope_t> datamembers;
  auto* D = (Decl*)scope;

  if (auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D)) {
    getSema(*this).ForceDeclarationOfImplicitMembers(CXXRD);
    if (CXXRD->hasDefinition())
      CXXRD = CXXRD->getDefinition();

    llvm::SmallVector<RecordDecl::decl_iterator, 2> stack_begin;
    llvm::SmallVector<RecordDecl::decl_iterator, 2> stack_end;
    stack_begin.push_back(CXXRD->decls_begin());
    stack_end.push_back(CXXRD->decls_end());
    while (!stack_begin.empty()) {
      if (stack_begin.back() == stack_end.back()) {
        stack_begin.pop_back();
        stack_end.pop_back();
        continue;
      }
      Decl* D = *(stack_begin.back());
      if (auto* FD = llvm::dyn_cast<FieldDecl>(D)) {
        if (FD->isAnonymousStructOrUnion()) {
          if (const auto* RT = FD->getType()->getAs<RecordType>()) {
            if (auto* CXXRD = llvm::dyn_cast<CXXRecordDecl>(RT->getDecl())) {
              stack_begin.back()++;
              stack_begin.push_back(CXXRD->decls_begin());
              stack_end.push_back(CXXRD->decls_end());
              continue;
            }
          }
        }
        datamembers.push_back((TCppScope_t)D);

      } else if (auto* USD = llvm::dyn_cast<UsingShadowDecl>(D)) {
        if (llvm::isa<FieldDecl>(USD->getTargetDecl()))
          datamembers.push_back(USD);
      }
      stack_begin.back()++;
    }
  }
  callback(datamembers.data(), datamembers.size());
}

void CppInterpWrapper::GetStaticDatamembers(TCppScope_t scope,
                          CppCallback<void(const TCppScope_t*, size_t)> callback) {
  if (!callback)
    return;
  std::vector<TCppScope_t> datamembers;
  GetClassDecls<VarDecl>(scope, datamembers, *this);
  callback(datamembers.data(), datamembers.size());
}

void CppInterpWrapper::GetEnumConstantDatamembers(TCppScope_t scope,
                                CppCallback<void(const TCppScope_t*, size_t)> callback,
                                bool include_enum_class) {
  if (!callback)
    return;
  std::vector<TCppScope_t> datamembers;
  std::vector<TCppScope_t> EDs;
  GetClassDecls<EnumDecl>(scope, EDs, *this);
  for (TCppScope_t i : EDs) {
    auto* ED = static_cast<EnumDecl*>(i);

    bool is_class_tagged = ED->isScopedUsingClassTag();
    if (is_class_tagged && !include_enum_class)
      continue;

    std::copy(ED->enumerator_begin(), ED->enumerator_end(),
              std::back_inserter(datamembers));
  }
  callback(datamembers.data(), datamembers.size());
}

TCppScope_t CppInterpWrapper::LookupDatamember(const char* name, TCppScope_t parent) {
  if (!name)
    return 0;

  clang::DeclContext* Within = 0;
  if (parent) {
    auto* D = (clang::Decl*)parent;
    Within = llvm::dyn_cast<clang::DeclContext>(D);
  }

  auto* ND = CppInternal::utils::Lookup::Named(&getSema(*this), name, Within);
  if (ND && ND != (clang::NamedDecl*)-1) {
    if (llvm::isa_and_nonnull<clang::FieldDecl>(ND)) {
      return (TCppScope_t)ND;
    }
  }

  return 0;
}

bool CppInterpWrapper::IsLambdaClass(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  if (auto* CXXRD = QT->getAsCXXRecordDecl()) {
    return CXXRD->isLambda();
  }
  return false;
}

TCppType_t CppInterpWrapper::GetVariableType(TCppScope_t var) {
  auto* D = static_cast<Decl*>(var);

  if (auto DD = llvm::dyn_cast_or_null<DeclaratorDecl>(D)) {
    QualType QT = DD->getType();

    // Check if the type is a typedef type
    if (QT->isTypedefNameType()) {
      return QT.getAsOpaquePtr();
    }

    // Else, return the canonical type
    QT = QT.getCanonicalType();
    return QT.getAsOpaquePtr();
  }

  if (auto* ECD = llvm::dyn_cast_or_null<EnumConstantDecl>(D))
    return ECD->getType().getAsOpaquePtr();

  return 0;
}

intptr_t GetVariableOffsetImpl(compat::Interpreter& I, CppInterpWrapper& Wrapper,
                              Decl* D, CXXRecordDecl* BaseCXXRD) {
  if (!D)
    return 0;

  auto& C = I.getSema().getASTContext();

  if (auto* FD = llvm::dyn_cast<FieldDecl>(D)) {
    clang::RecordDecl* FieldParentRecordDecl = FD->getParent();
    intptr_t offset = C.toCharUnitsFromBits(C.getFieldOffset(FD)).getQuantity();
    while (FieldParentRecordDecl->isAnonymousStructOrUnion()) {
      clang::RecordDecl* anon = FieldParentRecordDecl;
      FieldParentRecordDecl = llvm::dyn_cast<RecordDecl>(anon->getParent());
      for (auto F = FieldParentRecordDecl->field_begin();
           F != FieldParentRecordDecl->field_end(); ++F) {
        const auto* RT = F->getType()->getAs<RecordType>();
        if (!RT)
          continue;
        if (anon == RT->getDecl()) {
          FD = *F;
          break;
        }
      }
      offset += C.toCharUnitsFromBits(C.getFieldOffset(FD)).getQuantity();
    }
    if (BaseCXXRD && BaseCXXRD != FieldParentRecordDecl->getCanonicalDecl()) {
      // FieldDecl FD belongs to some class C, but the base class BaseCXXRD is
      // not C. That means BaseCXXRD derives from C. Offset needs to be
      // calculated for Derived class

      // Depth first Search is performed to the class that declares FD from
      // the base class
      std::vector<CXXRecordDecl*> stack;
      std::map<CXXRecordDecl*, CXXRecordDecl*> direction;
      stack.push_back(BaseCXXRD);
      while (!stack.empty()) {
        CXXRecordDecl* RD = stack.back();
        stack.pop_back();
        size_t num_bases = Wrapper.GetNumBases(RD);
        bool flag = false;
        for (size_t i = 0; i < num_bases; i++) {
          auto* CRD = static_cast<CXXRecordDecl*>(Wrapper.GetBaseClass(RD, i));
          direction[CRD] = RD;
          if (CRD == FieldParentRecordDecl) {
            flag = true;
            break;
          }
          stack.push_back(CRD);
        }
        if (flag)
          break;
      }
      if (auto* RD = llvm::dyn_cast<CXXRecordDecl>(FieldParentRecordDecl)) {
        // add in the offsets for the (multi level) base classes
        RD = RD->getCanonicalDecl();
        while (BaseCXXRD != RD) {
          CXXRecordDecl* Parent = direction.at(RD);
          offset +=
              C.getASTRecordLayout(Parent).getBaseClassOffset(RD).getQuantity();
          RD = Parent;
        }
      } else {
        assert(false && "Unreachable");
      }
    }
    return offset;
  }

  if (auto* VD = llvm::dyn_cast<VarDecl>(D)) {
    auto GD = GlobalDecl(VD);
    std::string mangledName;
    compat::maybeMangleDeclName(GD, mangledName);
    void* address = llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(
        mangledName.c_str());

    if (!address)
      address = I.getAddressOfGlobal(GD);
    if (!address) {
      if (!VD->hasInit()) {
        compat::SynthesizingCodeRAII RAII(&I);
        I.getCI()->getSema().InstantiateVariableDefinition(SourceLocation(), VD);
        VD = VD->getDefinition();
      }
      if (VD->hasInit() &&
          (VD->isConstexpr() || VD->getType().isConstQualified())) {
        if (const APValue* val = VD->evaluateValue()) {
          if (VD->getType()->isIntegralType(C)) {
            return (intptr_t)val->getInt().getRawData();
          }
        }
      }
    }
    if (!address) {
      auto Linkage = C.GetGVALinkageForVariable(VD);
      if (isDiscardableGVALinkage(Linkage))
        ForceCodeGen(VD, I);
    }
    auto VDAorErr = compat::getSymbolAddress(I, StringRef(mangledName));
    if (!VDAorErr) {
      llvm::logAllUnhandledErrors(VDAorErr.takeError(), llvm::errs(),
                                  "Failed to GetVariableOffset:");
      return 0;
    }
    return (intptr_t)jitTargetAddressToPointer<void*>(VDAorErr.get());
  }

  return 0;
}

intptr_t CppInterpWrapper::GetVariableOffset(TCppScope_t var, TCppScope_t parent) {
  auto* D = static_cast<Decl*>(var);
  auto* RD = llvm::dyn_cast_or_null<CXXRecordDecl>(static_cast<Decl*>(parent));
  return GetVariableOffsetImpl(getInterp(*this), *this, D, RD);
}

// Check if the Access Specifier of the variable matches the provided value.
bool CheckVariableAccess(TCppScope_t var, AccessSpecifier AS) {
  auto* D = (Decl*)var;
  return D->getAccess() == AS;
}

bool CppInterpWrapper::IsPublicVariable(TCppScope_t var) {
  return CheckVariableAccess(var, AccessSpecifier::AS_public);
}

bool CppInterpWrapper::IsProtectedVariable(TCppScope_t var) {
  return CheckVariableAccess(var, AccessSpecifier::AS_protected);
}

bool CppInterpWrapper::IsPrivateVariable(TCppScope_t var) {
  return CheckVariableAccess(var, AccessSpecifier::AS_private);
}

bool CppInterpWrapper::IsStaticVariable(TCppScope_t var) {
  auto* D = (Decl*)var;
  if (llvm::isa_and_nonnull<VarDecl>(D)) {
    return true;
  }

  return false;
}

bool CppInterpWrapper::IsConstVariable(TCppScope_t var) {
  auto* D = (clang::Decl*)var;

  if (auto* VD = llvm::dyn_cast_or_null<ValueDecl>(D)) {
    return VD->getType().isConstQualified();
  }

  return false;
}

bool CppInterpWrapper::IsRecordType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT->isRecordType();
}

bool CppInterpWrapper::IsPODType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);

  if (QT.isNull())
    return false;

  return QT.isPODType(getASTContext(*this));
}

bool CppInterpWrapper::IsPointerType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT->isPointerType();
}

TCppType_t CppInterpWrapper::GetPointeeType(TCppType_t type) {
  if (!IsPointerType(type))
    return nullptr;
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT->getPointeeType().getAsOpaquePtr();
}

bool CppInterpWrapper::IsReferenceType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT->isReferenceType();
}

ValueKind CppInterpWrapper::GetValueKind(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  if (QT->isRValueReferenceType())
    return ValueKind::RValue;
  if (QT->isLValueReferenceType())
    return ValueKind::LValue;
  return ValueKind::None;
}

TCppType_t CppInterpWrapper::GetPointerType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  return getASTContext(*this).getPointerType(QT).getAsOpaquePtr();
}

TCppType_t CppInterpWrapper::GetReferencedType(TCppType_t type, bool rvalue) {
  QualType QT = QualType::getFromOpaquePtr(type);
  if (rvalue)
    return getASTContext(*this).getRValueReferenceType(QT).getAsOpaquePtr();
  return getASTContext(*this).getLValueReferenceType(QT).getAsOpaquePtr();
}

TCppType_t CppInterpWrapper::GetNonReferenceType(TCppType_t type) {
  if (!IsReferenceType(type))
    return nullptr;
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT.getNonReferenceType().getAsOpaquePtr();
}

TCppType_t CppInterpWrapper::GetUnderlyingType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);
  QT = QT->getCanonicalTypeUnqualified();

  // Recursively remove array dimensions
  while (QT->isArrayType())
    QT = QualType(QT->getArrayElementTypeNoTypeQual(), 0);

  // Recursively reduce pointer depth till we are left with a pointerless
  // type.
  for (auto PT = QT->getPointeeType(); !PT.isNull();
       PT = QT->getPointeeType()) {
    QT = PT;
  }
  QT = QT->getCanonicalTypeUnqualified();
  return QT.getAsOpaquePtr();
}

static std::string GetTypeAsStringImpl(TCppType_t var) {
  QualType QT = QualType::getFromOpaquePtr(var);
  // FIXME: Get the default printing policy from the ASTContext.
  PrintingPolicy Policy((LangOptions()));
  Policy.Bool = true;               // Print bool instead of _Bool.
  Policy.SuppressTagKeyword = true; // Do not print `class std::string`.
#if SUPPPRESS_ELABORATION_AVAILABLE
  Policy.SuppressElaboration = true;
#endif
  Policy.FullyQualifiedName = true;
  return QT.getAsString(Policy);
}

void CppInterpWrapper::GetTypeAsString(TCppType_t type, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetTypeAsStringImpl(type).c_str());
}

TCppType_t CppInterpWrapper::GetCanonicalType(TCppType_t type) {
  if (!type)
    return 0;
  QualType QT = QualType::getFromOpaquePtr(type);
  return QT.getCanonicalType().getAsOpaquePtr();
}

bool CppInterpWrapper::HasTypeQualifier(TCppType_t type, QualKind qual) {
  if (!type)
    return false;

  QualType QT = QualType::getFromOpaquePtr(type);
  if (qual & QualKind::Const) {
    if (!QT.isConstQualified())
      return false;
  }
  if (qual & QualKind::Volatile) {
    if (!QT.isVolatileQualified())
      return false;
  }
  if (qual & QualKind::Restrict) {
    if (!QT.isRestrictQualified())
      return false;
  }
  return true;
}

TCppType_t CppInterpWrapper::RemoveTypeQualifier(TCppType_t type, QualKind qual) {
  if (!type)
    return type;

  auto QT = QualType(QualType::getFromOpaquePtr(type));
  if (qual & QualKind::Const)
    QT.removeLocalConst();
  if (qual & QualKind::Volatile)
    QT.removeLocalVolatile();
  if (qual & QualKind::Restrict)
    QT.removeLocalRestrict();
  return QT.getAsOpaquePtr();
}

TCppType_t CppInterpWrapper::AddTypeQualifier(TCppType_t type, QualKind qual) {
  if (!type)
    return type;

  auto QT = QualType(QualType::getFromOpaquePtr(type));
  if (qual & QualKind::Const) {
    if (!QT.isConstQualified())
      QT.addConst();
  }
  if (qual & QualKind::Volatile) {
    if (!QT.isVolatileQualified())
      QT.addVolatile();
  }
  if (qual & QualKind::Restrict) {
    if (!QT.isRestrictQualified())
      QT.addRestrict();
  }
  return QT.getAsOpaquePtr();
}

// Internal functions that are not needed outside the library are
// encompassed in an anonymous namespace as follows. This function converts
// from a string to the actual type. It is used in the GetType() function.
namespace {
static QualType findBuiltinType(llvm::StringRef typeName, ASTContext& Context) {
  bool issigned = false;
  bool isunsigned = false;
  if (typeName.starts_with("signed ")) {
    issigned = true;
    typeName = StringRef(typeName.data() + 7, typeName.size() - 7);
  }
  if (!issigned && typeName.starts_with("unsigned ")) {
    isunsigned = true;
    typeName = StringRef(typeName.data() + 9, typeName.size() - 9);
  }
  if (typeName == "char") {
    if (isunsigned)
      return Context.UnsignedCharTy;
    return Context.SignedCharTy;
  }
  if (typeName == "short") {
    if (isunsigned)
      return Context.UnsignedShortTy;
    return Context.ShortTy;
  }
  if (typeName == "int") {
    if (isunsigned)
      return Context.UnsignedIntTy;
    return Context.IntTy;
  }
  if (typeName == "long") {
    if (isunsigned)
      return Context.UnsignedLongTy;
    return Context.LongTy;
  }
  if (typeName == "long long") {
    if (isunsigned)
      return Context.UnsignedLongLongTy;
    return Context.LongLongTy;
  }
  if (!issigned && !isunsigned) {
    if (typeName == "bool")
      return Context.BoolTy;
    if (typeName == "float")
      return Context.FloatTy;
    if (typeName == "double")
      return Context.DoubleTy;
    if (typeName == "long double")
      return Context.LongDoubleTy;

    if (typeName == "wchar_t")
      return Context.WCharTy;
    if (typeName == "char16_t")
      return Context.Char16Ty;
    if (typeName == "char32_t")
      return Context.Char32Ty;
  }
  /* Missing
 CanQualType WideCharTy; // Same as WCharTy in C++, integer type in C99.
 CanQualType WIntTy;   // [C99 7.24.1], integer type unchanged by default
 promotions.
   */
  return QualType();
}
} // namespace

TCppType_t CppInterpWrapper::GetType(const char* name) {
  if (!name)
    return (TCppType_t)0;

  std::string name_str(name);
  QualType builtin = findBuiltinType(name_str, getASTContext(*this));
  if (!builtin.isNull())
    return builtin.getAsOpaquePtr();

  auto* D = (Decl*)GetNamed(name_str.c_str(), /* Within= */ 0);
  if (auto* TD = llvm::dyn_cast_or_null<TypeDecl>(D)) {
    return QualType(TD->getTypeForDecl(), 0).getAsOpaquePtr();
  }

  return (TCppType_t)0;
}

TCppType_t CppInterpWrapper::GetComplexType(TCppType_t type) {
  QualType QT = QualType::getFromOpaquePtr(type);

  return getASTContext(*this).getComplexType(QT).getAsOpaquePtr();
}

TCppType_t CppInterpWrapper::GetTypeFromScope(TCppScope_t klass) {
  if (!klass)
    return 0;

  auto* D = (Decl*)klass;
  ASTContext& C = getASTContext(*this);

  if (ValueDecl* VD = dyn_cast<ValueDecl>(D))
    return VD->getType().getAsOpaquePtr();

  return C.getTypeDeclType(cast<TypeDecl>(D)).getAsOpaquePtr();
}

// Internal functions that are not needed outside the library are
// encompassed in an anonymous namespace as follows.
namespace {
static unsigned long long gWrapperSerial = 0LL;

enum EReferenceType { kNotReference, kLValueReference, kRValueReference };

// Start of JitCall Helper Functions

#define DEBUG_TYPE "jitcall"

// FIXME: Use that routine throughout CallFunc's port in places such as
// make_narg_call.
inline void indent(std::ostringstream& buf, int indent_level) {
  static const std::string kIndentString("   ");
  for (int i = 0; i < indent_level; ++i)
    buf << kIndentString;
}

void* compile_wrapper(compat::Interpreter& I, const std::string& wrapper_name,
                      const std::string& wrapper,
                      bool withAccessControl = true) {
  LLVM_DEBUG(dbgs() << "Compiling '" << wrapper_name << "'\n");
  return I.compileFunction(wrapper_name, wrapper, false /*ifUnique*/,
                           withAccessControl);
}

void get_type_as_string(QualType QT, std::string& type_name, ASTContext& C,
                        PrintingPolicy Policy) {
  // TODO: Implement cling desugaring from utils::AST
  //       cling::utils::Transform::GetPartiallyDesugaredType()
  if (!QT->isTypedefNameType() || QT->isBuiltinType())
    QT = QT.getDesugaredType(C);
#if SUPPPRESS_ELABORATION_AVAILABLE
  Policy.SuppressElaboration = true;
#endif
  Policy.SuppressTagKeyword = !QT->isEnumeralType();
  Policy.FullyQualifiedName = true;
  Policy.UsePreferredNames = false;
  QT.getAsStringInternal(type_name, Policy);
}

static void GetDeclName(const clang::Decl* D, ASTContext& Context,
                        std::string& name) {
  // Helper to extract a fully qualified name from a Decl
  PrintingPolicy Policy(Context.getPrintingPolicy());
  Policy.SuppressTagKeyword = true;
  Policy.SuppressUnwrittenScope = true;
  Policy.Print_Canonical_Types = true;
  if (const TypeDecl* TD = dyn_cast<TypeDecl>(D)) {
    // This is a class, struct, or union member.
    QualType QT;
    if (const TypedefDecl* Typedef = dyn_cast<const TypedefDecl>(TD)) {
      // Handle the typedefs to anonymous types.
      QT = Typedef->getTypeSourceInfo()->getType();
    } else
      QT = {TD->getTypeForDecl(), 0};
    get_type_as_string(QT, name, Context, Policy);
  } else if (const NamedDecl* ND = dyn_cast<NamedDecl>(D)) {
    // This is a namespace member.
    raw_string_ostream stream(name);
    ND->getNameForDiagnostic(stream, Policy, /*Qualified=*/true);
    stream.flush();
  }
}

void collect_type_info(const FunctionDecl* FD, QualType& QT,
                       std::ostringstream& typedefbuf,
                       std::ostringstream& callbuf, std::string& type_name,
                       EReferenceType& refType, bool& isPointer,
                       int indent_level, bool forArgument) {
  //
  //  Collect information about the type of a function parameter
  //  needed for building the wrapper function.
  //
  ASTContext& C = FD->getASTContext();
  PrintingPolicy Policy(C.getPrintingPolicy());
#if SUPPPRESS_ELABORATION_AVAILABLE
  Policy.SuppressElaboration = true;
#endif
  refType = kNotReference;
  if (QT->isRecordType()) {
    if (forArgument) {
      get_type_as_string(QT, type_name, C, Policy);
      return;
    }
    if (auto* CXXRD = QT->getAsCXXRecordDecl()) {
      if (CXXRD->isLambda()) {
        std::string fn_name;
        llvm::raw_string_ostream stream(fn_name);
        Policy.FullyQualifiedName = true;
        Policy.SuppressUnwrittenScope = true;
        FD->getNameForDiagnostic(stream, Policy,
                                 /*Qualified=*/false);
        type_name = "__internal_CppInterOp::function<decltype(" + fn_name +
                    ")>::result_type";
        return;
      }
    }
  }
  if (QT->isFunctionPointerType()) {
    std::string fp_typedef_name;
    {
      std::ostringstream nm;
      nm << "FP" << gWrapperSerial++;
      type_name = nm.str();
      raw_string_ostream OS(fp_typedef_name);
      QT.print(OS, Policy, type_name);
      OS.flush();
    }

    indent(typedefbuf, indent_level);

    typedefbuf << "typedef " << fp_typedef_name << ";\n";
    return;
  } else if (QT->isMemberPointerType()) {
    std::string mp_typedef_name;
    {
      std::ostringstream nm;
      nm << "MP" << gWrapperSerial++;
      type_name = nm.str();
      raw_string_ostream OS(mp_typedef_name);
      QT.print(OS, Policy, type_name);
      OS.flush();
    }

    indent(typedefbuf, indent_level);

    typedefbuf << "typedef " << mp_typedef_name << ";\n";
    return;
  } else if (QT->isPointerType()) {
    isPointer = true;
    QT = cast<clang::PointerType>(QT.getCanonicalType())->getPointeeType();
  } else if (QT->isReferenceType()) {
    if (QT->isRValueReferenceType())
      refType = kRValueReference;
    else
      refType = kLValueReference;
    QT = cast<ReferenceType>(QT.getCanonicalType())->getPointeeType();
  }
  // Fall through for the array type to deal with reference/pointer ro array
  // type.
  if (QT->isArrayType()) {
    std::string ar_typedef_name;
    {
      std::ostringstream ar;
      ar << "AR" << gWrapperSerial++;
      type_name = ar.str();
      raw_string_ostream OS(ar_typedef_name);
      QT.print(OS, Policy, type_name);
      OS.flush();
    }
    indent(typedefbuf, indent_level);
    typedefbuf << "typedef " << ar_typedef_name << ";\n";
    return;
  }
  get_type_as_string(QT, type_name, C, Policy);
}

void make_narg_ctor(const FunctionDecl* FD, const unsigned N,
                    std::ostringstream& typedefbuf, std::ostringstream& callbuf,
                    const std::string& class_name, int indent_level,
                    bool array = false) {
  // Make a code string that follows this pattern:
  //
  // ClassName(args...)
  //    OR
  // ClassName[nary] // array of objects
  //

  if (array)
    callbuf << class_name << "[nary]";
  else
    callbuf << class_name;

  // We cannot pass initialization parameters if we call array new
  if (N && !array) {
    callbuf << "(";
    for (unsigned i = 0U; i < N; ++i) {
      const ParmVarDecl* PVD = FD->getParamDecl(i);
      QualType Ty = PVD->getType();
      QualType QT = Ty.getCanonicalType();
      std::string type_name;
      EReferenceType refType = kNotReference;
      bool isPointer = false;
      collect_type_info(FD, QT, typedefbuf, callbuf, type_name, refType,
                        isPointer, indent_level, true);
      if (i) {
        callbuf << ',';
        if (i % 2) {
          callbuf << ' ';
        } else {
          callbuf << "\n";
          indent(callbuf, indent_level);
        }
      }
      if (refType != kNotReference) {
        callbuf << "(" << type_name.c_str()
                << (refType == kLValueReference ? "&" : "&&") << ")*("
                << type_name.c_str() << "*)args[" << i << "]";
      } else if (isPointer) {
        callbuf << "*(" << type_name.c_str() << "**)args[" << i << "]";
      } else {
        callbuf << "*(" << type_name.c_str() << "*)args[" << i << "]";
      }
    }
    callbuf << ")";
  }
  // This can be zero or default-initialized
  else if (const auto* CD = dyn_cast<CXXConstructorDecl>(FD);
           CD && CD->isDefaultConstructor() && !array) {
    callbuf << "()";
  }
}

const DeclContext* get_non_transparent_decl_context(const FunctionDecl* FD) {
  auto* DC = FD->getDeclContext();
  while (DC->isTransparentContext()) {
    DC = DC->getParent();
    assert(DC && "All transparent contexts should have a parent!");
  }
  return DC;
}

void make_narg_call(compat::Interpreter& I, const FunctionDecl* FD, const std::string& return_type,
                    const unsigned N, std::ostringstream& typedefbuf,
                    std::ostringstream& callbuf, const std::string& class_name,
                    int indent_level) {
  //
  // Make a code string that follows this pattern:
  //
  // ((<class>*)obj)-><method>(*(<arg-i-type>*)args[i], ...)
  //

  // Sometimes it's necessary that we cast the function we want to call
  // first to its explicit function type before calling it. This is supposed
  // to prevent that we accidentally ending up in a function that is not
  // the one we're supposed to call here (e.g. because the C++ function
  // lookup decides to take another function that better fits). This method
  // has some problems, e.g. when we call a function with default arguments
  // and we don't provide all arguments, we would fail with this pattern.
  // Same applies with member methods which seem to cause parse failures
  // even when we supply the object parameter. Therefore we only use it in
  // cases where we know it works and set this variable to true when we do.

  // true if not a overloaded operators or the overloaded operator is call
  // operator
  bool op_flag = !FD->isOverloadedOperator() ||
                 FD->getOverloadedOperator() == clang::OO_Call;

  bool ShouldCastFunction = !isa<CXXMethodDecl>(FD) &&
                            N == FD->getNumParams() && op_flag &&
                            !FD->isTemplateInstantiation();
  if (ShouldCastFunction) {
    callbuf << "(";
    callbuf << "(";
    callbuf << return_type << " (&)";
    {
      callbuf << "(";
      for (unsigned i = 0U; i < N; ++i) {
        if (i) {
          callbuf << ',';
          if (i % 2) {
            callbuf << ' ';
          } else {
            callbuf << "\n";
            indent(callbuf, indent_level + 1);
          }
        }
        const ParmVarDecl* PVD = FD->getParamDecl(i);
        QualType Ty = PVD->getType();
        QualType QT = Ty.getCanonicalType();
        std::string arg_type;
        ASTContext& C = FD->getASTContext();
        get_type_as_string(QT, arg_type, C, C.getPrintingPolicy());
        callbuf << arg_type;
      }
      if (FD->isVariadic())
        callbuf << ", ...";
      callbuf << ")";
    }

    callbuf << ")";
  }

  if (const CXXMethodDecl* MD = dyn_cast<CXXMethodDecl>(FD)) {
    // This is a class, struct, or union member.
    if (MD->isConst())
      callbuf << "((const " << class_name << "*)obj)->";
    else
      callbuf << "((" << class_name << "*)obj)->";

    if (op_flag)
      callbuf << class_name << "::";
  } else if (isa<NamedDecl>(get_non_transparent_decl_context(FD))) {
    // This is a namespace member.
    if (op_flag || N <= 1)
      callbuf << class_name << "::";
  }
  //   callbuf << fMethod->Name() << "(";
  {
    std::string name;
    {
      std::string complete_name;
      llvm::raw_string_ostream stream(complete_name);
      PrintingPolicy PP = FD->getASTContext().getPrintingPolicy();
      PP.FullyQualifiedName = true;
      PP.SuppressUnwrittenScope = true;
#if SUPPPRESS_ELABORATION_AVAILABLE
      PP.SuppressElaboration = true;
#endif
      FD->getNameForDiagnostic(stream, PP,
                               /*Qualified=*/false);
      name = complete_name;

      // If a template has consecutive parameter packs, then it is impossible to
      // use the explicit name in the wrapper, since the type deduction is what
      // determines the split of the packs. Instead, we'll revert to the
      // non-templated function name and hope that the type casts in the wrapper
      // will suffice.
      std::string simple_name = FD->getNameAsString();
      if (FD->isTemplateInstantiation() && FD->getPrimaryTemplate()) {
        const FunctionTemplateDecl* FTDecl =
            llvm::dyn_cast<FunctionTemplateDecl>(FD->getPrimaryTemplate());
        if (FTDecl) {
          auto* templateParms = FTDecl->getTemplateParameters();
          int numPacks = 0;
          for (size_t iParam = 0, nParams = templateParms->size();
               iParam < nParams; ++iParam) {
            if (templateParms->getParam(iParam)->isTemplateParameterPack())
              numPacks += 1;
            else
              numPacks = 0;
          }
          if (numPacks > 1) {
            name = simple_name;
          }
        }
      }
      if (FD->isOverloadedOperator())
        name = simple_name;
    }
    if (op_flag || N <= 1)
      callbuf << name;
  }
  if (ShouldCastFunction)
    callbuf << ")";

  callbuf << "(";
  for (unsigned i = 0U; i < N; ++i) {
    const ParmVarDecl* PVD = FD->getParamDecl(i);
    QualType Ty = PVD->getType();
    QualType QT = Ty.getCanonicalType();
    std::string type_name;
    EReferenceType refType = kNotReference;
    bool isPointer = false;
    collect_type_info(FD, QT, typedefbuf, callbuf, type_name, refType,
                      isPointer, indent_level, true);

    if (i) {
      if (op_flag) {
        callbuf << ", ";
      } else {
        callbuf << ' '
                << clang::getOperatorSpelling(FD->getOverloadedOperator())
                << ' ';
      }
    }

    CXXRecordDecl* rtdecl = QT->getAsCXXRecordDecl();
    if (refType != kNotReference) {
      callbuf << "(" << type_name.c_str()
              << (refType == kLValueReference ? "&" : "&&") << ")*("
              << type_name.c_str() << "*)args[" << i << "]";
    } else if (isPointer) {
      callbuf << "*(" << type_name.c_str() << "**)args[" << i << "]";
    } else if (rtdecl &&
               (rtdecl->hasTrivialCopyConstructor() &&
                !rtdecl->hasSimpleCopyConstructor()) &&
               rtdecl->hasMoveConstructor()) {
      // By-value construction; this may either copy or move, but there is no
      // information here in terms of intent. Thus, simply assume that the
      // intent is to move if there is no viable copy constructor (ie. if the
      // code would otherwise fail to even compile). There does not appear to be
      // a simple way of determining whether a viable copy constructor exists,
      // so check for the most common case: the trivial one, but not uniquely
      // available, while there is a move constructor.

      // include utility header if not already included for std::move
      ASTContext& MnAC = FD->getASTContext();
      DeclarationName DMove = &MnAC.Idents.get("move");
      auto result = I.getCI()->getSema().getStdNamespace()->lookup(DMove);
      if (result.empty())
        I.declare("#include <utility>");

      // move construction as needed for classes (note that this is implicit)
      callbuf << "std::move(*(" << type_name.c_str() << "*)args[" << i << "])";
    } else {
      // pointer falls back to non-pointer case; the argument preserves
      // the "pointerness" (i.e. doesn't reference the value).
      callbuf << "*(" << type_name.c_str() << "*)args[" << i << "]";
    }
  }
  callbuf << ")";
}

void make_narg_ctor_with_return(const FunctionDecl* FD, const unsigned N,
                                const std::string& class_name,
                                std::ostringstream& buf, int indent_level) {
  // Make a code string that follows this pattern:
  //
  // Array new if nary has been passed, and nargs is 0 (must be default ctor)
  // if (nary) {
  //    (*(ClassName**)ret) = (obj) ? new (*(ClassName**)ret) ClassName[nary] :
  //    new ClassName[nary];
  //   }
  // else {
  //    (*(ClassName**)ret) = (obj) ? new (*(ClassName**)ret) ClassName(args...)
  //    : new ClassName(args...);
  //   }
  {
    std::ostringstream typedefbuf;
    std::ostringstream callbuf;
    //
    //  Write the return value assignment part.
    //
    indent(callbuf, indent_level);
    const auto* CD = dyn_cast<CXXConstructorDecl>(FD);

    // Activate this block only if array new is possible
    // if (nary) {
    //    (*(ClassName**)ret) = (obj) ? new (*(ClassName**)ret) ClassName[nary]
    //    : new ClassName[nary];
    //   }
    // else {
    if (CD->isDefaultConstructor()) {
      callbuf << "if (nary > 1) {\n";
      indent(callbuf, indent_level);
      callbuf << "(*(" << class_name << "**)ret) = ";
      callbuf << "(is_arena) ? new (*(" << class_name << "**)ret) ";
      make_narg_ctor(FD, N, typedefbuf, callbuf, class_name, indent_level,
                     true);

      callbuf << ": new ";
      //
      //  Write the actual expression.
      //
      make_narg_ctor(FD, N, typedefbuf, callbuf, class_name, indent_level,
                     true);
      //
      //  End the new expression statement.
      //
      callbuf << ";\n";
      indent(callbuf, indent_level);
      callbuf << "}\n";
      callbuf << "else {\n";
    }

    // Standard branch:
    // (*(ClassName**)ret) = (obj) ? new (*(ClassName**)ret) ClassName(args...)
    // : new ClassName(args...);
    indent(callbuf, indent_level);
    callbuf << "(*(" << class_name << "**)ret) = ";
    callbuf << "(is_arena) ? new (*(" << class_name << "**)ret) ";
    make_narg_ctor(FD, N, typedefbuf, callbuf, class_name, indent_level);

    callbuf << ": new ";
    //
    //  Write the actual expression.
    //
    make_narg_ctor(FD, N, typedefbuf, callbuf, class_name, indent_level);
    //
    //  End the new expression statement.
    //
    callbuf << ";\n";
    indent(callbuf, --indent_level);
    if (CD->isDefaultConstructor())
      callbuf << "}\n";

    //
    //  Output the whole new expression and return statement.
    //
    buf << typedefbuf.str() << callbuf.str();
  }
}

void make_narg_call_with_return(compat::Interpreter& I, const FunctionDecl* FD,
                                const unsigned N, const std::string& class_name,
                                std::ostringstream& buf, int indent_level) {
  // Make a code string that follows this pattern:
  //
  // if (ret) {
  //    new (ret) (return_type) ((class_name*)obj)->func(args...);
  // }
  // else {
  //    (void)(((class_name*)obj)->func(args...));
  // }
  //
  if (const CXXConstructorDecl* CD = dyn_cast<CXXConstructorDecl>(FD)) {
    if (N <= 1 && llvm::isa<UsingShadowDecl>(FD)) {
      auto SpecMemKind = I.getCI()->getSema().getSpecialMember(CD);
      if ((N == 0 && SpecMemKind == CXXSpecialMemberKind::DefaultConstructor) ||
          (N == 1 && (SpecMemKind == CXXSpecialMemberKind::CopyConstructor ||
                      SpecMemKind == CXXSpecialMemberKind::MoveConstructor))) {
        // Using declarations cannot inject special members; do not call
        // them as such. This might happen by using `Base(Base&, int = 12)`,
        // which is fine to be called as `Derived d(someBase, 42)` but not
        // as copy constructor of `Derived`.
        return;
      }
    }
    make_narg_ctor_with_return(FD, N, class_name, buf, indent_level);
    return;
  }
  QualType QT = FD->getReturnType();
  if (QT->isVoidType()) {
    std::ostringstream typedefbuf;
    std::ostringstream callbuf;
    indent(callbuf, indent_level);
    make_narg_call(I, FD, "void", N, typedefbuf, callbuf, class_name,
                   indent_level);
    callbuf << ";\n";
    indent(callbuf, indent_level);
    callbuf << "return;\n";
    buf << typedefbuf.str() << callbuf.str();
  } else {
    indent(buf, indent_level);

    std::string type_name;
    EReferenceType refType = kNotReference;
    bool isPointer = false;

    std::ostringstream typedefbuf;
    std::ostringstream callbuf;

    collect_type_info(FD, QT, typedefbuf, callbuf, type_name, refType,
                      isPointer, indent_level, false);

    buf << typedefbuf.str();

    buf << "if (ret) {\n";
    ++indent_level;
    {
      //
      //  Write the placement part of the placement new.
      //
      indent(callbuf, indent_level);
      callbuf << "new (ret) ";
      //
      //  Write the type part of the placement new.
      //
      callbuf << "(" << type_name.c_str();
      if (refType != kNotReference) {
        callbuf << "*) (&";
        type_name += "&";
      } else if (isPointer) {
        callbuf << "*) (";
        type_name += "*";
      } else {
        callbuf << ") (";
      }
      //
      //  Write the actual function call.
      //
      make_narg_call(I, FD, type_name, N, typedefbuf, callbuf, class_name,
                     indent_level);
      //
      //  End the placement new.
      //
      callbuf << ");\n";
      indent(callbuf, indent_level);
      callbuf << "return;\n";
      //
      //  Output the whole placement new expression and return statement.
      //
      buf << typedefbuf.str() << callbuf.str();
    }
    --indent_level;
    indent(buf, indent_level);
    buf << "}\n";
    indent(buf, indent_level);
    buf << "else {\n";
    ++indent_level;
    {
      std::ostringstream typedefbuf;
      std::ostringstream callbuf;
      indent(callbuf, indent_level);
      callbuf << "(void)(";
      make_narg_call(I, FD, type_name, N, typedefbuf, callbuf, class_name,
                     indent_level);
      callbuf << ");\n";
      indent(callbuf, indent_level);
      callbuf << "return;\n";
      buf << typedefbuf.str() << callbuf.str();
    }
    --indent_level;
    indent(buf, indent_level);
    buf << "}\n";
  }
}

int get_wrapper_code(compat::Interpreter& I, const FunctionDecl* FD,
                     std::string& wrapper_name, std::string& wrapper) {
  assert(FD && "generate_wrapper called without a function decl!");
  ASTContext& Context = FD->getASTContext();
  //
  //  Get the class or namespace name.
  //
  std::string class_name;
  const clang::DeclContext* DC = get_non_transparent_decl_context(FD);
  GetDeclName(cast<Decl>(DC), Context, class_name);
  //
  //  Check to make sure that we can
  //  instantiate and codegen this function.
  //
  bool needInstantiation = false;
  const FunctionDecl* Definition = 0;
  compat::SynthesizingCodeRAII RAII(&I);
  if (!FD->isDefined(Definition)) {
    FunctionDecl::TemplatedKind TK = FD->getTemplatedKind();
    switch (TK) {
    case FunctionDecl::TK_NonTemplate: {
      // Ordinary function, not a template specialization.
      // Note: This might be ok, the body might be defined
      //       in a library, and all we have seen is the
      //       header file.
      // llvm::errs() << "TClingCallFunc::make_wrapper" << ":" <<
      //      "Cannot make wrapper for a function which is "
      //      "declared but not defined!";
      // return 0;
    } break;
    case FunctionDecl::TK_FunctionTemplate: {
      // This decl is actually a function template,
      // not a function at all.
      llvm::errs() << "TClingCallFunc::make_wrapper"
                   << ":"
                   << "Cannot make wrapper for a function template!";
      return 0;
    } break;
    case FunctionDecl::TK_MemberSpecialization: {
      // This function is the result of instantiating an ordinary
      // member function of a class template, or of instantiating
      // an ordinary member function of a class member of a class
      // template, or of specializing a member function template
      // of a class template, or of specializing a member function
      // template of a class member of a class template.
      if (!FD->isTemplateInstantiation()) {
        // We are either TSK_Undeclared or
        // TSK_ExplicitSpecialization.
        // Note: This might be ok, the body might be defined
        //       in a library, and all we have seen is the
        //       header file.
        // llvm::errs() << "TClingCallFunc::make_wrapper" << ":" <<
        //      "Cannot make wrapper for a function template "
        //      "explicit specialization which is declared "
        //      "but not defined!";
        // return 0;
        break;
      }
      const FunctionDecl* Pattern = FD->getTemplateInstantiationPattern();
      if (!Pattern) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a member function "
                        "instantiation with no pattern!";
        return 0;
      }
      FunctionDecl::TemplatedKind PTK = Pattern->getTemplatedKind();
      TemplateSpecializationKind PTSK =
          Pattern->getTemplateSpecializationKind();
      if (
          // The pattern is an ordinary member function.
          (PTK == FunctionDecl::TK_NonTemplate) ||
          // The pattern is an explicit specialization, and
          // so is not a template.
          ((PTK != FunctionDecl::TK_FunctionTemplate) &&
           ((PTSK == TSK_Undeclared) ||
            (PTSK == TSK_ExplicitSpecialization)))) {
        // Note: This might be ok, the body might be defined
        //       in a library, and all we have seen is the
        //       header file.
        break;
      } else if (!Pattern->hasBody()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a member function "
                        "instantiation with no body!";
        return 0;
      }
      if (FD->isImplicitlyInstantiable()) {
        needInstantiation = true;
      }
    } break;
    case FunctionDecl::TK_FunctionTemplateSpecialization: {
      // This function is the result of instantiating a function
      // template or possibly an explicit specialization of a
      // function template.  Could be a namespace scope function or a
      // member function.
      if (!FD->isTemplateInstantiation()) {
        // We are either TSK_Undeclared or
        // TSK_ExplicitSpecialization.
        // Note: This might be ok, the body might be defined
        //       in a library, and all we have seen is the
        //       header file.
        // llvm::errs() << "TClingCallFunc::make_wrapper" << ":" <<
        //      "Cannot make wrapper for a function template "
        //      "explicit specialization which is declared "
        //      "but not defined!";
        // return 0;
        break;
      }
      const FunctionDecl* Pattern = FD->getTemplateInstantiationPattern();
      if (!Pattern) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a function template"
                        "instantiation with no pattern!";
        return 0;
      }
      FunctionDecl::TemplatedKind PTK = Pattern->getTemplatedKind();
      TemplateSpecializationKind PTSK =
          Pattern->getTemplateSpecializationKind();
      if (
          // The pattern is an ordinary member function.
          (PTK == FunctionDecl::TK_NonTemplate) ||
          // The pattern is an explicit specialization, and
          // so is not a template.
          ((PTK != FunctionDecl::TK_FunctionTemplate) &&
           ((PTSK == TSK_Undeclared) ||
            (PTSK == TSK_ExplicitSpecialization)))) {
        // Note: This might be ok, the body might be defined
        //       in a library, and all we have seen is the
        //       header file.
        break;
      }
      if (!FD->isDefined()) {
        if (!Pattern->hasBody()) {
          llvm::errs() << "TClingCallFunc::make_wrapper"
                       << ":"
                       << "Cannot make wrapper for a function template "
                       << "instantiation with no body!";
          return 0;
        }
        if (FD->isImplicitlyInstantiable()) {
          needInstantiation = true;
        }
      }
    } break;
    case FunctionDecl::TK_DependentFunctionTemplateSpecialization: {
      // This function is the result of instantiating or
      // specializing a  member function of a class template,
      // or a member function of a class member of a class template,
      // or a member function template of a class template, or a
      // member function template of a class member of a class
      // template where at least some part of the function is
      // dependent on a template argument.
      if (!FD->isTemplateInstantiation()) {
        // We are either TSK_Undeclared or
        // TSK_ExplicitSpecialization.
        // Note: This might be ok, the body might be defined
        //       in a library, and all we have seen is the
        //       header file.
        // llvm::errs() << "TClingCallFunc::make_wrapper" << ":" <<
        //      "Cannot make wrapper for a dependent function "
        //      "template explicit specialization which is declared "
        //      "but not defined!";
        // return 0;
        break;
      }
      const FunctionDecl* Pattern = FD->getTemplateInstantiationPattern();
      if (!Pattern) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a dependent function template"
                        "instantiation with no pattern!";
        return 0;
      }
      FunctionDecl::TemplatedKind PTK = Pattern->getTemplatedKind();
      TemplateSpecializationKind PTSK =
          Pattern->getTemplateSpecializationKind();
      if (
          // The pattern is an ordinary member function.
          (PTK == FunctionDecl::TK_NonTemplate) ||
          // The pattern is an explicit specialization, and
          // so is not a template.
          ((PTK != FunctionDecl::TK_FunctionTemplate) &&
           ((PTSK == TSK_Undeclared) ||
            (PTSK == TSK_ExplicitSpecialization)))) {
        // Note: This might be ok, the body might be defined
        //       in a library, and all we have seen is the
        //       header file.
        break;
      }
      if (!Pattern->hasBody()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a dependent function template"
                        "instantiation with no body!";
        return 0;
      }
      if (FD->isImplicitlyInstantiable()) {
        needInstantiation = true;
      }
    } break;
    default: {
      // Will only happen if clang implementation changes.
      // Protect ourselves in case that happens.
      llvm::errs() << "TClingCallFunc::make_wrapper"
                   << ":"
                   << "Unhandled template kind!";
      return 0;
    } break;
    }
    // We do not set needInstantiation to true in these cases:
    //
    // isInvalidDecl()
    // TSK_Undeclared
    // TSK_ExplicitInstantiationDefinition
    // TSK_ExplicitSpecialization && !getClassScopeSpecializationPattern()
    // TSK_ExplicitInstantiationDeclaration &&
    //    getTemplateInstantiationPattern() &&
    //    PatternDecl->hasBody() &&
    //    !PatternDecl->isInlined()
    //
    // Set it true in these cases:
    //
    // TSK_ImplicitInstantiation
    // TSK_ExplicitInstantiationDeclaration && (!getPatternDecl() ||
    //    !PatternDecl->hasBody() || PatternDecl->isInlined())
    //
  }
  if (needInstantiation) {
    clang::FunctionDecl* FDmod = const_cast<clang::FunctionDecl*>(FD);
    {
      compat::SynthesizingCodeRAII InstRAII(&I);
      I.getCI()->getSema().InstantiateFunctionDefinition(clang::SourceLocation(), FDmod,
                                                        /*Recursive=*/true,
                                                        /*DefinitionRequired=*/true);
    }

    if (!FD->isDefined(Definition)) {
      llvm::errs() << "TClingCallFunc::make_wrapper"
                   << ":"
                   << "Failed to force template instantiation!";
      return 0;
    }
  }
  if (Definition) {
    FunctionDecl::TemplatedKind TK = Definition->getTemplatedKind();
    switch (TK) {
    case FunctionDecl::TK_NonTemplate: {
      // Ordinary function, not a template specialization.
      if (Definition->isDeleted()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a deleted function!";
        return 0;
      } else if (Definition->isLateTemplateParsed()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a late template parsed "
                        "function!";
        return 0;
      }
      // else if (Definition->isDefaulted()) {
      //   // Might not have a body, but we can still use it.
      //}
      // else {
      //   // Has a body.
      //}
    } break;
    case FunctionDecl::TK_FunctionTemplate: {
      // This decl is actually a function template,
      // not a function at all.
      llvm::errs() << "TClingCallFunc::make_wrapper"
                   << ":"
                   << "Cannot make wrapper for a function template!";
      return 0;
    } break;
    case FunctionDecl::TK_MemberSpecialization: {
      // This function is the result of instantiating an ordinary
      // member function of a class template or of a member class
      // of a class template.
      if (Definition->isDeleted()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a deleted member function "
                        "of a specialization!";
        return 0;
      } else if (Definition->isLateTemplateParsed()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a late template parsed "
                        "member function of a specialization!";
        return 0;
      }
      // else if (Definition->isDefaulted()) {
      //   // Might not have a body, but we can still use it.
      //}
      // else {
      //   // Has a body.
      //}
    } break;
    case FunctionDecl::TK_FunctionTemplateSpecialization: {
      // This function is the result of instantiating a function
      // template or possibly an explicit specialization of a
      // function template.  Could be a namespace scope function or a
      // member function.
      if (Definition->isDeleted()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a deleted function "
                        "template specialization!";
        return 0;
      } else if (Definition->isLateTemplateParsed()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a late template parsed "
                        "function template specialization!";
        return 0;
      }
      // else if (Definition->isDefaulted()) {
      //   // Might not have a body, but we can still use it.
      //}
      // else {
      //   // Has a body.
      //}
    } break;
    case FunctionDecl::TK_DependentFunctionTemplateSpecialization: {
      // This function is the result of instantiating or
      // specializing a  member function of a class template,
      // or a member function of a class member of a class template,
      // or a member function template of a class template, or a
      // member function template of a class member of a class
      // template where at least some part of the function is
      // dependent on a template argument.
      if (Definition->isDeleted()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a deleted dependent function "
                        "template specialization!";
        return 0;
      } else if (Definition->isLateTemplateParsed()) {
        llvm::errs() << "TClingCallFunc::make_wrapper"
                     << ":"
                     << "Cannot make wrapper for a late template parsed "
                        "dependent function template specialization!";
        return 0;
      }
      // else if (Definition->isDefaulted()) {
      //   // Might not have a body, but we can still use it.
      //}
      // else {
      //   // Has a body.
      //}
    } break;
    default: {
      // Will only happen if clang implementation changes.
      // Protect ourselves in case that happens.
      llvm::errs() << "TClingCallFunc::make_wrapper"
                   << ":"
                   << "Unhandled template kind!";
      return 0;
    } break;
    }
  }
  unsigned min_args = FD->getMinRequiredArguments();
  unsigned num_params = FD->getNumParams();
  //
  //  Make the wrapper name.
  //
  {
    std::ostringstream buf;
    buf << "__jc";
    // const NamedDecl* ND = dyn_cast<NamedDecl>(FD);
    // std::string mn;
    // fInterp->maybeMangleDeclName(ND, mn);
    // buf << '_' << mn;
    buf << '_' << gWrapperSerial++;
    wrapper_name = buf.str();
  }
  //
  //  Write the wrapper code.
  // FIXME: this should be synthesized into the AST!
  //
  int indent_level = 0;
  std::ostringstream buf;
  buf << "#pragma clang diagnostic push\n"
         "#pragma clang diagnostic ignored \"-Wformat-security\"\n"
         "__attribute__((used)) "
         "__attribute__((annotate(\"__cling__ptrcheck(off)\")))\n"
         "extern \"C\" void ";
  buf << wrapper_name;
  if (isa<CXXConstructorDecl>(FD)) {
    buf << "(void* ret, unsigned long nary, unsigned long nargs, void** args, "
           "void* is_arena)\n"
           "{\n";
  } else
    buf << "(void* obj, unsigned long nargs, void** args, void* ret)\n"
           "{\n";

  ++indent_level;
  if (min_args == num_params) {
    // No parameters with defaults.
    make_narg_call_with_return(I, FD, num_params, class_name, buf,
                               indent_level);
  } else {
    // We need one function call clause compiled for every
    // possible number of arguments per call.
    for (unsigned N = min_args; N <= num_params; ++N) {
      indent(buf, indent_level);
      buf << "if (nargs == " << N << ") {\n";
      ++indent_level;
      make_narg_call_with_return(I, FD, N, class_name, buf, indent_level);
      --indent_level;
      indent(buf, indent_level);
      buf << "}\n";
    }
  }
  --indent_level;
  buf << "}\n"
         "#pragma clang diagnostic pop";
  wrapper = buf.str();
  return 1;
}

JitCall::GenericCall make_wrapper(compat::Interpreter& I,
                                  const FunctionDecl* FD) {
  static std::map<const FunctionDecl*, void*> gWrapperStore;

  auto R = gWrapperStore.find(FD);
  if (R != gWrapperStore.end())
    return (JitCall::GenericCall)R->second;

  std::string wrapper_name;
  std::string wrapper_code;

  if (get_wrapper_code(I, FD, wrapper_name, wrapper_code) == 0)
    return 0;

  //
  //   Compile the wrapper code.
  //
  bool withAccessControl = true;
  // We should be able to call private default constructors.
  if (auto Ctor = dyn_cast<CXXConstructorDecl>(FD))
    withAccessControl = !Ctor->isDefaultConstructor();
  void* wrapper =
      compile_wrapper(I, wrapper_name, wrapper_code, withAccessControl);
  if (wrapper) {
    gWrapperStore.insert(std::make_pair(FD, wrapper));
  } else {
    llvm::errs() << "TClingCallFunc::make_wrapper"
                 << ":"
                 << "Failed to compile\n"
                 << "==== SOURCE BEGIN ====\n"
                 << wrapper_code << "\n"
                 << "==== SOURCE END ====\n";
  }
  LLVM_DEBUG(dbgs() << "Compiled '" << (wrapper ? "" : "un")
                    << "successfully:\n"
                    << wrapper_code << "'\n");
  return (JitCall::GenericCall)wrapper;
}

// FIXME: Sink in the code duplication from get_wrapper_code.
static std::string PrepareStructorWrapper(const Decl* D,
                                          const char* wrapper_prefix,
                                          std::string& class_name) {
  ASTContext& Context = D->getASTContext();
  GetDeclName(D, Context, class_name);

  //
  //  Make the wrapper name.
  //
  std::string wrapper_name;
  {
    std::ostringstream buf;
    buf << wrapper_prefix;
    // const NamedDecl* ND = dyn_cast<NamedDecl>(FD);
    // string mn;
    // fInterp->maybeMangleDeclName(ND, mn);
    // buf << '_dtor_' << mn;
    buf << '_' << gWrapperSerial++;
    wrapper_name = buf.str();
  }

  return wrapper_name;
}
static std::string get_dtor_wrapper_code(const Decl* D, std::string& wrapper_name);
static JitCall::DestructorCall make_dtor_wrapper(compat::Interpreter& interp,
                                                 const Decl* D) {
  // Make a code string that follows this pattern:
  //
  // void
  // unique_wrapper_ddd(void* obj, unsigned long nary, int withFree)
  // {
  //    if (withFree) {
  //       if (!nary) {
  //          delete (ClassName*) obj;
  //       }
  //       else {
  //          delete[] (ClassName*) obj;
  //       }
  //    }
  //    else {
  //       typedef ClassName DtorName;
  //       if (!nary) {
  //          ((ClassName*)obj)->~DtorName();
  //       }
  //       else {
  //          for (unsigned long i = nary - 1; i > -1; --i) {
  //             (((ClassName*)obj)+i)->~DtorName();
  //          }
  //       }
  //    }
  // }
  //
  //--

  static std::map<const Decl*, void*> gDtorWrapperStore;

  auto I = gDtorWrapperStore.find(D);
  if (I != gDtorWrapperStore.end())
    return (JitCall::DestructorCall)I->second;

  std::string wrapper_name;
  std::string wrapper = get_dtor_wrapper_code(D, wrapper_name);

  //   Compile the wrapper code.
  //
  void* F = compile_wrapper(interp, wrapper_name, wrapper,
                            /*withAccessControl=*/false);
  if (F) {
    gDtorWrapperStore.insert(std::make_pair(D, F));
  } else {
    llvm::errs() << "make_dtor_wrapper"
                 << "Failed to compile\n"
                 << "==== SOURCE BEGIN ====\n"
                 << wrapper << "\n  ==== SOURCE END ====";
  }
  LLVM_DEBUG(dbgs() << "Compiled '" << (F ? "" : "un") << "successfully:\n"
                    << wrapper << "'\n");
  return (JitCall::DestructorCall)F;
}

static std::string get_dtor_wrapper_code(const Decl* D, std::string& wrapper_name) {
  //  Make the wrapper name.
  //
  std::string class_name;
  wrapper_name = PrepareStructorWrapper(D, "__dtor", class_name);
  //
  //  Write the wrapper code.
  //
  int indent_level = 0;
  std::ostringstream buf;
  buf << "__attribute__((used)) ";
  buf << "extern \"C\" void ";
  buf << wrapper_name;
  buf << "(void* obj, unsigned long nary, int withFree)\n";
  buf << "{\n";
  //    if (withFree) {
  //       if (!nary) {
  //          delete (ClassName*) obj;
  //       }
  //       else {
  //          delete[] (ClassName*) obj;
  //       }
  //    }
  ++indent_level;
  indent(buf, indent_level);
  buf << "if (withFree) {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "if (!nary) {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "delete (" << class_name << "*) obj;\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "}\n";
  indent(buf, indent_level);
  buf << "else {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "delete[] (" << class_name << "*) obj;\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "}\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "}\n";
  //    else {
  //       typedef ClassName Nm;
  //       if (!nary) {
  //          ((Nm*)obj)->~Nm();
  //       }
  //       else {
  //          for (unsigned long i = nary - 1; i > -1; --i) {
  //             (((Nm*)obj)+i)->~Nm();
  //          }
  //       }
  //    }
  indent(buf, indent_level);
  buf << "else {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "typedef " << class_name << " Nm;\n";
  buf << "if (!nary) {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "((Nm*)obj)->~Nm();\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "}\n";
  indent(buf, indent_level);
  buf << "else {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "do {\n";
  ++indent_level;
  indent(buf, indent_level);
  buf << "(((Nm*)obj)+(--nary))->~Nm();\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "} while (nary);\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "}\n";
  --indent_level;
  indent(buf, indent_level);
  buf << "}\n";
  // End wrapper.
  --indent_level;
  buf << "}\n";
  return buf.str();
}
#undef DEBUG_TYPE
} // namespace
  // End of JitCall Helper Functions

void CppInterpWrapper::MakeFunctionCallables(const TCppConstFunction_t* funcs, size_t size,
                                         CppCallback<void(const JitCall*, size_t)> callback) {
  if (!m_Interpreter || !funcs || size == 0) {
    if (callback) callback(nullptr, 0);
    return;
  }

  std::vector<JitCall> results;
  results.reserve(size);

  std::ostringstream combined_code;
  struct PendingWrapper {
    size_t index;
    const Decl* D;
    std::string name;
    JitCall::Kind kind;
  };
  std::vector<PendingWrapper> pending;

  results.resize(size);

  for (size_t i = 0; i < size; ++i) {
    const auto* D = static_cast<const clang::Decl*>(funcs[i]);
    if (!D) continue;

    std::string wrapper_name;
    std::string wrapper_code;

    if (const auto* Dtor = dyn_cast<CXXDestructorDecl>(D)) {
        wrapper_code = get_dtor_wrapper_code(Dtor->getParent(), wrapper_name);
        pending.push_back({i, D, wrapper_name, JitCall::kDestructorCall});
        combined_code << wrapper_code << "\n";
    } else if (const auto* Ctor = dyn_cast<CXXConstructorDecl>(D)) {
        if (get_wrapper_code(*m_Interpreter, Ctor, wrapper_name, wrapper_code)) {
            pending.push_back({i, D, wrapper_name, JitCall::kConstructorCall});
            combined_code << wrapper_code << "\n";
        }
    } else if (const auto* FD = dyn_cast<FunctionDecl>(D)) {
        if (get_wrapper_code(*m_Interpreter, FD, wrapper_name, wrapper_code)) {
            pending.push_back({i, D, wrapper_name, JitCall::kGenericCall});
            combined_code << wrapper_code << "\n";
        }
    }
  }

  if (!pending.empty()) {
    std::string all_code = combined_code.str();
    if (!m_Interpreter->ParseAndExecute(all_code)) {
        for (const auto& p : pending) {
            auto Addr = m_Interpreter->getSymbolAddress(p.name);
            if (Addr) {
                if (p.kind == JitCall::kGenericCall)
                    results[p.index] = JitCall(p.kind, (JitCall::GenericCall)Addr->getValue(), (TCppConstFunction_t)p.D);
                else if (p.kind == JitCall::kConstructorCall)
                    results[p.index] = JitCall(p.kind, (JitCall::ConstructorCall)Addr->getValue(), (TCppConstFunction_t)p.D);
                else if (p.kind == JitCall::kDestructorCall)
                    results[p.index] = JitCall(p.kind, (JitCall::DestructorCall)Addr->getValue(), (TCppConstFunction_t)p.D);
            }
        }
    }
  }

  if (callback)
    callback(results.data(), results.size());
}

JitCall CppInterpWrapper::MakeFunctionCallable(TInterp_t I,
                                            TCppConstFunction_t func) {
  const auto* D = static_cast<const clang::Decl*>(func);
  if (!D)
    return {};

  auto* interp = static_cast<compat::Interpreter*>(I);

  // FIXME: Unify with make_wrapper.
  if (const auto* Dtor = dyn_cast<CXXDestructorDecl>(D)) {
    if (auto Wrapper = make_dtor_wrapper(*interp, Dtor->getParent()))
      return {JitCall::kDestructorCall, Wrapper, Dtor};
    // FIXME: else error we failed to compile the wrapper.
    return {};
  }

  if (const auto* Ctor = dyn_cast<CXXConstructorDecl>(D)) {
    if (auto Wrapper = make_wrapper(*interp, cast<FunctionDecl>(D)))
      return {JitCall::kConstructorCall, Wrapper, Ctor};
    // FIXME: else error we failed to compile the wrapper.
    return {};
  }

  if (auto Wrapper = make_wrapper(*interp, cast<FunctionDecl>(D))) {
    return {JitCall::kGenericCall, Wrapper, cast<FunctionDecl>(D)};
  }
  // FIXME: else error we failed to compile the wrapper.
  return {};
}

JitCall CppInterpWrapper::MakeFunctionCallable(TCppConstFunction_t func) {
  return MakeFunctionCallable(&getInterp(*this), func);
}

// Free function versions (friend of JitCall, can access private ctors)
JitCall MakeFunctionCallable(TInterp_t I, TCppConstFunction_t func) {
  const auto* D = static_cast<const clang::Decl*>(func);
  if (!D)
    return {};
  auto* interp = static_cast<compat::Interpreter*>(I);
  if (const auto* Dtor = dyn_cast<CXXDestructorDecl>(D)) {
    if (auto Wrapper = make_dtor_wrapper(*interp, Dtor->getParent()))
      return {JitCall::kDestructorCall, Wrapper, Dtor};
    return {};
  }
  if (const auto* Ctor = dyn_cast<CXXConstructorDecl>(D)) {
    if (auto Wrapper = make_wrapper(*interp, cast<FunctionDecl>(D)))
      return {JitCall::kConstructorCall, Wrapper, Ctor};
    return {};
  }
  if (auto Wrapper = make_wrapper(*interp, cast<FunctionDecl>(D)))
    return {JitCall::kGenericCall, Wrapper, cast<FunctionDecl>(D)};
  return {};
}

namespace {
#if !defined(CPPINTEROP_USE_CLING) && !defined(EMSCRIPTEN)
bool DefineAbsoluteSymbol(compat::Interpreter& I,
                          const char* linker_mangled_name, uint64_t address) {
  using namespace llvm;
  using namespace llvm::orc;

  llvm::orc::LLJIT& Jit = *compat::getExecutionEngine(I);
  llvm::orc::ExecutionSession& ES = Jit.getExecutionSession();
  JITDylib& DyLib = *Jit.getProcessSymbolsJITDylib().get();

  llvm::orc::SymbolMap InjectedSymbols{
      {ES.intern(linker_mangled_name),
       ExecutorSymbolDef(ExecutorAddr(address), JITSymbolFlags::Exported)}};

  if (Error Err = DyLib.define(absoluteSymbols(InjectedSymbols))) {
    logAllUnhandledErrors(std::move(Err), errs(),
                          "DefineAbsoluteSymbol error: ");
    return true;
  }
  return false;
}
#endif

static std::string MakeResourcesPath() {
  StringRef Dir;
#ifdef LLVM_BINARY_DIR
  Dir = LLVM_BINARY_DIR;
#else
  // Dir is bin/ or lib/, depending on where BinaryPath is.
  void* MainAddr = (void*)(intptr_t)GetExecutablePath;
  std::string BinaryPath = GetExecutablePath(/*Argv0=*/nullptr, MainAddr);

  // build/tools/clang/unittests/Interpreter/Executable -> build/
  StringRef Dir = sys::path::parent_path(BinaryPath);

  Dir = sys::path::parent_path(Dir);
  Dir = sys::path::parent_path(Dir);
  Dir = sys::path::parent_path(Dir);
  Dir = sys::path::parent_path(Dir);
  // Dir = sys::path::parent_path(Dir);
#endif // LLVM_BINARY_DIR
  llvm::SmallString<128> P(Dir);
  llvm::sys::path::append(P, CLANG_INSTALL_LIBDIR_BASENAME, "clang",
                          CLANG_VERSION_MAJOR_STRING);
  return std::string(P.str());
}

void AddLibrarySearchPaths(const std::string& ResourceDir,
                           compat::Interpreter* I) {
  // the resource-dir can be of the form
  // /prefix/lib/clang/XX or /prefix/lib/llvm-XX/lib/clang/XX
  // where XX represents version
  // the corresponing path we want to add are
  // /prefix/lib/clang/XX/lib, /prefix/lib/, and
  // /prefix/lib/llvm-XX/lib/clang/XX/lib, /prefix/lib/llvm-XX/lib/,
  // /prefix/lib/
  std::string path1 = ResourceDir + "/lib";
  I->getDynamicLibraryManager()->addSearchPath(path1, false, false);
  size_t pos = ResourceDir.rfind("/llvm-");
  if (pos != std::string::npos) {
    I->getDynamicLibraryManager()->addSearchPath(ResourceDir.substr(0, pos),
                                                 false, false);
  }
  pos = ResourceDir.rfind("/clang");
  if (pos != std::string::npos) {
    I->getDynamicLibraryManager()->addSearchPath(ResourceDir.substr(0, pos),
                                                 false, false);
  }
}
std::string ExtractArgument(const std::vector<const char*>& Args,
                            const std::string& Arg) {
  size_t I = 0;
  for (auto i = Args.begin(); i != Args.end(); i++)
    if ((++I < Args.size()) && (*i == Arg))
      return *(++i);
  return "";
}
} // namespace

static std::string DetectResourceDirImpl(const char* ClangBinaryName);
bool CppInterpWrapper::CreateInterpreter(const char** Args /*=nullptr*/, int Argc /*=0*/,
                          const char** GpuArgs /*=nullptr*/, int GpuArgc /*=0*/) {
  std::vector<std::string> ArgsVec;
  if (Args && Argc > 0) {
    for (int i = 0; i < Argc; ++i)
      ArgsVec.push_back(Args[i]);
  }

  std::vector<std::string> GpuArgsVec;
  if (GpuArgs && GpuArgc > 0) {
    for (int i = 0; i < GpuArgc; ++i)
      GpuArgsVec.push_back(GpuArgs[i]);
  }

  std::vector<const char*> ArgsPtrs;
  for (const auto& s : ArgsVec)
    ArgsPtrs.push_back(s.c_str());

  std::string MainExecutableName = sys::fs::getMainExecutable(nullptr, nullptr);
  // In some systems, CppInterOp cannot manually detect the correct resource.
  // Then the -resource-dir passed by the user is assumed to be the correct
  // location. Prioritising it over detecting it within CppInterOp. Extracting
  // the resource-dir from the arguments is required because we set the
  // necessary library search location explicitly below. Because by default,
  // linker flags are ignored in repl (issue #748)
  std::string ResourceDir = ExtractArgument(ArgsPtrs, "-resource-dir");
  if (ResourceDir.empty())
    ResourceDir = MakeResourcesPath();
  llvm::Triple T(llvm::sys::getProcessTriple());
  if ((!sys::fs::is_directory(ResourceDir)) &&
      (T.isOSDarwin() || T.isOSLinux()))
    ResourceDir = DetectResourceDirImpl("clang");

  std::vector<const char*> ClingArgv = {"-resource-dir", ResourceDir.c_str(),
                                        "-std=c++14"};
  ClingArgv.insert(ClingArgv.begin(), MainExecutableName.c_str());
#ifdef _WIN32
  // FIXME : Workaround Sema::PushDeclContext assert on windows
  ClingArgv.push_back("-fno-delayed-template-parsing");
#endif
  ClingArgv.insert(ClingArgv.end(), ArgsPtrs.begin(), ArgsPtrs.end());
  // To keep the Interpreter creation interface between cling and clang-repl
  // to some extent compatible we should put Args and GpuArgs together. On the
  // receiving end we should check for -xcuda to know.
  if (!GpuArgsVec.empty()) {
    llvm::StringRef Arg0 = GpuArgsVec[0];
    Arg0 = Arg0.trim().ltrim('-');
    if (Arg0 != "cuda") {
      llvm::errs() << "[CreateInterpreter]: Make sure --cuda is passed as the"
                   << " first argument of the GpuArgs\n";
      return false;
    }
  }
  std::transform(GpuArgsVec.begin(), GpuArgsVec.end(),
                 std::back_inserter(ClingArgv),
                 [](const std::string& str) { return str.c_str(); });
  // ClingArgv.insert(ClingArgv.end(), GpuArgsVec.begin(), GpuArgsVec.end());

  // Process externally passed arguments if present.
  std::vector<std::string> ExtraArgs;
  auto EnvOpt = llvm::sys::Process::GetEnv("CPPINTEROP_EXTRA_INTERPRETER_ARGS");
  if (EnvOpt) {
    StringRef Env(*EnvOpt);
    while (!Env.empty()) {
      StringRef Arg;
      std::tie(Arg, Env) = Env.split(' ');
      ExtraArgs.push_back(Arg.str());
    }
  }
  std::transform(ExtraArgs.begin(), ExtraArgs.end(),
                 std::back_inserter(ClingArgv),
                 [&](const std::string& str) { return str.c_str(); });

#ifdef CPPINTEROP_USE_CLING
  auto I = new compat::Interpreter(ClingArgv.size(), &ClingArgv[0]);
#else
  auto Interp =
      compat::Interpreter::create(static_cast<int>(ClingArgv.size()),
                                  ClingArgv.data(), nullptr, {}, nullptr, true);
  if (!Interp)
    return false;
  auto* I = Interp.release();
#endif

  // Honor -mllvm.
  //
  // FIXME: Remove this, one day.
  // This should happen AFTER plugins have been loaded!
  const CompilerInstance* Clang = I->getCI();
  if (!Clang->getFrontendOpts().LLVMArgs.empty()) {
    unsigned NumArgs = Clang->getFrontendOpts().LLVMArgs.size();
    auto Args = std::make_unique<const char*[]>(NumArgs + 2);
    Args[0] = "clang (LLVM option parsing)";
    for (unsigned i = 0; i != NumArgs; ++i)
      Args[i + 1] = Clang->getFrontendOpts().LLVMArgs[i].c_str();
    Args[NumArgs + 1] = nullptr;
    llvm::cl::ParseCommandLineOptions(NumArgs + 1, Args.get());
  }

  if (!T.isWasm())
    AddLibrarySearchPaths(ResourceDir, I);

  I->declare(R"(
    namespace __internal_CppInterOp {
    template <typename Signature>
    struct function;
    template <typename Res, typename... ArgTypes>
    struct function<Res(ArgTypes...)> {
      typedef Res result_type;
    };
    }  // namespace __internal_CppInterOp
  )");

  // TODO: The interpreter is now managed by CppInterpWrapper.
  // m_Interpreter should be initialized via constructor instead.
  // For now, store pointer (requires m_Interpreter to be pointer type).

// Define runtime symbols in the JIT dylib for clang-repl
#if !defined(CPPINTEROP_USE_CLING) && !defined(EMSCRIPTEN)
  DefineAbsoluteSymbol(*I, "__ci_newtag",
                       reinterpret_cast<uint64_t>(&__ci_newtag));
// llvm >= 21 has this defined as a C symbol that does not require mangling
#if CLANG_VERSION_MAJOR >= 21
  DefineAbsoluteSymbol(
      *I, "__clang_Interpreter_SetValueWithAlloc",
      reinterpret_cast<uint64_t>(&__clang_Interpreter_SetValueWithAlloc));
#else
  // obtain mangled name
  auto* D = static_cast<clang::Decl*>(
      CppInternal::utils::Lookup::Named(&I->getSema(),
          "__clang_Interpreter_SetValueWithAlloc", nullptr));
  if (auto* FD = llvm::dyn_cast<FunctionDecl>(D)) {
    auto GD = GlobalDecl(FD);
    std::string mangledName;
    compat::maybeMangleDeclName(GD, mangledName);
    DefineAbsoluteSymbol(
        *I, mangledName.c_str(),
        reinterpret_cast<uint64_t>(&__clang_Interpreter_SetValueWithAlloc));
  }
#endif

  DefineAbsoluteSymbol(
      *I, "__clang_Interpreter_SetValueNoAlloc",
      reinterpret_cast<uint64_t>(&__clang_Interpreter_SetValueNoAlloc));
#endif
  m_Interpreter = I;
  return true;
}

bool CppInterpWrapper::DeleteInterpreter() {
  if (m_Interpreter) {
    delete m_Interpreter;
    m_Interpreter = nullptr;
  }
  return true;
}

void CppInterpWrapper::UseExternalInterpreter(TInterp_t I) {
  if (I) m_Interpreter = static_cast<compat::Interpreter*>(I);
}

void CppInterpWrapper::AddSearchPath(const char* dir, bool isUser, bool prepend) {
  getInterp(*this).getDynamicLibraryManager()->addSearchPath(dir, isUser, prepend);
}

const char* CppInterpWrapper::GetResourceDir() {
  return getInterp(*this).getCI()->getHeaderSearchOpts().ResourceDir.c_str();
}

///\returns 0 on success.
static bool exec(const char* cmd, std::vector<std::string>& outputs) {
#define DEBUG_TYPE "exec"

  std::array<char, 256> buffer;
  struct file_deleter {
    void operator()(FILE* fp) { pclose(fp); }
  };
  std::unique_ptr<FILE, file_deleter> pipe{popen(cmd, "r")};
  LLVM_DEBUG(dbgs() << "Executing command '" << cmd << "'\n");

  if (!pipe) {
    LLVM_DEBUG(dbgs() << "Execute failed!\n");
    perror("exec: ");
    return false;
  }

  LLVM_DEBUG(dbgs() << "Execute returned:\n");
  while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe.get())) {
    LLVM_DEBUG(dbgs() << buffer.data());
    llvm::StringRef trimmed = buffer.data();
    outputs.push_back(trimmed.trim().str());
  }

#undef DEBUG_TYPE

  return true;
}

static std::string DetectResourceDirImpl(const char* ClangBinaryName) {
  std::string cmd = std::string(ClangBinaryName) + " -print-resource-dir";
  std::vector<std::string> outs;
  exec(cmd.c_str(), outs);
  if (outs.empty() || outs.size() > 1)
    return "";

  std::string detected_resource_dir = outs.back();

  std::string version = CLANG_VERSION_MAJOR_STRING;
  // We need to check if the detected resource directory is compatible.
  if (llvm::sys::path::filename(detected_resource_dir) != version)
    return "";

  return detected_resource_dir;
}

void CppInterpWrapper::DetectResourceDir(CppCallback<void(const char*)> callback, const char* ClangBinaryName) {
  if (callback)
    callback(DetectResourceDirImpl(ClangBinaryName).c_str());
}

void CppInterpWrapper::DetectSystemCompilerIncludePaths(CppCallback<void(const char* const*, size_t)> callback,
                                    const char* CompilerName) {
  if (!callback)
    return;
  std::vector<std::string> Paths;
  std::string cmd = "LC_ALL=C ";
  cmd += CompilerName;
  cmd += " -xc++ -E -v /dev/null 2>&1 | sed -n -e '/^.include/,${' -e '/^ "
         "\\/.*/p' -e '}'";
  exec(cmd.c_str(), Paths);

  std::vector<const char*> PathPtrs;
  for (const auto& s : Paths)
    PathPtrs.push_back(s.c_str());
  callback(PathPtrs.data(), PathPtrs.size());
}

void CppInterpWrapper::AddIncludePath(const char* dir) { getInterp(*this).AddIncludePath(dir); }

void CppInterpWrapper::GetIncludePaths(CppCallback<void(const char* const*, size_t)> callback,
                    bool withSystem, bool withFlags) {
  if (!callback)
    return;
  llvm::SmallVector<std::string> paths(1);
  getInterp(*this).GetIncludePaths(paths, withSystem, withFlags);

  std::vector<const char*> PathPtrs;
  for (const auto& s : paths)
    PathPtrs.push_back(s.c_str());
  callback(PathPtrs.data(), PathPtrs.size());
}

namespace {

class clangSilent {
public:
  clangSilent(clang::DiagnosticsEngine& diag) : fDiagEngine(diag) {
    fOldDiagValue = fDiagEngine.getSuppressAllDiagnostics();
    fDiagEngine.setSuppressAllDiagnostics(true);
  }

  ~clangSilent() { fDiagEngine.setSuppressAllDiagnostics(fOldDiagValue); }

protected:
  clang::DiagnosticsEngine& fDiagEngine;
  bool fOldDiagValue;
};
} // namespace

int DeclareImpl(compat::Interpreter& I, const char* code, bool silent) {
  if (silent) {
    clangSilent diagSuppr(I.getSema().getDiagnostics());
    return I.declare(code);
  }

  return I.declare(code);
}

int CppInterpWrapper::Declare(const char* code, bool silent) {
  return DeclareImpl(getInterp(*this), code, silent);
}

int CppInterpWrapper::Process(const char* code) { return getInterp(*this).process(code); }

intptr_t CppInterpWrapper::Evaluate(const char* code, bool* HadError /*=nullptr*/) {
#ifdef CPPINTEROP_USE_CLING
  cling::Value V;
#else
  clang::Value V;
#endif // CPPINTEROP_USE_CLING

  if (HadError)
    *HadError = false;

  auto res = getInterp(*this).evaluate(code, V);
  if (res != 0) { // 0 is success
    if (HadError)
      *HadError = true;
    // FIXME: Make this return llvm::Expected
    return ~0UL;
  }

  return compat::convertTo<intptr_t>(V);
}

void CppInterpWrapper::LookupLibrary(const char* lib_name, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(getInterp(*this).getDynamicLibraryManager()->lookupLibrary(lib_name).c_str());
}

bool CppInterpWrapper::LoadLibrary(const char* lib_stem, bool lookup) {
  compat::Interpreter::CompilationResult res =
      getInterp(*this).loadLibrary(lib_stem, lookup);

  return res == compat::Interpreter::kSuccess;
}

void CppInterpWrapper::UnloadLibrary(const char* lib_stem) {
  getInterp(*this).getDynamicLibraryManager()->unloadLibrary(lib_stem);
}

void CppInterpWrapper::SearchLibrariesForSymbol(const char* mangled_name, bool search_system,
                             CppCallback<void(const char*)> callback) {
  if (callback) {
    auto* DLM = getInterp(*this).getDynamicLibraryManager();
    callback(DLM->searchLibrariesForSymbol(mangled_name, search_system).c_str());
  }
}

bool InsertOrReplaceJitSymbolImpl(compat::Interpreter& I,
                                  const char* linker_mangled_name,
                                  uint64_t address) {
  // FIXME: This approach is problematic since we could replace a symbol
  // whose address was already taken by clients.
  //
  // A safer approach would be to define our symbol replacements early in the
  // bootstrap process like:
  // auto J = LLJITBuilder().create();
  // if (!J)
  //   return Err;
  //
  // if (Jupyter) {
  //   llvm::orc::SymbolMap Overrides;
  //   Overrides[J->mangleAndIntern("printf")] =
  //     { ExecutorAddr::fromPtr(&printf), JITSymbolFlags::Exported };
  //   Overrides[...] =
  //     { ... };
  //   if (auto Err =
  //   J->getProcessSymbolsJITDylib().define(absoluteSymbols(std::move(Overrides)))
  //     return Err;
  // }

  // FIXME: If we still want to do symbol replacement we should use the
  // ReplacementManager which is available in llvm 18.
  using namespace llvm;
  using namespace llvm::orc;

  auto Symbol = compat::getSymbolAddress(I, linker_mangled_name);
  llvm::orc::LLJIT& Jit = *compat::getExecutionEngine(I);
  llvm::orc::ExecutionSession& ES = Jit.getExecutionSession();
  JITDylib& DyLib = *Jit.getProcessSymbolsJITDylib().get();

  if (Error Err = Symbol.takeError()) {
    logAllUnhandledErrors(std::move(Err), errs(),
                          "[InsertOrReplaceJitSymbol] error: ");
#define DEBUG_TYPE "orc"
    LLVM_DEBUG(ES.dump(dbgs()));
#undef DEBUG_TYPE
    return true;
  }

  // Nothing to define, we are redefining the same function.
  if (*Symbol && *Symbol == address) {
    errs() << "[InsertOrReplaceJitSymbol] warning: redefining '"
           << linker_mangled_name << "' with the same address\n";
    return true;
  }

  // Let's inject it.
  llvm::orc::SymbolMap InjectedSymbols;
  auto& DL = compat::getExecutionEngine(I)->getDataLayout();
  char GlobalPrefix = DL.getGlobalPrefix();
  std::string tmp(linker_mangled_name);
  if (GlobalPrefix != '\0') {
    tmp = std::string(1, GlobalPrefix) + tmp;
  }
  auto Name = ES.intern(tmp);
  InjectedSymbols[Name] =
      ExecutorSymbolDef(ExecutorAddr(address), JITSymbolFlags::Exported);

  // We want to replace a symbol with a custom provided one.
  if (Symbol && address)
    // The symbol be in the DyLib or in-process.
    if (auto Err = DyLib.remove({Name})) {
      logAllUnhandledErrors(std::move(Err), errs(),
                            "[InsertOrReplaceJitSymbol] error: ");
      return true;
    }

  if (Error Err = DyLib.define(absoluteSymbols(InjectedSymbols))) {
    logAllUnhandledErrors(std::move(Err), errs(),
                          "[InsertOrReplaceJitSymbol] error: ");
    return true;
  }

  return false;
}

bool CppInterpWrapper::InsertOrReplaceJitSymbol(const char* linker_mangled_name,
                              uint64_t address) {
  return InsertOrReplaceJitSymbolImpl(getInterp(*this), linker_mangled_name, address);
}

void CppInterpWrapper::ObjToString(const char* type, void* obj, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(getInterp(*this).toString(type, obj).c_str());
}

static Decl* InstantiateTemplate(TemplateDecl* TemplateD,
                                 TemplateArgumentListInfo& TLI, Sema& S,
                                 bool instantiate_body) {
  // This is not right but we don't have a lot of options to choose from as a
  // template instantiation requires a valid source location.
  SourceLocation fakeLoc = GetValidSLoc(S);
  if (auto* FunctionTemplate = dyn_cast<FunctionTemplateDecl>(TemplateD)) {
    FunctionDecl* Specialization = nullptr;
    clang::sema::TemplateDeductionInfo Info(fakeLoc);
    TemplateDeductionResult Result =
        S.DeduceTemplateArguments(FunctionTemplate, &TLI, Specialization, Info,
                                  /*IsAddressOfFunction*/ true);
    if (Result != TemplateDeductionResult::Success) {
      // FIXME: Diagnose what happened.
      (void)Result;
    }
    if (instantiate_body && Specialization) {
      if (auto* FD = dyn_cast_or_null<FunctionDecl>(Specialization)) {
        S.InstantiateFunctionDefinition(SourceLocation(), FD,
                                        /*Recursive=*/true,
                                        /*DefinitionRequired=*/true);
      }
    }
    return Specialization;
  }

  if (auto* VarTemplate = dyn_cast<VarTemplateDecl>(TemplateD)) {
#if CLANG_VERSION_MAJOR < 22
    DeclResult R = S.CheckVarTemplateId(VarTemplate, fakeLoc, fakeLoc, TLI);
#else
    DeclResult R = S.CheckVarTemplateId(VarTemplate, fakeLoc, fakeLoc, TLI, /*SetWrittenArgs=*/true);
#endif
    if (R.isInvalid()) {
      // FIXME: Diagnose
    }
    return R.get();
  }

  // This will instantiate tape<T> type and return it.
  SourceLocation noLoc;
#if CLANG_VERSION_MAJOR < 22
  QualType TT = S.CheckTemplateIdType(TemplateName(TemplateD), noLoc, TLI);
#else
  QualType TT = S.CheckTemplateIdType(/*Keyword=*/clang::ElaboratedTypeKeyword::None, TemplateName(TemplateD), noLoc, TLI, /*Scope=*/nullptr, /*ForNestedNameSpecifier=*/false);
#endif
  if (TT.isNull())
    return nullptr;

  // Perhaps we can extract this into a new interface.
  S.RequireCompleteType(fakeLoc, TT, diag::err_tentative_def_incomplete_type);
  return GetScopeFromTypeQT(TT);

  // ASTContext &C = S.getASTContext();
  // // Get clad namespace and its identifier clad::.
  // CXXScopeSpec CSS;
  // CSS.Extend(C, GetCladNamespace(), noLoc, noLoc);
  // NestedNameSpecifier* NS = CSS.getScopeRep();

  // // Create elaborated type with namespace specifier,
  // // i.e. class<T> -> clad::class<T>
  // return C.getElaboratedType(ETK_None, NS, TT);
}

Decl* InstantiateTemplate(TemplateDecl* TemplateD,
                          ArrayRef<TemplateArgument> TemplateArgs, Sema& S,
                          bool instantiate_body) {
  // Create a list of template arguments.
  TemplateArgumentListInfo TLI{};
  for (auto TA : TemplateArgs)
    TLI.addArgument(
        S.getTrivialTemplateArgumentLoc(TA, QualType(), SourceLocation()));

  return InstantiateTemplate(TemplateD, TLI, S, instantiate_body);
}

TCppScope_t InstantiateTemplateImpl(compat::Interpreter& I, TCppScope_t tmpl,
                                   const TemplateArgInfo* template_args,
                                   size_t template_args_size,
                                   bool instantiate_body) {
  auto& S = I.getSema();
  auto& C = S.getASTContext();

  llvm::SmallVector<TemplateArgument> TemplateArgs;
  TemplateArgs.reserve(template_args_size);
  for (size_t i = 0; i < template_args_size; ++i) {
    QualType ArgTy = QualType::getFromOpaquePtr(template_args[i].m_Type);
    if (template_args[i].m_IntegralValue) {
      // We have a non-type template parameter. Create an integral value from
      // the string representation.
      auto Res = llvm::APSInt(template_args[i].m_IntegralValue);
      Res = Res.extOrTrunc(C.getIntWidth(ArgTy));
      TemplateArgs.push_back(TemplateArgument(C, Res, ArgTy));
    } else {
      TemplateArgs.push_back(ArgTy);
    }
  }

  TemplateDecl* TmplD = static_cast<TemplateDecl*>(tmpl);
  // We will create a new decl, push a transaction.
  compat::SynthesizingCodeRAII RAII(&I);
  return InstantiateTemplate(TmplD, TemplateArgs, S, instantiate_body);
}

TCppScope_t CppInterpWrapper::InstantiateTemplate(TCppScope_t tmpl,
                                const TemplateArgInfo* template_args,
                                size_t template_args_size,
                                bool instantiate_body) {
  return InstantiateTemplateImpl(getInterp(*this), tmpl, template_args,
                                template_args_size, instantiate_body);
}

void CppInterpWrapper::GetClassTemplateInstantiationArgs(TCppScope_t templ_instance,
                                     CppCallback<void(const TemplateArgInfo*, size_t)> callback) {
  if (!callback)
    return;

  std::vector<TemplateArgInfo> args;
  auto* CTSD = static_cast<ClassTemplateSpecializationDecl*>(templ_instance);
  for (const auto& TA : CTSD->getTemplateInstantiationArgs().asArray()) {
    switch (TA.getKind()) {
    default:
      assert(0 && "Not yet supported!");
      break;
    case TemplateArgument::Pack:
      for (auto SubTA : TA.pack_elements())
        args.push_back({SubTA.getAsType().getAsOpaquePtr()});
      break;
    case TemplateArgument::Integral:
      // FIXME: Support this case where the problem is where we provide the
      // storage for the m_IntegralValue.
      // llvm::APSInt Val = TA.getAsIntegral();
      // args.push_back({TA.getIntegralType(), TA.getAsIntegral()})
      // break;
    case TemplateArgument::Type:
      args.push_back({TA.getAsType().getAsOpaquePtr()});
    }
  }
  callback(args.data(), args.size());
}

TCppFunction_t
CppInterpWrapper::InstantiateTemplateFunctionFromString(const char* function_template) {
  // FIXME: Drop this interface and replace it with the proper overload
  // resolution handling and template instantiation selection.

  // Try to force template instantiation and overload resolution.
  static unsigned long long var_count = 0;
  std::string id = "__Cppyy_GetMethTmpl_" + std::to_string(var_count++);
  std::string instance = "auto " + id + " = " + function_template + ";\n";

  if (!Declare(instance.c_str(), /*silent=*/false)) {
    VarDecl* VD = (VarDecl*)GetNamed(id.c_str(), 0);
    DeclRefExpr* DRE = (DeclRefExpr*)VD->getInit()->IgnoreImpCasts();
    return DRE->getDecl();
  }
  return nullptr;
}

void CppInterpWrapper::GetAllCppNames(TCppScope_t scope,
                  CppCallback<void(const char* const*, size_t)> callback) {
  if (!callback)
    return;

  auto* D = (clang::Decl*)scope;
  clang::DeclContext* DC;
  clang::DeclContext::decl_iterator decl;

  compat::SynthesizingCodeRAII RAII(&getInterp(*this));

  if (auto* TD = dyn_cast_or_null<TagDecl>(D)) {
    DC = clang::TagDecl::castToDeclContext(TD);
    decl = DC->decls_begin();
    decl++;
  } else if (auto* ND = dyn_cast_or_null<NamespaceDecl>(D)) {
    DC = clang::NamespaceDecl::castToDeclContext(ND);
    decl = DC->decls_begin();
  } else if (auto* TUD = dyn_cast_or_null<TranslationUnitDecl>(D)) {
    DC = clang::TranslationUnitDecl::castToDeclContext(TUD);
    decl = DC->decls_begin();
  } else {
    callback(nullptr, 0);
    return;
  }

  std::set<std::string> names;
  for (/* decl set above */; decl != DC->decls_end(); decl++) {
    if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(*decl)) {
      names.insert(ND->getNameAsString());
    }
  }

  std::vector<const char*> name_ptrs;
  for (const auto& name : names)
    name_ptrs.push_back(name.c_str());

  callback(name_ptrs.data(), name_ptrs.size());
}

void CppInterpWrapper::GetEnums(TCppScope_t scope, CppCallback<void(const char* const*, size_t)> callback) {
  if (!callback)
    return;

  auto* D = static_cast<clang::Decl*>(scope);

  if (!llvm::isa_and_nonnull<clang::DeclContext>(D)) {
    callback(nullptr, 0);
    return;
  }

  auto* DC = llvm::dyn_cast<clang::DeclContext>(D);

  llvm::SmallVector<clang::DeclContext*, 4> DCs;
  DC->collectAllContexts(DCs);

  std::vector<std::string> ResultStrings;
  // FIXME: We should use a lookup based approach instead of brute force
  for (auto* DC : DCs) {
    for (auto decl = DC->decls_begin(); decl != DC->decls_end(); decl++) {
      if (auto* ND = llvm::dyn_cast_or_null<EnumDecl>(*decl)) {
        ResultStrings.push_back(ND->getNameAsString());
      }
    }
  }

  std::vector<const char*> ResultPtrs;
  for (const auto& s : ResultStrings)
    ResultPtrs.push_back(s.c_str());

  callback(ResultPtrs.data(), ResultPtrs.size());
}


// FIXME: On the CPyCppyy side the receiver is of type
//        vector<long int> instead of vector<TCppIndex_t>
void CppInterpWrapper::GetDimensions(TCppType_t type, CppCallback<void(const long int*, size_t)> callback) {
  if (!callback)
    return;

  QualType Qual = QualType::getFromOpaquePtr(type);
  if (Qual.isNull()) {
    callback(nullptr, 0);
    return;
  }
  Qual = Qual.getCanonicalType();
  std::vector<long int> dims;
  if (Qual->isArrayType()) {
    const clang::ArrayType* ArrayType =
        dyn_cast<clang::ArrayType>(Qual.getTypePtr());
    while (ArrayType) {
      if (const auto* CAT = dyn_cast_or_null<ConstantArrayType>(ArrayType)) {
        llvm::APSInt Size(CAT->getSize());
        long int ArraySize = Size.getLimitedValue();
        dims.push_back(ArraySize);
      } else /* VariableArrayType, DependentSizedArrayType, IncompleteArrayType
              */
      {
        dims.push_back(DimensionValue::UNKNOWN_SIZE);
      }
      ArrayType = ArrayType->getElementType()->getAsArrayTypeUnsafe();
    }
  }
  callback(dims.data(), dims.size());
}

bool CppInterpWrapper::IsTypeDerivedFrom(TCppType_t derived, TCppType_t base) {
  auto& S = getSema(*this);
  auto fakeLoc = GetValidSLoc(S);
  auto derivedType = clang::QualType::getFromOpaquePtr(derived);
  auto baseType = clang::QualType::getFromOpaquePtr(base);

  compat::SynthesizingCodeRAII RAII(&getInterp(*this));
  return S.IsDerivedFrom(fakeLoc, derivedType, baseType);
}

static std::string GetFunctionArgDefaultImpl(TCppFunction_t func,
                                           TCppIndex_t param_index, CppInterpWrapper& Wrapper) {
  auto* D = (clang::Decl*)func;
  clang::ParmVarDecl* PI = nullptr;

  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionDecl>(D))
    PI = FD->getParamDecl(param_index);

  else if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(D))
    PI = (FD->getTemplatedDecl())->getParamDecl(param_index);

  if (PI->hasDefaultArg()) {
    std::string Result;
    llvm::raw_string_ostream OS(Result);
    Expr* DefaultArgExpr = nullptr;
    compat::SynthesizingCodeRAII RAII(&getInterp(Wrapper));
    if (PI->hasUninstantiatedDefaultArg())
      DefaultArgExpr = PI->getUninstantiatedDefaultArg();
    else
      DefaultArgExpr = PI->getDefaultArg();
    DefaultArgExpr->printPretty(OS, nullptr, PrintingPolicy(LangOptions()));

    // FIXME: Floats are printed in clang with the precision of their underlying
    // representation and not as written. This is a deficiency in the printing
    // mechanism of clang which we require extra work to mitigate. For example
    // float PI = 3.14 is printed as 3.1400000000000001
    if (PI->getType()->isFloatingType()) {
      if (!Result.empty() && Result.back() == '.')
        return Result;
      auto DefaultArgValue = std::stod(Result);
      std::ostringstream oss;
      oss << DefaultArgValue;
      Result = oss.str();
    }
    return Result;
  }
  return "";
}

void CppInterpWrapper::GetFunctionArgDefault(TCppFunction_t func, TCppIndex_t param_index,
                          CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetFunctionArgDefaultImpl(func, param_index, *this).c_str());
}

bool CppInterpWrapper::IsConstMethod(TCppFunction_t method) {
  if (!method)
    return false;

  auto* D = (clang::Decl*)method;
  if (auto* func = dyn_cast<CXXMethodDecl>(D))
    return func->getMethodQualifiers().hasConst();

  return false;
}

static std::string GetFunctionArgNameImpl(TCppFunction_t func, TCppIndex_t param_index) {
  auto* D = (clang::Decl*)func;
  clang::ParmVarDecl* PI = nullptr;

  if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionDecl>(D))
    PI = FD->getParamDecl(param_index);
  else if (auto* FD = llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(D))
    PI = (FD->getTemplatedDecl())->getParamDecl(param_index);

  return PI->getNameAsString();
}

void CppInterpWrapper::GetFunctionArgName(TCppFunction_t func, TCppIndex_t param_index,
                      CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetFunctionArgNameImpl(func, param_index).c_str());
}

static std::string GetSpellingFromOperatorImpl(Operator op) {
  return clang::getOperatorSpelling((clang::OverloadedOperatorKind)op);
}

void CppInterpWrapper::GetSpellingFromOperator(Operator op, CppCallback<void(const char*)> callback) {
  if (callback)
    callback(GetSpellingFromOperatorImpl(op).c_str());
}

Operator CppInterpWrapper::GetOperatorFromSpelling(const char* op) {
  if (!op)
    return Operator::OP_None;
#define OVERLOADED_OPERATOR(Name, Spelling, Token, Unary, Binary, MemberOnly)  \
  if ((Spelling) == op) {                                                      \
    return (Operator)OO_##Name;                                                \
  }
#include "clang/Basic/OperatorKinds.def"
  return Operator::OP_None;
}

OperatorArity CppInterpWrapper::GetOperatorArity(TCppFunction_t op) {
  Decl* D = static_cast<Decl*>(op);
  if (auto* FD = llvm::dyn_cast<FunctionDecl>(D)) {
    if (FD->isOverloadedOperator()) {
      switch (FD->getOverloadedOperator()) {
#define OVERLOADED_OPERATOR(Name, Spelling, Token, Unary, Binary, MemberOnly)  \
  case OO_##Name:                                                              \
    if ((Unary) && (Binary))                                                   \
      return kBoth;                                                            \
    if (Unary)                                                                 \
      return kUnary;                                                           \
    if (Binary)                                                                \
      return kBinary;                                                          \
    break;
#include "clang/Basic/OperatorKinds.def"
      default:
        break;
      }
    }
  }
  return (OperatorArity)~0U;
}

void CppInterpWrapper::GetOperator(TCppScope_t scope, Operator op,
               CppCallback<void(const TCppFunction_t*, size_t)> callback, OperatorArity kind) {
  if (!callback)
    return;

  std::vector<TCppFunction_t> operators;
  Decl* D = static_cast<Decl*>(scope);
  compat::SynthesizingCodeRAII RAII(&getInterp(*this));
  if (auto* CXXRD = llvm::dyn_cast_or_null<CXXRecordDecl>(D)) {
    auto fn = [this, &operators, kind, op](const RecordDecl* RD) {
      ASTContext& C = RD->getASTContext();
      DeclContextLookupResult Result =
          RD->lookup(C.DeclarationNames.getCXXOperatorName(
              (clang::OverloadedOperatorKind)op));
      for (auto* i : Result) {
        if (kind & GetOperatorArity(i))
          operators.push_back(i);
      }
      return true;
    };
    fn(CXXRD);
    CXXRD->forallBases(fn);
  } else if (auto* DC = llvm::dyn_cast_or_null<DeclContext>(D)) {
    ASTContext& C = getSema(*this).getASTContext();
    DeclContextLookupResult Result =
        DC->lookup(C.DeclarationNames.getCXXOperatorName(
            (clang::OverloadedOperatorKind)op));

    for (auto* i : Result) {
      if (kind & GetOperatorArity(i))
        operators.push_back(i);
    }
  }
  callback(operators.data(), operators.size());
}

TCppObject_t CppInterpWrapper::Allocate(TCppScope_t scope, TCppIndex_t count) {
  return (TCppObject_t)::operator new(SizeOf(scope) * count);
}

void CppInterpWrapper::Deallocate(TCppScope_t scope, TCppObject_t address, TCppIndex_t count) {
  size_t bytes = SizeOf(scope) * count;
  ::operator delete(address, bytes);
}

// FIXME: Add optional arguments to the operator new.
TCppObject_t ConstructImpl(compat::Interpreter& interp, TCppScope_t scope,
                           void* arena, TCppIndex_t count) {
  auto* D = static_cast<Decl*>(scope);
  bool isConstructor = isa_and_nonnull<CXXConstructorDecl>(D);
  bool isClass = isa_and_nonnull<CXXRecordDecl>(D);

  if (!isConstructor && !isClass)
    return nullptr;
  // HasDefaultConstructor inline (no interpreter needed)
  if (isClass) {
    auto* CXXRD = cast<CXXRecordDecl>(D);
    if (!CXXRD->hasDefaultConstructor())
      return nullptr;
  }

  TCppFunction_t ctor = nullptr;
  if (isClass)
    ctor = LookupDefaultConstructor(interp, scope);
  else // a ctor
    ctor = scope;

  if (JitCall JC = MakeFunctionCallable(&interp, ctor)) {
    // invoke the constructor (placement/heap) in one shot
    // flag is non-null for placement new, null for normal new
    void* is_arena = arena ? reinterpret_cast<void*>(1) : nullptr;
    void* result = arena;
    JC.InvokeConstructor(&result, count, /*args=*/{}, is_arena);
    return result;
  }
  return nullptr;
}

TCppObject_t CppInterpWrapper::Construct(TCppScope_t scope, void* arena /*=nullptr*/,
                       TCppIndex_t count /*=1UL*/) {
  return ConstructImpl(getInterp(*this), scope, arena, count);
}

bool DestructImpl(compat::Interpreter& interp, TCppObject_t This, const Decl* Class,
                  bool withFree, TCppIndex_t nary) {
  if (auto wrapper = make_dtor_wrapper(interp, Class)) {
    (*wrapper)(This, nary, withFree);
    return true;
  }
  return false;
  // FIXME: Enable stronger diagnostics
}

bool CppInterpWrapper::Destruct(TCppObject_t This, TCppConstScope_t scope,
              bool withFree /*=true*/, TCppIndex_t count /*=0UL*/) {
  const auto* Class = static_cast<const Decl*>(scope);
  return DestructImpl(getInterp(*this), This, Class, withFree, count);
}

class StreamCaptureInfo {
  FILE* m_TempFile = nullptr;
  int m_FD = -1;
  int m_DupFD = -1;
  bool m_OwnsFile = true;
  compat::Interpreter* m_Interp = nullptr;

public:
#ifdef _MSC_VER
  StreamCaptureInfo(int FD, compat::Interpreter* interp = nullptr)
      : m_TempFile{[]() {
          FILE* stream = nullptr;
          errno_t err;
          err = tmpfile_s(&stream);
          if (err)
            printf("Cannot create temporary file!\n");
          return stream;
        }()},
        m_FD(FD), m_Interp(interp) {
#else
  StreamCaptureInfo(int FD, compat::Interpreter* interp = nullptr)
      : m_FD(FD), m_Interp(interp) {
#if !defined(CPPINTEROP_USE_CLING) && !defined(_WIN32)
    if (m_Interp && m_Interp->isOutOfProcess()) {
      // Use interpreter-managed redirection file for out-of-process
      // redirection. Since, we are using custom pipes instead of stdout, sterr,
      // it is kind of necessary to have this complication in StreamCaptureInfo.

      // TODO(issues/733): Refactor the stream redirection
      FILE* redirected = m_Interp->getRedirectionFileForOutOfProcess(FD);
      if (redirected) {
        m_TempFile = redirected;
        m_OwnsFile = false;
        if (ftruncate(fileno(m_TempFile), 0) != 0)
          perror("ftruncate");
        if (lseek(fileno(m_TempFile), 0, SEEK_SET) == -1)
          perror("lseek");
      }
    } else {
      m_TempFile = tmpfile();
    }
#else
    m_TempFile = tmpfile();
#endif
#endif

    if (!m_TempFile) {
      perror("StreamCaptureInfo: Unable to create temp file");
      return;
    }

    m_DupFD = dup(FD);

    // Flush now or can drop the buffer when dup2 is called with Fd later.
    // This seems only necessary when piping stdout or stderr, but do it
    // for ttys to avoid over complicated code for minimal benefit.
    ::fflush(FD == STDOUT_FILENO ? stdout : stderr);
    if (dup2(fileno(m_TempFile), FD) < 0)
      perror("StreamCaptureInfo:");
  }
  StreamCaptureInfo(const StreamCaptureInfo&) = delete;
  StreamCaptureInfo& operator=(const StreamCaptureInfo&) = delete;
  StreamCaptureInfo(StreamCaptureInfo&&) = delete;
  StreamCaptureInfo& operator=(StreamCaptureInfo&&) = delete;

  ~StreamCaptureInfo() {
    assert(m_DupFD == -1 && "Captured output not used?");
    // Only close the temp file if we own it
    if (m_OwnsFile && m_TempFile)
      fclose(m_TempFile);
  }

  std::string GetCapturedString() {
    assert(m_DupFD != -1 && "Multiple calls to GetCapturedString");

    fflush(nullptr);
    if (dup2(m_DupFD, m_FD) < 0)
      perror("StreamCaptureInfo:");
    // Go to the end of the file.
    if (fseek(m_TempFile, 0L, SEEK_END) != 0)
      perror("StreamCaptureInfo:");

    // Get the size of the file.
    long bufsize = ftell(m_TempFile);
    if (bufsize == -1) {
      perror("StreamCaptureInfo:");
      close(m_DupFD);
      m_DupFD = -1;
      return "";
    }

    // Allocate our buffer to that size.
    std::unique_ptr<char[]> content(new char[bufsize + 1]);

    // Go back to the start of the file.
    if (fseek(m_TempFile, 0L, SEEK_SET) != 0)
      perror("StreamCaptureInfo:");

    // Read the entire file into memory.
    size_t newLen = fread(content.get(), sizeof(char), bufsize, m_TempFile);
    if (ferror(m_TempFile) != 0)
      fputs("Error reading file", stderr);
    else
      content[newLen++] = '\0'; // Just to be safe.

    std::string result = content.get();
    close(m_DupFD);
    m_DupFD = -1;
#if !defined(_WIN32) && !defined(CPPINTEROP_USE_CLING)
    if (m_Interp && m_Interp->isOutOfProcess()) {
      int fd = fileno(m_TempFile);
      if (ftruncate(fd, 0) != 0)
        perror("ftruncate");
      if (lseek(fd, 0, SEEK_SET) == -1)
        perror("lseek");
    }
#endif
    return result;
  }
};

static std::stack<StreamCaptureInfo>& GetRedirectionStack() {
  static std::stack<StreamCaptureInfo> sRedirectionStack;
  return sRedirectionStack;
}

void CppInterpWrapper::BeginStdStreamCapture(CaptureStreamKind fd_kind) {
  GetRedirectionStack().emplace((int)fd_kind, &getInterp(*this));
}

void CppInterpWrapper::EndStdStreamCapture(CppCallback<void(const char*)> callback) {
  if (!callback)
    return;
  assert(GetRedirectionStack().size());
  StreamCaptureInfo& SCI = GetRedirectionStack().top();
  std::string result = SCI.GetCapturedString();
  GetRedirectionStack().pop();
  callback(result.c_str());
}

void CppInterpWrapper::CodeComplete(CppCallback<void(const char* const*, size_t)> callback, const char* code,
                 unsigned complete_line,
                 unsigned complete_column) {
  if (!callback)
    return;
  std::vector<std::string> Results;
  compat::codeComplete(Results, getInterp(*this), code, complete_line,
                       complete_column);

  std::vector<const char*> ResultPtrs;
  for (const auto& s : Results)
    ResultPtrs.push_back(s.c_str());
  callback(ResultPtrs.data(), ResultPtrs.size());
}

int CppInterpWrapper::Undo(unsigned N) {
  compat::SynthesizingCodeRAII RAII(&getInterp(*this));
#ifdef CPPINTEROP_USE_CLING
  getInterp().unload(N);
  return compat::Interpreter::kSuccess;
#else
  return getInterp(*this).undo(N);
#endif
}

void CppInterpWrapper::DirtyFile(const char* FileName) {
  if (!FileName || !FileName[0])
    return;

  auto *CI = getInterp(*this).getCI();
  clang::SourceManager &SM = CI->getSourceManager();
  clang::FileManager &FM = CI->getFileManager();
  clang::Preprocessor &PP = CI->getPreprocessor();
  clang::HeaderSearch &HS = PP.getHeaderSearchInfo();

  auto FileRefOrErr = FM.getFileRef(FileName, /*OpenFile=*/false,
                                    /*CacheFailure=*/false);
  if (!FileRefOrErr) {
    llvm::consumeError(FileRefOrErr.takeError());
    return;
  }
  clang::FileEntryRef FE = *FileRefOrErr;

  // Clear HeaderSearch state so the file can be #included again
  // (bypasses pragma once, include guard, etc.)
  clang::HeaderFileInfo &HFI = HS.getFileInfo(FE);
  HFI.IsLocallyIncluded = false;
  HFI.isPragmaOnce = false;
  HFI.LazyControllingMacro = clang::LazyIdentifierInfoPtr();
  HFI.IsValid = false;

  // Invalidate SourceManager and FileManager caches so the file
  // is re-read from disk on the next access.
  clang::FileID FID = SM.translateFile(FE);
  if (FID.isValid())
    SM.invalidateCache(FID);
  else
    FM.invalidateCache(FE);
}

void CppInterpWrapper::GetAllCppNamesWithType(TCppScope_t scope,
  CppCallback<void(const char* const*, const int*, size_t)> Callback)
{
  if (!Callback)
    return;
  
  auto* D = (clang::Decl*)scope;
  clang::DeclContext* DC;
  clang::DeclContext::decl_iterator decl;

  if (auto* TD = dyn_cast_or_null<TagDecl>(D)) {
    DC = clang::TagDecl::castToDeclContext(TD);
    decl = DC->decls_begin();
    decl++;
  } else if (auto* ND = dyn_cast_or_null<NamespaceDecl>(D)) {
    DC = clang::NamespaceDecl::castToDeclContext(ND);
    decl = DC->decls_begin();
  } else if (auto* TUD = dyn_cast_or_null<TranslationUnitDecl>(D)) {
    DC = clang::TranslationUnitDecl::castToDeclContext(TUD);
    decl = DC->decls_begin();
  } else {
    Callback(nullptr, nullptr, 0);
    return;
  }

  std::vector<std::string> names;
  std::vector<int> types;
  
  auto getDeclType = [](const clang::Decl* D) {
    return D->getKind();
    // if (llvm::isa<clang::FunctionDecl>(D))
    //   return DECL_TYPE_FUNCTION;
    // else if (llvm::isa<clang::CXXRecordDecl>(D)) {
    //   auto* RD = llvm::cast<clang::CXXRecordDecl>(D);
    //   if (RD->isClass())
    //     return DECL_TYPE_CLASS;
    //   else if (RD->isStruct())
    //     return DECL_TYPE_STRUCT;
    //   else if (RD->isUnion())
    //     return DECL_TYPE_UNION;
    // }
    // else if (llvm::isa<clang::EnumDecl>(D))
    //   return DECL_TYPE_ENUM;
    // else if (llvm::isa<clang::TypedefNameDecl>(D))
    //   return DECL_TYPE_TYPEDEF;
    // else if (llvm::isa<clang::VarDecl>(D))
    //   return DECL_TYPE_VAR;
    // else if (llvm::isa<clang::NamespaceDecl>(D))
    //   return DECL_TYPE_NAMESPACE;
    // else if (llvm::isa<clang::ClassTemplateDecl>(D))
    //   return DECL_TYPE_CLASS_TEMPLATE;
    // else if (llvm::isa<clang::FunctionTemplateDecl>(D))
    //   return DECL_TYPE_FUNCTION_TEMPLATE;
    // else if (llvm::isa<clang::VarTemplateDecl>(D))
    //   return DECL_TYPE_VAR_TEMPLATE;
    // else if (llvm::isa<clang::TemplateDecl>(D))
    //   return DECL_TYPE_TEMPLATE;
    //
    // return DECL_TYPE_UNKNOWN;
  };
  
  for (/* decl set above */; decl != DC->decls_end(); decl++) {
    if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(*decl)) {
      names.push_back(ND->getNameAsString());

      types.push_back(getDeclType(ND));
    }
  }

  std::vector<const char*> name_ptrs;
  for (const auto& name : names)
    name_ptrs.push_back(name.c_str());

  Callback(name_ptrs.data(), types.data(), name_ptrs.size());
}


void CppInterpWrapper::GetAllCppNamesWithTypeName(TCppScope_t scope,
CppCallback<void(const char* const*, const char* const*, size_t)> Callback)
{
  if (!Callback)
    return;
  
  auto* D = (clang::Decl*)scope;
  clang::DeclContext* DC;
  clang::DeclContext::decl_iterator decl;

  if (auto* TD = dyn_cast_or_null<TagDecl>(D)) {
    DC = clang::TagDecl::castToDeclContext(TD);
    decl = DC->decls_begin();
    decl++;
  } else if (auto* ND = dyn_cast_or_null<NamespaceDecl>(D)) {
    DC = clang::NamespaceDecl::castToDeclContext(ND);
    decl = DC->decls_begin();
  } else if (auto* TUD = dyn_cast_or_null<TranslationUnitDecl>(D)) {
    DC = clang::TranslationUnitDecl::castToDeclContext(TUD);
    decl = DC->decls_begin();
  } else {
    Callback(nullptr, nullptr, 0);
    return;
  }

  std::vector<std::string> names;
  std::vector<std::string> types;
  
  for (/* decl set above */; decl != DC->decls_end(); decl++) {
    if (auto* ND = llvm::dyn_cast_or_null<NamedDecl>(*decl)) {
      names.push_back(ND->getNameAsString());
      types.push_back(ND->getDeclKindName());
    }
  }

  std::vector<const char*> name_ptrs;
  std::vector<const char*> types_ptrs;
  for (int i=0;i<names.size();i++) {   
    name_ptrs.push_back(names[i].c_str());
    types_ptrs.push_back(types[i].c_str());
  }

  Callback(name_ptrs.data(), types_ptrs.data(), name_ptrs.size());
}

static const char *GetStableCStr(llvm::StringSet<> &SavedStrings, StringRef S) {
  return SavedStrings.insert(S).first->getKeyData();
}

namespace {

using SemanticTokenKind = CppInterpWrapper::SemanticTokenKind;

std::recursive_mutex& getSemanticTokenMutex() {
  static std::recursive_mutex Mutex;
  return Mutex;
}

enum class SemanticTokenChildProfile {
  InheritPch,
  Clone,
  NoPch,
  NoModules,
  StrictIsolated,
};

bool isSemanticTokenDiagEnabled() {
  static const bool Enabled = []() {
    const char* Value = std::getenv("CLING_CPPINTEROP_SEMANTIC_DIAG");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool shouldPreloadSemanticTokenLookups() {
  static const bool Enabled = []() {
    const char* Value =
        std::getenv("CLING_CPPINTEROP_SEMANTIC_PRELOAD_LOOKUPS");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool shouldReplaySemanticTokenBuildGlobalDefines() {
  static const bool Enabled = []() {
    const char* Value =
        std::getenv("CLING_CPPINTEROP_SEMANTIC_REPLAY_BUILD_GLOBAL_DEFINES");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool shouldReplaySemanticTokenMinimalWindowsApi() {
  static const bool Enabled = []() {
    const char* Value =
        std::getenv("CLING_CPPINTEROP_SEMANTIC_REPLAY_MINIMAL_WINDOWS_API");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool shouldReplaySemanticTokenMinimalWindowsApiPpOnly() {
  static const bool Enabled = []() {
    const char* Value = std::getenv(
        "CLING_CPPINTEROP_SEMANTIC_REPLAY_MINIMAL_WINDOWS_API_PP_ONLY");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool shouldReplaySemanticTokenMinimalWindowsApiDeclOnly() {
  static const bool Enabled = []() {
    const char* Value = std::getenv(
        "CLING_CPPINTEROP_SEMANTIC_REPLAY_MINIMAL_WINDOWS_API_DECL_ONLY");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

llvm::StringRef getSemanticTokenMinimalWindowsApiDeclSlice() {
  static const std::string Slice = []() {
    const char* Value = std::getenv(
        "CLING_CPPINTEROP_SEMANTIC_REPLAY_MINIMAL_WINDOWS_API_DECL_SLICE");
    return Value ? std::string(Value) : std::string();
  }();
  return Slice;
}

llvm::StringRef getSemanticTokenMinimalWindowsApiDeclFunctions() {
  static const std::string Functions = []() {
    const char* Value = std::getenv(
        "CLING_CPPINTEROP_SEMANTIC_REPLAY_MINIMAL_WINDOWS_API_DECL_FUNCTIONS");
    return Value ? std::string(Value) : std::string();
  }();
  return Functions;
}

bool shouldReplaySemanticTokenPchApiMacros() {
  static const bool Enabled = []() {
    const char* Value =
        std::getenv("CLING_CPPINTEROP_SEMANTIC_REPLAY_PCH_API_MACROS");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool shouldSkipSemanticTokenWindowsExternalDecls() {
  static const bool Enabled = []() {
    const char* Value =
        std::getenv("CLING_CPPINTEROP_SEMANTIC_SKIP_WINDOWS_EXTERNAL_DECLS");
    return Value && Value[0] != '\0' && Value[0] != '0';
  }();
  return Enabled;
}

bool isSemanticTokenWindowsDeclPath(llvm::StringRef FilePath) {
  if (FilePath.empty())
    return false;

  std::string NormalizedPath = FilePath.str();
  std::replace(NormalizedPath.begin(), NormalizedPath.end(), '\\', '/');
  llvm::StringRef PathRef(NormalizedPath);
  return PathRef.contains("/Runtime/Core/Public/Windows/") ||
         PathRef.contains("/Runtime/Core/Public/Microsoft/MinimalWindowsApi.h") ||
         PathRef.contains("/Runtime/Core/Private/Microsoft/MinimalWindowsApi.cpp") ||
         PathRef.contains("/Windows Kits/") ||
         PathRef.contains("/Windows/WindowsHWrapper.h") ||
         PathRef.contains("/Windows/MinWindows.h");
}

std::string getSemanticTokenDeclSourcePath(const Decl* D,
                                           const SourceManager& SM) {
  if (!D)
    return {};

  SourceLocation Loc = D->getLocation();
  if (Loc.isInvalid())
    return {};

  SourceLocation FileLoc = SM.getFileLoc(Loc);
  if (FileLoc.isInvalid())
    return {};

  return SM.getFilename(FileLoc).str();
}

std::string derivePchHeaderPath(llvm::StringRef ImplicitPchPath) {
  if (ImplicitPchPath.empty())
    return {};

  llvm::StringRef Path = ImplicitPchPath;
  if (Path.ends_with_insensitive(".pch"))
    Path = Path.drop_back(4);
  return Path.str();
}

std::string extractIncludedPathFromPchHeaderBySuffix(llvm::StringRef PchHeaderPath,
                                                     llvm::StringRef Suffix) {
  if (PchHeaderPath.empty())
    return {};

  auto BufferOrErr = llvm::MemoryBuffer::getFile(PchHeaderPath);
  if (!BufferOrErr)
    return {};

  for (llvm::StringRef Line : llvm::split(BufferOrErr.get()->getBuffer(), '\n')) {
    llvm::StringRef Trimmed = Line.trim();
    if (!Trimmed.starts_with("#include \""))
      continue;
    Trimmed = Trimmed.drop_front(10);
    size_t QuotePos = Trimmed.find('"');
    if (QuotePos == llvm::StringRef::npos)
      continue;
    llvm::StringRef IncludePath = Trimmed.take_front(QuotePos);
    if (IncludePath.ends_with(Suffix))
      return IncludePath.str();
  }

  return {};
}

std::string extractBuildGlobalDefinesPathFromPchHeader(llvm::StringRef PchHeaderPath) {
  return extractIncludedPathFromPchHeaderBySuffix(PchHeaderPath,
                                                  "BuildGlobalDefines.h");
}

std::string extractMinimalWindowsApiPathFromPchHeader(llvm::StringRef PchHeaderPath) {
  return extractIncludedPathFromPchHeaderBySuffix(PchHeaderPath,
                                                  "Microsoft/MinimalWindowsApi.h");
}

std::string resolveSemanticTokenReplayIncludePath(CompilerInstance& ParentCI,
                                                  llvm::StringRef IncludePath) {
  if (IncludePath.empty())
    return {};
  if (llvm::sys::path::is_absolute(IncludePath))
    return IncludePath.str();
  if (!ParentCI.hasPreprocessor())
    return IncludePath.str();

  auto Dir = ParentCI.getFileManager().getOptionalDirectoryRef(".");
  if (!Dir)
    return IncludePath.str();

  HeaderSearch& HS = ParentCI.getPreprocessor().getHeaderSearchInfo();
  SmallVector<std::pair<OptionalFileEntryRef, DirectoryEntryRef>, 1> CWD;
  CWD.push_back({std::nullopt, *Dir});
  OptionalFileEntryRef FE = HS.LookupFile(IncludePath, SourceLocation(),
                                          /*isAngled=*/false,
                                          /*FromDir=*/nullptr,
                                          /*CurDir=*/nullptr, CWD,
                                          /*SearchPath=*/nullptr,
                                          /*RelativePath=*/nullptr,
                                          /*RequestingModule=*/nullptr,
                                          /*SuggestedModule=*/nullptr,
                                          /*IsMapped=*/nullptr,
                                          /*IsFrameworkFound=*/nullptr);
  if (!FE)
    for (const auto& Entry : ParentCI.getInvocation().getHeaderSearchOpts().UserEntries) {
      llvm::SmallString<260> CandidatePath(Entry.Path);
      llvm::sys::path::append(CandidatePath, IncludePath);
      if (llvm::sys::fs::exists(CandidatePath))
        return CandidatePath.str().str();
    }
  if (!FE)
    return IncludePath.str();
  return FE->getName().str();
}

std::string resolveSemanticTokenReplayIncludePathFromRsp(llvm::StringRef PchHeaderPath,
                                                         llvm::StringRef IncludePath) {
  if (PchHeaderPath.empty() || IncludePath.empty())
    return {};

  llvm::SmallString<260> RspPath(PchHeaderPath);
  llvm::sys::path::remove_filename(RspPath);
  llvm::sys::path::append(RspPath, "ClingIncludePaths_Default.rsp");
  auto BufferOrErr = llvm::MemoryBuffer::getFile(RspPath);
  if (!BufferOrErr)
    return {};

  for (llvm::StringRef Line : llvm::split(BufferOrErr.get()->getBuffer(), '\n')) {
    llvm::StringRef Trimmed = Line.trim();
    if (!Trimmed.starts_with("-I ") && !Trimmed.starts_with("/I "))
      continue;
    Trimmed = Trimmed.drop_front(3).trim();
    if (Trimmed.size() >= 2 && Trimmed.front() == '"' && Trimmed.back() == '"')
      Trimmed = Trimmed.drop_front().drop_back();
    if (Trimmed.empty())
      continue;

    llvm::SmallString<260> CandidatePath(Trimmed);
    llvm::sys::path::append(CandidatePath, IncludePath);
    if (llvm::sys::fs::exists(CandidatePath))
      return CandidatePath.str().str();
  }

  return {};
}

bool replayBuildGlobalDefinesAsMacroInclude(CompilerInvocation& Invocation,
                                            llvm::StringRef BuildGlobalDefinesPath) {
  if (BuildGlobalDefinesPath.empty())
    return false;

  auto& PPOpts = Invocation.getPreprocessorOpts();
  PPOpts.MacroIncludes.emplace_back(BuildGlobalDefinesPath.str());
  return true;
}

unsigned replayPchApiMacros(CompilerInvocation& Invocation,
                            llvm::StringRef PchHeaderPath) {
  if (PchHeaderPath.empty())
    return 0U;

  auto BufferOrErr = llvm::MemoryBuffer::getFile(PchHeaderPath);
  if (!BufferOrErr)
    return 0U;

  unsigned ReplayedCount = 0U;
  auto& PPOpts = Invocation.getPreprocessorOpts();
  static constexpr llvm::StringLiteral AllowedApiMacros[] = {
      "CORE_API",
  };
  for (llvm::StringRef Line : llvm::split(BufferOrErr.get()->getBuffer(), '\n')) {
    llvm::StringRef Trimmed = Line.trim();
    if (!Trimmed.starts_with("#define "))
      continue;

    Trimmed = Trimmed.drop_front(8).trim();
    if (Trimmed.empty())
      continue;

    size_t SpacePos = Trimmed.find_first_of(" \t");
    llvm::StringRef Name = SpacePos == llvm::StringRef::npos
                               ? Trimmed
                               : Trimmed.take_front(SpacePos).trim();
    llvm::StringRef Value = SpacePos == llvm::StringRef::npos
                                ? llvm::StringRef()
                                : Trimmed.drop_front(SpacePos).trim();
    if (Name.empty())
      continue;

    bool IsAllowed = false;
    for (llvm::StringLiteral AllowedName : AllowedApiMacros) {
      if (Name == AllowedName) {
        IsAllowed = true;
        break;
      }
    }
    if (!IsAllowed)
      continue;

    std::string Macro = Name.str();
    if (!Value.empty()) {
      Macro += "=";
      Macro += Value.str();
    }
    PPOpts.addMacroDef(Macro);
    ++ReplayedCount;
  }

  return ReplayedCount;
}

bool replaySemanticTokenInclude(CompilerInvocation& Invocation,
                                llvm::StringRef IncludePath) {
  if (IncludePath.empty())
    return false;

  auto& PPOpts = Invocation.getPreprocessorOpts();
  PPOpts.Includes.emplace_back(IncludePath.str());
  return true;
}

bool shouldKeepSemanticTokenMinimalWindowsApiPpOnlyLine(llvm::StringRef Line) {
  llvm::StringRef Trimmed = Line.trim();
  if (Trimmed.empty())
    return true;
  if (Trimmed.starts_with("//") || Trimmed.starts_with("/*") ||
      Trimmed.starts_with("*"))
    return true;
  if (Trimmed.starts_with("#pragma") || Trimmed.starts_with("#define") ||
      Trimmed.starts_with("#undef") || Trimmed.starts_with("#ifdef") ||
      Trimmed.starts_with("#ifndef") || Trimmed.starts_with("#if") ||
      Trimmed.starts_with("#elif") || Trimmed.starts_with("#else") ||
      Trimmed.starts_with("#endif") || Trimmed.starts_with("#error") ||
      Trimmed.starts_with("#line"))
    return !Trimmed.starts_with("#include");
  return false;
}

std::string createSemanticTokenMinimalWindowsApiPpOnlyReplay(
    llvm::StringRef MinimalWindowsApiPath, unsigned& KeptLineCount,
    unsigned& DroppedLineCount) {
  KeptLineCount = 0U;
  DroppedLineCount = 0U;
  if (MinimalWindowsApiPath.empty())
    return {};

  auto BufferOrErr = llvm::MemoryBuffer::getFile(MinimalWindowsApiPath);
  if (!BufferOrErr)
    return {};

  llvm::SmallString<260> TempPath;
  if (llvm::sys::fs::createTemporaryFile("semantic-token-minwin-pp-only", "h",
                                         TempPath))
    return {};

  std::error_code EC;
  llvm::raw_fd_ostream OS(TempPath, EC);
  if (EC)
    return {};

  for (llvm::StringRef Line : llvm::split(BufferOrErr.get()->getBuffer(), '\n')) {
    if (shouldKeepSemanticTokenMinimalWindowsApiPpOnlyLine(Line)) {
      OS << Line << '\n';
      ++KeptLineCount;
    } else {
      ++DroppedLineCount;
    }
  }
  OS.flush();
  return TempPath.str().str();
}

bool shouldKeepSemanticTokenMinimalWindowsApiDeclOnlyLine(llvm::StringRef Line) {
  llvm::StringRef Trimmed = Line.trim();
  if (Trimmed.empty())
    return false;
  if (Trimmed.starts_with("//") || Trimmed.starts_with("/*") ||
      Trimmed.starts_with("*"))
    return false;
  if (Trimmed.starts_with("#") || Trimmed.starts_with("PRAGMA_"))
    return false;
  return true;
}

std::string createSemanticTokenMinimalWindowsApiDeclOnlyReplay(
    llvm::StringRef MinimalWindowsApiPath, unsigned& KeptLineCount,
    unsigned& DroppedLineCount) {
  KeptLineCount = 0U;
  DroppedLineCount = 0U;
  if (MinimalWindowsApiPath.empty())
    return {};

  auto BufferOrErr = llvm::MemoryBuffer::getFile(MinimalWindowsApiPath);
  if (!BufferOrErr)
    return {};

  llvm::SmallString<260> TempPath;
  if (llvm::sys::fs::createTemporaryFile("semantic-token-minwin-decl-only", "h",
                                         TempPath))
    return {};

  std::error_code EC;
  llvm::raw_fd_ostream OS(TempPath, EC);
  if (EC)
    return {};

  OS << "#define MINIMAL_WINDOWS_API CORE_API\n";
  OS << "#define WINAPI __stdcall\n";

  enum class DeclSliceMode {
    Full,
    Types,
    ApiFunctions,
    ApiSync,
    ApiCritical,
    ApiCriticalFirst,
    ApiCriticalSecond,
    ApiSrwLock,
    ApiSrwLockFirst,
    ApiSrwLockSecond,
    ApiIo,
    ApiTls,
    ApiMisc,
    ApiModules,
    ApiLoadLibrary,
    ApiFreeLibrary,
    ApiSystem,
    MirrorStructs,
    InlineWrappers,
  };

  const DeclSliceMode SliceMode = [&]() {
    llvm::StringRef Slice = getSemanticTokenMinimalWindowsApiDeclSlice().trim();
    if (Slice.equals_insensitive("types"))
      return DeclSliceMode::Types;
    if (Slice.equals_insensitive("api-functions"))
      return DeclSliceMode::ApiFunctions;
    if (Slice.equals_insensitive("api-sync"))
      return DeclSliceMode::ApiSync;
    if (Slice.equals_insensitive("api-critical"))
      return DeclSliceMode::ApiCritical;
    if (Slice.equals_insensitive("api-critical-first"))
      return DeclSliceMode::ApiCriticalFirst;
    if (Slice.equals_insensitive("api-critical-second"))
      return DeclSliceMode::ApiCriticalSecond;
    if (Slice.equals_insensitive("api-srwlock"))
      return DeclSliceMode::ApiSrwLock;
    if (Slice.equals_insensitive("api-srwlock-first"))
      return DeclSliceMode::ApiSrwLockFirst;
    if (Slice.equals_insensitive("api-srwlock-second"))
      return DeclSliceMode::ApiSrwLockSecond;
    if (Slice.equals_insensitive("api-io"))
      return DeclSliceMode::ApiIo;
    if (Slice.equals_insensitive("api-tls"))
      return DeclSliceMode::ApiTls;
    if (Slice.equals_insensitive("api-misc"))
      return DeclSliceMode::ApiMisc;
    if (Slice.equals_insensitive("api-modules"))
      return DeclSliceMode::ApiModules;
    if (Slice.equals_insensitive("api-loadlibrary"))
      return DeclSliceMode::ApiLoadLibrary;
    if (Slice.equals_insensitive("api-freelibrary"))
      return DeclSliceMode::ApiFreeLibrary;
    if (Slice.equals_insensitive("api-system"))
      return DeclSliceMode::ApiSystem;
    if (Slice.equals_insensitive("mirror-structs"))
      return DeclSliceMode::MirrorStructs;
    if (Slice.equals_insensitive("inline-wrappers"))
      return DeclSliceMode::InlineWrappers;
    return DeclSliceMode::Full;
  }();

  llvm::SmallVector<std::string, 32> ForwardDeclLines;
  llvm::SmallVector<std::string, 64> TypeLines;
  llvm::SmallVector<std::string, 64> ApiFunctionLines;
  llvm::SmallVector<std::string, 16> MirrorStructLines;
  llvm::SmallVector<std::string, 64> InlineWrapperLines;

  bool SeenNamespaceWindows = false;
  bool InNamespaceWindows = false;
  bool CollectingSrwLockBlock = false;
  bool CollectingInlineBlock = false;
  int InlineBraceDepth = 0;

  for (llvm::StringRef RawLine : llvm::split(BufferOrErr.get()->getBuffer(), '\n')) {
    llvm::StringRef Line = RawLine;
    llvm::StringRef Trimmed = Line.trim();

    if (Trimmed == "namespace Windows") {
      SeenNamespaceWindows = true;
      continue;
    }
    if (SeenNamespaceWindows && Trimmed == "{") {
      InNamespaceWindows = true;
      SeenNamespaceWindows = false;
      continue;
    }
    if (InNamespaceWindows && Trimmed == "}") {
      InNamespaceWindows = false;
      continue;
    }

    if (!InNamespaceWindows) {
      if (shouldKeepSemanticTokenMinimalWindowsApiDeclOnlyLine(Line) &&
          (Trimmed.starts_with("struct ") || Trimmed.starts_with("union "))) {
        ForwardDeclLines.push_back(Line.str());
        ++KeptLineCount;
      } else if (!Trimmed.empty() &&
                 shouldKeepSemanticTokenMinimalWindowsApiDeclOnlyLine(Line)) {
        ++DroppedLineCount;
      } else if (!Trimmed.empty()) {
        ++DroppedLineCount;
      }
      continue;
    }

    if (CollectingInlineBlock) {
      InlineWrapperLines.push_back(Line.str());
      InlineBraceDepth += static_cast<int>(Line.count('{'));
      InlineBraceDepth -= static_cast<int>(Line.count('}'));
      ++KeptLineCount;
      if (InlineBraceDepth <= 0)
        CollectingInlineBlock = false;
      continue;
    }

    if (CollectingSrwLockBlock) {
      TypeLines.push_back(Line.str());
      ++KeptLineCount;
      if (Trimmed == "};")
        CollectingSrwLockBlock = false;
      continue;
    }

    if (!shouldKeepSemanticTokenMinimalWindowsApiDeclOnlyLine(Line)) {
      if (!Trimmed.empty())
        ++DroppedLineCount;
      continue;
    }

    if (Trimmed.starts_with("typedef ") ||
        Trimmed.starts_with("static constexpr ")) {
      TypeLines.push_back(Line.str());
      ++KeptLineCount;
      continue;
    }
    if (Trimmed.starts_with("struct SRWLOCK")) {
      TypeLines.push_back(Line.str());
      ++KeptLineCount;
      CollectingSrwLockBlock = true;
      continue;
    }
    if (Trimmed.starts_with("MINIMAL_WINDOWS_API ")) {
      ApiFunctionLines.push_back(Line.str());
      ++KeptLineCount;
      continue;
    }
    if (Trimmed.starts_with("struct CRITICAL_SECTION") ||
        Trimmed.starts_with("struct OVERLAPPED") ||
        Trimmed.starts_with("union LARGE_INTEGER")) {
      MirrorStructLines.push_back(Line.str());
      ++KeptLineCount;
      continue;
    }
    if (Trimmed.starts_with("FORCEINLINE ")) {
      InlineWrapperLines.push_back(Line.str());
      InlineBraceDepth = static_cast<int>(Line.count('{')) -
                         static_cast<int>(Line.count('}'));
      CollectingInlineBlock = true;
      ++KeptLineCount;
      if (InlineBraceDepth <= 0)
        CollectingInlineBlock = false;
      continue;
    }

    ++DroppedLineCount;
  }

  for (const std::string& Line : ForwardDeclLines)
    OS << Line << '\n';

  OS << "namespace Windows\n{\n";
  auto EmitLines = [&](const llvm::SmallVectorImpl<std::string>& Lines) {
    for (const std::string& EmittedLine : Lines)
      OS << EmittedLine << '\n';
  };
  auto EmitFilteredApiFunctionLines = [&](llvm::function_ref<bool(llvm::StringRef)> Predicate) {
    for (const std::string& EmittedLine : ApiFunctionLines) {
      if (Predicate(EmittedLine))
        OS << EmittedLine << '\n';
    }
  };

  llvm::SmallVector<std::string, 8> ExplicitApiFunctionPatterns;
  if (!getSemanticTokenMinimalWindowsApiDeclFunctions().trim().empty()) {
    llvm::SmallVector<llvm::StringRef, 8> RequestedApiFunctions;
    getSemanticTokenMinimalWindowsApiDeclFunctions().split(RequestedApiFunctions,
                                                           ',', -1, false);
    for (llvm::StringRef RequestedApiFunction : RequestedApiFunctions) {
      RequestedApiFunction = RequestedApiFunction.trim();
      if (RequestedApiFunction.empty())
        continue;
      ExplicitApiFunctionPatterns.push_back(
          (" WINAPI " + RequestedApiFunction + "(").str());
    }
  }

  EmitLines(TypeLines);
  if (!ExplicitApiFunctionPatterns.empty()) {
    EmitFilteredApiFunctionLines([&](llvm::StringRef Line) {
      for (const std::string& Pattern : ExplicitApiFunctionPatterns) {
        if (Line.contains(Pattern))
          return true;
      }
      return false;
    });
  } else {
    switch (SliceMode) {
    case DeclSliceMode::Full:
      EmitLines(ApiFunctionLines);
      EmitLines(MirrorStructLines);
      EmitLines(InlineWrapperLines);
      break;
    case DeclSliceMode::Types:
      break;
    case DeclSliceMode::ApiFunctions:
      EmitLines(ApiFunctionLines);
      break;
    case DeclSliceMode::ApiSync:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("CriticalSection") || Line.contains("SRWLock");
      });
      break;
    case DeclSliceMode::ApiCritical:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("CriticalSection");
      });
      break;
    case DeclSliceMode::ApiCriticalFirst:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains(" WINAPI InitializeCriticalSection(") ||
               Line.contains(" WINAPI InitializeCriticalSectionAndSpinCount(") ||
               Line.contains(" WINAPI SetCriticalSectionSpinCount(") ||
               Line.contains(" WINAPI TryEnterCriticalSection(");
      });
      break;
    case DeclSliceMode::ApiCriticalSecond:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains(" WINAPI EnterCriticalSection(") ||
               Line.contains(" WINAPI LeaveCriticalSection(") ||
               Line.contains(" WINAPI DeleteCriticalSection(");
      });
      break;
    case DeclSliceMode::ApiSrwLock:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("SRWLock");
      });
      break;
    case DeclSliceMode::ApiSrwLockFirst:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains(" WINAPI InitializeSRWLock(") ||
               Line.contains(" WINAPI AcquireSRWLockShared(") ||
               Line.contains(" WINAPI ReleaseSRWLockShared(") ||
               Line.contains(" WINAPI AcquireSRWLockExclusive(");
      });
      break;
    case DeclSliceMode::ApiSrwLockSecond:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains(" WINAPI ReleaseSRWLockExclusive(") ||
               Line.contains(" WINAPI TryAcquireSRWLockExclusive(") ||
               Line.contains(" WINAPI TryAcquireSRWLockShared(");
      });
      break;
    case DeclSliceMode::ApiIo:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("ConnectNamedPipe") ||
               Line.contains("GetOverlappedResult") ||
               Line.contains("WriteFile") || Line.contains("ReadFile");
      });
      break;
    case DeclSliceMode::ApiTls:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("Tls") || Line.contains("Fls");
      });
      break;
    case DeclSliceMode::ApiMisc:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("LoadLibraryW") || Line.contains("FreeLibrary") ||
               Line.contains("QueryPerformanceCounter") ||
               Line.contains("GetCurrentThreadId") ||
               Line.contains("IsProcessorFeaturePresent");
      });
      break;
    case DeclSliceMode::ApiModules:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("LoadLibraryW") || Line.contains("FreeLibrary");
      });
      break;
    case DeclSliceMode::ApiLoadLibrary:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains(" WINAPI LoadLibraryW(");
      });
      break;
    case DeclSliceMode::ApiFreeLibrary:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains(" WINAPI FreeLibrary(");
      });
      break;
    case DeclSliceMode::ApiSystem:
      EmitFilteredApiFunctionLines([](llvm::StringRef Line) {
        return Line.contains("QueryPerformanceCounter") ||
               Line.contains("GetCurrentThreadId") ||
               Line.contains("IsProcessorFeaturePresent");
      });
      break;
    case DeclSliceMode::MirrorStructs:
      EmitLines(MirrorStructLines);
      break;
    case DeclSliceMode::InlineWrappers:
      EmitLines(ApiFunctionLines);
      EmitLines(MirrorStructLines);
      EmitLines(InlineWrapperLines);
      break;
    }
  }
  OS << "}\n";

  OS.flush();
  return TempPath.str().str();
}

std::string deriveMinimalWindowsApiIncludeRoot(llvm::StringRef MinimalWindowsApiPath) {
  if (MinimalWindowsApiPath.empty())
    return {};

  llvm::SmallString<260> IncludeRoot(MinimalWindowsApiPath);
  llvm::sys::path::remove_filename(IncludeRoot);
  if (llvm::sys::path::filename(IncludeRoot).equals_insensitive("Microsoft"))
    llvm::sys::path::remove_filename(IncludeRoot);
  return IncludeRoot.str().str();
}

bool replaySemanticTokenIncludeRoot(CompilerInvocation& Invocation,
                                    llvm::StringRef IncludeRoot) {
  if (IncludeRoot.empty())
    return false;

  auto& HSOpts = Invocation.getHeaderSearchOpts();
  HSOpts.AddPath(IncludeRoot, frontend::Angled,
                 /*IsFramework=*/false,
                 /*IgnoreSysRoot=*/true);
  return true;
}

void logSemanticTokenDiag(const llvm::Twine& Message) {
  if (!isSemanticTokenDiagEnabled())
    return;
  llvm::errs() << "[CppInterOpSemanticDiag] " << Message << "\n";
}

llvm::StringRef getSemanticTokenMacroName(const std::pair<std::string, bool>& Macro) {
  llvm::StringRef Text(Macro.first);
  if (Macro.second)
    return Text.trim();

  size_t EqualsPos = Text.find('=');
  if (EqualsPos == llvm::StringRef::npos)
    return Text.trim();
  return Text.take_front(EqualsPos).trim();
}

std::string summarizeSemanticTokenMacroPresence(const PreprocessorOptions& PPOpts) {
  unsigned UndefCount = 0U;
  std::set<std::string> UniqueNames;
  bool HasWithEditor = false;
  bool HasWithEngine = false;
  bool HasIsProgram = false;
  bool HasUbtCompiledPlatform = false;
  bool HasUeBuildDebug = false;
  bool HasUeBuildDevelopment = false;
  bool HasUeBuildTest = false;
  bool HasUeBuildShipping = false;

  for (const auto& Macro : PPOpts.Macros) {
    if (Macro.second)
      ++UndefCount;

    llvm::StringRef Name = getSemanticTokenMacroName(Macro);
    if (Name.empty())
      continue;
    UniqueNames.insert(Name.str());
    HasWithEditor |= Name == "WITH_EDITOR";
    HasWithEngine |= Name == "WITH_ENGINE";
    HasIsProgram |= Name == "IS_PROGRAM";
    HasUbtCompiledPlatform |= Name == "UBT_COMPILED_PLATFORM";
    HasUeBuildDebug |= Name == "UE_BUILD_DEBUG";
    HasUeBuildDevelopment |= Name == "UE_BUILD_DEVELOPMENT";
    HasUeBuildTest |= Name == "UE_BUILD_TEST";
    HasUeBuildShipping |= Name == "UE_BUILD_SHIPPING";
  }

  std::string Summary;
  llvm::raw_string_ostream OS(Summary);
  OS << " macros=" << PPOpts.Macros.size()
     << " macro_undefs=" << UndefCount
     << " macro_unique_names=" << UniqueNames.size()
     << " has_WITH_EDITOR=" << (HasWithEditor ? 1 : 0)
     << " has_WITH_ENGINE=" << (HasWithEngine ? 1 : 0)
     << " has_IS_PROGRAM=" << (HasIsProgram ? 1 : 0)
     << " has_UBT_COMPILED_PLATFORM=" << (HasUbtCompiledPlatform ? 1 : 0)
     << " has_UE_BUILD_DEBUG=" << (HasUeBuildDebug ? 1 : 0)
     << " has_UE_BUILD_DEVELOPMENT=" << (HasUeBuildDevelopment ? 1 : 0)
     << " has_UE_BUILD_TEST=" << (HasUeBuildTest ? 1 : 0)
     << " has_UE_BUILD_SHIPPING=" << (HasUeBuildShipping ? 1 : 0);
  return OS.str();
}

template <typename IterT>
void logSemanticTokenDiagEntries(llvm::StringRef Prefix, IterT Begin, IterT End) {
  if (!isSemanticTokenDiagEnabled())
    return;

  for (auto It = Begin; It != End; ++It)
    logSemanticTokenDiag(llvm::Twine(Prefix) + It->second);
}

SemanticTokenChildProfile getSemanticTokenChildProfile() {
  static const SemanticTokenChildProfile Profile = []() {
    const char* Value = std::getenv("CLING_CPPINTEROP_SEMANTIC_CHILD_PROFILE");
    if (!Value || Value[0] == '\0')
      return SemanticTokenChildProfile::Clone;

    const llvm::StringRef ProfileName(Value);
    if (ProfileName.equals_insensitive("inherit-pch") ||
        ProfileName.equals_insensitive("inherit"))
      return SemanticTokenChildProfile::InheritPch;
    if (ProfileName.equals_insensitive("no-pch"))
      return SemanticTokenChildProfile::NoPch;
    if (ProfileName.equals_insensitive("no-modules"))
      return SemanticTokenChildProfile::NoModules;
    if (ProfileName.equals_insensitive("strict-isolated"))
      return SemanticTokenChildProfile::StrictIsolated;
    return SemanticTokenChildProfile::Clone;
  }();
  return Profile;
}

llvm::StringRef getSemanticTokenChildProfileName(SemanticTokenChildProfile Profile) {
  switch (Profile) {
  case SemanticTokenChildProfile::InheritPch:
    return "inherit-pch";
  case SemanticTokenChildProfile::Clone:
    return "clone";
  case SemanticTokenChildProfile::NoPch:
    return "no-pch";
  case SemanticTokenChildProfile::NoModules:
    return "no-modules";
  case SemanticTokenChildProfile::StrictIsolated:
    return "strict-isolated";
  }
  return "clone";
}

void sanitizeSemanticTokenInvocation(CompilerInvocation& Invocation,
                                     SemanticTokenChildProfile Profile) {
  auto& PPOpts = Invocation.getPreprocessorOpts();
  auto& HSOpts = Invocation.getHeaderSearchOpts();

  const auto ClearPchState = [&]() {
    PPOpts.ImplicitPCHInclude.clear();
    PPOpts.PCHThroughHeader.clear();
    PPOpts.ChainedIncludes.clear();
    PPOpts.PrecompiledPreambleBytes = {0U, false};
    PPOpts.GeneratePreamble = false;
  };

  const auto ClearModuleState = [&]() {
    HSOpts.ModuleCachePath.clear();
    HSOpts.ModuleUserBuildPath.clear();
    HSOpts.PrebuiltModuleFiles.clear();
    HSOpts.PrebuiltModulePaths.clear();
    HSOpts.ImplicitModuleMaps = false;
    HSOpts.EnablePrebuiltImplicitModules = false;
  };

  const bool HasInheritedImplicitPch = !PPOpts.ImplicitPCHInclude.empty();

  switch (Profile) {
  case SemanticTokenChildProfile::InheritPch:
    break;
  case SemanticTokenChildProfile::Clone:
    if (HasInheritedImplicitPch) {
      logSemanticTokenDiag(
          llvm::Twine("Clone profile clearing inherited implicit PCH for child parse: ") +
          PPOpts.ImplicitPCHInclude);
      ClearPchState();
    }
    break;
  case SemanticTokenChildProfile::NoPch:
    ClearPchState();
    break;
  case SemanticTokenChildProfile::NoModules:
    ClearModuleState();
    break;
  case SemanticTokenChildProfile::StrictIsolated:
    ClearPchState();
    ClearModuleState();
    PPOpts.Includes.clear();
    PPOpts.MacroIncludes.clear();
    break;
  }
}

void logSemanticTokenInvocationState(llvm::StringRef Label,
                                     const CompilerInvocation& Invocation) {
  if (!isSemanticTokenDiagEnabled())
    return;

  const auto& PPOpts = Invocation.getPreprocessorOpts();
  const auto& HSOpts = Invocation.getHeaderSearchOpts();
  logSemanticTokenDiag(llvm::Twine(Label) + " implicit_pch=" +
                       (PPOpts.ImplicitPCHInclude.empty()
                            ? llvm::Twine("<empty>")
                            : llvm::Twine(PPOpts.ImplicitPCHInclude)) +
                       " pch_through_header=" +
                       (PPOpts.PCHThroughHeader.empty()
                            ? llvm::Twine("<empty>")
                            : llvm::Twine(PPOpts.PCHThroughHeader)) +
                       " chained_includes=" +
                       llvm::Twine(PPOpts.ChainedIncludes.size()) +
                       " includes=" + llvm::Twine(PPOpts.Includes.size()) +
                       " macro_includes=" +
                       llvm::Twine(PPOpts.MacroIncludes.size()) +
                       summarizeSemanticTokenMacroPresence(PPOpts) +
                       " module_cache_path=" +
                       (HSOpts.ModuleCachePath.empty()
                            ? llvm::Twine("<empty>")
                            : llvm::Twine(HSOpts.ModuleCachePath)) +
                       " prebuilt_module_paths=" +
                       llvm::Twine(HSOpts.PrebuiltModulePaths.size()));
}

unsigned semanticTokenKindPriority(SemanticTokenKind Kind) {
  switch (Kind) {
  case SemanticTokenKind::Field:
    return 0U;
  case SemanticTokenKind::Parameter:
    return 1U;
  case SemanticTokenKind::Variable:
    return 2U;
  case SemanticTokenKind::Constructor:
    return 3U;
  case SemanticTokenKind::Method:
    return 4U;
  case SemanticTokenKind::Function:
    return 5U;
  case SemanticTokenKind::TypeAlias:
    return 6U;
  case SemanticTokenKind::Template:
    return 7U;
  case SemanticTokenKind::Class:
    return 8U;
  case SemanticTokenKind::Struct:
    return 9U;
  case SemanticTokenKind::Union:
    return 10U;
  case SemanticTokenKind::Enum:
    return 11U;
  case SemanticTokenKind::Namespace:
    return 12U;
  case SemanticTokenKind::Macro:
    return 13U;
  case SemanticTokenKind::Unknown:
    return 14U;
  }

  return 14U;
}

SemanticTokenKind toSemanticTokenKind(const NamedDecl* Decl) {
  if (!Decl)
    return SemanticTokenKind::Unknown;

  if (const auto* USD = dyn_cast<UsingShadowDecl>(Decl)) {
    if (const NamedDecl* Target = USD->getTargetDecl())
      Decl = Target;
  }

  if (const auto* TD = dyn_cast<TemplateDecl>(Decl)) {
    if (const NamedDecl* Templated = TD->getTemplatedDecl())
      Decl = Templated;
    else
      return SemanticTokenKind::Template;
  }

  if (isa<NamespaceDecl, NamespaceAliasDecl, UsingDirectiveDecl>(Decl))
    return SemanticTokenKind::Namespace;
  if (isa<CXXConstructorDecl>(Decl))
    return SemanticTokenKind::Constructor;
  if (isa<CXXMethodDecl>(Decl))
    return SemanticTokenKind::Method;
  if (isa<FunctionDecl>(Decl))
    return SemanticTokenKind::Function;
  if (isa<FieldDecl, IndirectFieldDecl>(Decl))
    return SemanticTokenKind::Field;
  if (isa<ParmVarDecl>(Decl))
    return SemanticTokenKind::Parameter;
  if (isa<TypeAliasDecl, TypeAliasTemplateDecl, TypedefNameDecl>(Decl))
    return SemanticTokenKind::TypeAlias;
  if (isa<TemplateTypeParmDecl, TemplateTemplateParmDecl, NonTypeTemplateParmDecl,
          ClassTemplateDecl, FunctionTemplateDecl, VarTemplateDecl>(Decl))
    return SemanticTokenKind::Template;
  if (isa<EnumDecl, EnumConstantDecl>(Decl))
    return SemanticTokenKind::Enum;
  if (const auto* RD = dyn_cast<RecordDecl>(Decl)) {
    switch (RD->getTagKind()) {
    case TagTypeKind::Struct:
      return SemanticTokenKind::Struct;
    case TagTypeKind::Union:
      return SemanticTokenKind::Union;
    case TagTypeKind::Class:
      return SemanticTokenKind::Class;
    case TagTypeKind::Enum:
      return SemanticTokenKind::Enum;
    case TagTypeKind::Interface:
      return SemanticTokenKind::Class;
    }
  }
  if (isa<VarDecl, BindingDecl>(Decl))
    return SemanticTokenKind::Variable;
  return SemanticTokenKind::Unknown;
}

struct SemanticTokenRecord {
  unsigned line = 1U;
  unsigned column = 1U;
  unsigned length = 0U;
  SemanticTokenKind kind = SemanticTokenKind::Unknown;
  std::string spelling;
  std::string qualifiedName;

  bool contains(unsigned Line, unsigned Column) const {
    return line == Line && Column >= column && Column < (column + length);
  }
};

bool isBetterSymbolMatch(const SemanticTokenRecord& Candidate,
                         const SemanticTokenRecord& CurrentBest,
                         unsigned RequestedColumn) {
  const bool CandidateStartsAtCursor = Candidate.column == RequestedColumn;
  const bool BestStartsAtCursor = CurrentBest.column == RequestedColumn;
  if (CandidateStartsAtCursor != BestStartsAtCursor)
    return CandidateStartsAtCursor;

  if (Candidate.length != CurrentBest.length)
    return Candidate.length < CurrentBest.length;

  const unsigned CandidatePriority = semanticTokenKindPriority(Candidate.kind);
  const unsigned BestPriority = semanticTokenKindPriority(CurrentBest.kind);
  if (CandidatePriority != BestPriority)
    return CandidatePriority < BestPriority;

  if (Candidate.column != CurrentBest.column)
    return Candidate.column > CurrentBest.column;

  return Candidate.qualifiedName.size() > CurrentBest.qualifiedName.size();
}

class SemanticTokenExternalSource : public clang::ExternalASTSource {
public:
  SemanticTokenExternalSource(ASTContext& ChildASTCtxt, FileManager& ChildFM,
                              ASTContext& ParentASTCtxt, FileManager& ParentFM)
      : ChildTUDeclCtxt(ChildASTCtxt.getTranslationUnitDecl()),
        ParentASTCtxt(ParentASTCtxt),
        ParentTUDeclCtxt(ParentASTCtxt.getTranslationUnitDecl()),
        Importer(std::make_unique<ASTImporter>(ChildASTCtxt, ChildFM,
                                               ParentASTCtxt, ParentFM,
                                               /*MinimalImport=*/true)) {}

  bool FindExternalVisibleDeclsByName(const DeclContext* DC,
                                      DeclarationName Name,
                                      const DeclContext* OriginalDC) override {
    (void)OriginalDC;

    const DeclContext* ChildLookupContext =
        DC ? DC->getPrimaryContext() : ChildTUDeclCtxt;
    const DeclContext* ParentLookupContext =
        findMatchingParentDeclContext(ChildLookupContext);

    IdentifierTable& ParentIdTable = ParentASTCtxt.Idents;
    auto ParentDeclName =
        DeclarationName(&(ParentIdTable.get(Name.getAsString())));

    DeclContext::lookup_result ParentLookup =
        const_cast<DeclContext*>(ParentLookupContext)->lookup(ParentDeclName);
    if (ParentLookup.empty()) {
      SetNoExternalVisibleDeclsForName(ChildLookupContext, Name);
      return false;
    }

    llvm::SmallVector<NamedDecl*, 8> ImportedDecls;
    std::set<const CXXRecordDecl*> ImportedRecordContexts;
    std::string RepresentativeParentSourcePath;
    const auto ShouldSkipParentDecl = [&](const Decl* ParentDecl) {
      if (!shouldSkipSemanticTokenWindowsExternalDecls() || !ParentDecl)
        return false;
      std::string SourcePath = getSemanticTokenDeclSourcePath(
          ParentDecl, ParentASTCtxt.getSourceManager());
      const bool ShouldSkip = isSemanticTokenWindowsDeclPath(SourcePath);
      if (ShouldSkip)
        logSemanticTokenDiag(llvm::Twine("Skip external decl name=") +
                             cast<NamedDecl>(ParentDecl)->getNameAsString() +
                             " path=" + SourcePath);
      return ShouldSkip;
    };
    std::function<CXXRecordDecl*(const CXXRecordDecl*)> ImportRecordDefinition =
        [&](const CXXRecordDecl* ParentRecord) -> CXXRecordDecl* {
      if (!ParentRecord)
        return nullptr;

      if (ShouldSkipParentDecl(ParentRecord))
        return nullptr;

      if (const auto* Definition = ParentRecord->getDefinition())
        ParentRecord = Definition;

      if (ShouldSkipParentDecl(ParentRecord))
        return nullptr;

      if (!ImportedRecordContexts.insert(ParentRecord).second) {
        auto ImportedRecordOrErr = Importer->Import(ParentRecord);
        if (!ImportedRecordOrErr) {
          llvm::consumeError(ImportedRecordOrErr.takeError());
          return nullptr;
        }

        const Decl* ImportedDecl = *ImportedRecordOrErr;
        return const_cast<CXXRecordDecl*>(dyn_cast<CXXRecordDecl>(ImportedDecl));
      }

      auto ImportedRecordOrErr = Importer->Import(ParentRecord);
      if (!ImportedRecordOrErr) {
        llvm::consumeError(ImportedRecordOrErr.takeError());
        return nullptr;
      }

      const Decl* ImportedDecl = *ImportedRecordOrErr;
      auto* ImportedRecord = const_cast<CXXRecordDecl*>(
          dyn_cast<CXXRecordDecl>(ImportedDecl));
      if (!ImportedRecord)
        return nullptr;

      if (auto Err =
              Importer->ImportDefinition(const_cast<CXXRecordDecl*>(ParentRecord))) {
        consumeError(std::move(Err));
        return ImportedRecord;
      }

      ImportedRecord->setHasLoadedFieldsFromExternalStorage(true);
      ImportedRecord->setHasExternalVisibleStorage(true);

      if (const auto* Definition = ParentRecord->getDefinition()) {
        for (const auto& Base : Definition->bases()) {
          if (const auto* BaseRecord = Base.getType()->getAsCXXRecordDecl())
            ImportRecordDefinition(BaseRecord);
        }
      }

      return ImportedRecord;
    };

    const auto ImportReferencedRecordDefinition = [&](const NamedDecl* ParentDecl) {
      const auto* Value = dyn_cast<ValueDecl>(ParentDecl);
      if (!Value)
        return;

      QualType ValueType = Value->getType();
      if (ValueType.isNull())
        return;

      if (ValueType->isPointerType())
        ValueType = ValueType->getPointeeType();

      const auto* Record = ValueType->getAsCXXRecordDecl();
      CXXRecordDecl* ImportedRecord = ImportRecordDefinition(Record);
      (void)ImportedRecord;
    };

    for (NamedDecl* ParentDecl : ParentLookup) {
      if (ShouldSkipParentDecl(ParentDecl))
        continue;

      if (RepresentativeParentSourcePath.empty())
        RepresentativeParentSourcePath = getSemanticTokenDeclSourcePath(
            ParentDecl, ParentASTCtxt.getSourceManager());

      auto DeclOrErr = Importer->Import(ParentDecl);
      if (!DeclOrErr) {
        llvm::consumeError(DeclOrErr.takeError());
        continue;
      }

      auto* ImportedNamedDecl = dyn_cast<NamedDecl>(*DeclOrErr);
      if (!ImportedNamedDecl)
        continue;

      ImportedDecls.push_back(ImportedNamedDecl);

      if (auto* ImportedRecord = dyn_cast<CXXRecordDecl>(ImportedNamedDecl)) {
        ImportedRecord = ImportRecordDefinition(cast<CXXRecordDecl>(ParentDecl));
        if (!ImportedRecord)
          continue;
        continue;
      }

      ImportReferencedRecordDefinition(ParentDecl);
    }

    if (ImportedDecls.empty()) {
      SetNoExternalVisibleDeclsForName(ChildLookupContext, Name);
      return false;
    }

    SetExternalVisibleDeclsForName(ChildLookupContext, Name, ImportedDecls);
    logSemanticTokenDiag(llvm::Twine("Imported external decls for name=") +
                         Name.getAsString() + " count=" +
                         llvm::Twine(ImportedDecls.size()) + " path=" +
                         (RepresentativeParentSourcePath.empty()
                              ? llvm::Twine("<unknown>")
                              : llvm::Twine(RepresentativeParentSourcePath)));
    return true;
  }

  void completeVisibleDeclsMap(const clang::DeclContext* ChildDeclContext) override {
    assert(ChildDeclContext && ChildDeclContext == ChildTUDeclCtxt &&
           "No child decl context!");

    if (!ChildDeclContext->hasExternalVisibleStorage())
      return;

    for (auto* DeclCtxt = ParentTUDeclCtxt; DeclCtxt != nullptr;
         DeclCtxt = DeclCtxt->getPreviousDecl()) {
      for (auto& IDeclContext : DeclCtxt->decls()) {
        if (!llvm::isa<NamedDecl>(IDeclContext))
          continue;

        NamedDecl* Decl = llvm::cast<NamedDecl>(IDeclContext);
        if (shouldSkipSemanticTokenWindowsExternalDecls() &&
            isSemanticTokenWindowsDeclPath(getSemanticTokenDeclSourcePath(
                Decl, ParentASTCtxt.getSourceManager())))
          continue;

        auto DeclOrErr = Importer->Import(Decl);
        if (!DeclOrErr) {
          llvm::consumeError(DeclOrErr.takeError());
          continue;
        }

        if (!llvm::isa<NamedDecl>(*DeclOrErr))
          continue;

        NamedDecl* ImportedNamedDecl = llvm::cast<NamedDecl>(*DeclOrErr);
        SetExternalVisibleDeclsForName(ChildDeclContext,
                                       ImportedNamedDecl->getDeclName(),
                                       ImportedNamedDecl);

        if (!llvm::isa<CXXRecordDecl>(ImportedNamedDecl))
          continue;

        auto* Record = llvm::cast<CXXRecordDecl>(ImportedNamedDecl);
        if (auto Err = Importer->ImportDefinition(Decl)) {
          consumeError(std::move(Err));
          continue;
        }

        Record->setHasLoadedFieldsFromExternalStorage(true);
        for (auto* Method : Record->methods())
          SetExternalVisibleDeclsForName(ChildDeclContext,
                                         Method->getDeclName(), Method);
      }
      const_cast<clang::DeclContext*>(ChildDeclContext)
          ->setHasExternalLexicalStorage(false);
    }
  }

private:
  const DeclContext* findMatchingParentDeclContext(const DeclContext* ChildDC) const {
    if (!ChildDC || ChildDC == ChildTUDeclCtxt || ChildDC->isTranslationUnit())
      return ParentTUDeclCtxt;

    const auto* ChildNamedDecl = dyn_cast<NamedDecl>(ChildDC);
    if (!ChildNamedDecl || ChildNamedDecl->getName().empty())
      return ParentTUDeclCtxt;

    IdentifierTable& ParentIdTable = ParentASTCtxt.Idents;
    DeclarationName ParentDeclName(
        &(ParentIdTable.get(ChildNamedDecl->getNameAsString())));
    const std::string QualifiedName = ChildNamedDecl->getQualifiedNameAsString();
    for (NamedDecl* ParentDecl : ParentTUDeclCtxt->lookup(ParentDeclName)) {
      const auto* ParentContext = dyn_cast<DeclContext>(ParentDecl);
      if (!ParentContext)
        continue;
      if (ParentDecl->getQualifiedNameAsString() == QualifiedName)
        return ParentContext->getPrimaryContext();
    }

    return ParentTUDeclCtxt;
  }

  TranslationUnitDecl* ChildTUDeclCtxt;
  ASTContext& ParentASTCtxt;
  TranslationUnitDecl* ParentTUDeclCtxt;
  std::unique_ptr<ASTImporter> Importer;
};

class SemanticTokenCollector : public RecursiveASTVisitor<SemanticTokenCollector> {
public:
  SemanticTokenCollector(SourceManager& SM, const LangOptions& LangOpts,
                         unsigned LineOffset, unsigned ColumnOffset)
      : SM(SM), LangOpts(LangOpts), MainFile(SM.getMainFileID()),
        LineOffset(LineOffset), ColumnOffset(ColumnOffset) {}

  const std::vector<SemanticTokenRecord>& tokens() const { return Tokens; }

  bool VisitNamedDecl(NamedDecl* Decl) {
    if (!Decl || isa<UsingShadowDecl>(Decl))
      return true;
    addToken(Decl->getLocation(), Decl->getNameAsString(),
             Decl->getQualifiedNameAsString(), toSemanticTokenKind(Decl));
    return true;
  }

  bool VisitDeclRefExpr(DeclRefExpr* Expr) {
    if (!Expr)
      return true;
    if (const auto* ND = dyn_cast_or_null<NamedDecl>(Expr->getFoundDecl()))
      addToken(Expr->getLocation(), Expr->getNameInfo().getAsString(),
               ND->getQualifiedNameAsString(), toSemanticTokenKind(ND));
    return true;
  }

  bool VisitMemberExpr(MemberExpr* Expr) {
    if (!Expr)
      return true;
    if (const auto* ND = dyn_cast_or_null<NamedDecl>(Expr->getMemberDecl()))
      addToken(Expr->getMemberLoc(), ND->getNameAsString(),
               ND->getQualifiedNameAsString(), toSemanticTokenKind(ND));
    return true;
  }

  bool VisitTagTypeLoc(TagTypeLoc TL) {
    if (const auto* TD = TL.getDecl())
      addToken(TL.getNameLoc(), TD->getNameAsString(),
               TD->getQualifiedNameAsString(), toSemanticTokenKind(TD));
    return true;
  }

  bool VisitTypedefTypeLoc(TypedefTypeLoc TL) {
    if (const auto* TD = TL.getTypePtr()->getDecl())
      addToken(TL.getNameLoc(), TD->getNameAsString(),
               TD->getQualifiedNameAsString(), toSemanticTokenKind(TD));
    return true;
  }

  bool VisitTemplateSpecializationTypeLoc(TemplateSpecializationTypeLoc TL) {
    if (TemplateDecl* TD = TL.getTypePtr()->getTemplateName().getAsTemplateDecl())
      addToken(TL.getTemplateNameLoc(), TD->getNameAsString(),
               TD->getQualifiedNameAsString(), SemanticTokenKind::Template);
    return true;
  }

  bool VisitNestedNameSpecifierLoc(NestedNameSpecifierLoc Loc) {
    NestedNameSpecifier NNS = Loc.getNestedNameSpecifier();
    if (!NNS)
      return true;
    if (NNS.getKind() == NestedNameSpecifier::Kind::Namespace) {
      if (const auto* ND = NNS.getAsNamespaceAndPrefix().Namespace)
        addToken(Loc.getLocalBeginLoc(), ND->getNameAsString(),
                 ND->getQualifiedNameAsString(), SemanticTokenKind::Namespace);
    }
    return true;
  }

private:
  void addToken(SourceLocation Loc, llvm::StringRef Spelling,
                llvm::StringRef QualifiedName, SemanticTokenKind Kind) {
    if (Kind == SemanticTokenKind::Unknown || Spelling.empty() || Loc.isInvalid())
      return;

    Loc = SM.getSpellingLoc(Loc);
    if (!Loc.isValid() || SM.getFileID(Loc) != MainFile)
      return;

    PresumedLoc PLoc = SM.getPresumedLoc(Loc);
    if (PLoc.isInvalid())
      return;

    unsigned Line = PLoc.getLine() + LineOffset;
    unsigned Column = PLoc.getColumn();
    if (PLoc.getLine() == 1)
      Column += ColumnOffset;

    unsigned Length = Lexer::MeasureTokenLength(Loc, SM, LangOpts);
    if (Length == 0U)
      Length = static_cast<unsigned>(Spelling.size());

    SemanticTokenRecord Token;
    Token.line = Line;
    Token.column = Column;
    Token.length = Length;
    Token.kind = Kind;
    Token.spelling = Spelling.str();
    Token.qualifiedName = QualifiedName.str();
    Tokens.push_back(std::move(Token));
  }

  SourceManager& SM;
  const LangOptions& LangOpts;
  FileID MainFile;
  unsigned LineOffset;
  unsigned ColumnOffset;
  std::vector<SemanticTokenRecord> Tokens;
};

class SemanticTokenASTConsumer : public ASTConsumer {
public:
  SemanticTokenASTConsumer(std::vector<SemanticTokenRecord>& Tokens,
                           unsigned LineOffset, unsigned ColumnOffset)
      : Tokens(Tokens), LineOffset(LineOffset), ColumnOffset(ColumnOffset) {}

  void HandleTranslationUnit(ASTContext& Context) override {
    SemanticTokenCollector Collector(Context.getSourceManager(),
                                     Context.getLangOpts(),
                                     LineOffset, ColumnOffset);
    Collector.TraverseDecl(Context.getTranslationUnitDecl());
    Tokens = Collector.tokens();
  }

private:
  std::vector<SemanticTokenRecord>& Tokens;
  unsigned LineOffset;
  unsigned ColumnOffset;
};

static std::vector<SemanticTokenRecord>
collectSemanticTokensWithChildCompiler(CppInterpWrapper& Wrapper, const char* Code,
                                       const char* VirtualFileName,
                                       unsigned LineOffset,
                                       unsigned ColumnOffset) {
  std::vector<SemanticTokenRecord> Tokens;
  if (!Code || !Code[0]) {
    logSemanticTokenDiag("Skip child parse: empty code input");
    return Tokens;
  }

  const llvm::StringRef CodeRef(Code);

  auto* ParentCI =
      const_cast<CompilerInstance*>(getInterp(Wrapper).getCompilerInstance());
  if (!ParentCI) {
    logSemanticTokenDiag("Skip child parse: parent compiler instance is null");
    return Tokens;
  }

  std::string FileName =
      (VirtualFileName && VirtualFileName[0]) ? VirtualFileName : "input.cc";
  const SemanticTokenChildProfile ChildProfile = getSemanticTokenChildProfile();
  logSemanticTokenDiag(llvm::Twine("Begin child parse file=") + FileName +
                       " code_len=" + llvm::Twine(CodeRef.size()) +
                       " profile=" + getSemanticTokenChildProfileName(ChildProfile) +
                       " line_offset=" + llvm::Twine(LineOffset) +
                       " column_offset=" + llvm::Twine(ColumnOffset));
  logSemanticTokenInvocationState("parent invocation",
                                  ParentCI->getInvocation());
  const std::string ParentImplicitPchPath =
      ParentCI->getInvocation().getPreprocessorOpts().ImplicitPCHInclude;

  auto Invocation =
      std::make_shared<CompilerInvocation>(ParentCI->getInvocation());
  sanitizeSemanticTokenInvocation(*Invocation, ChildProfile);
  if (shouldReplaySemanticTokenBuildGlobalDefines()) {
    const std::string PchHeaderPath =
        derivePchHeaderPath(ParentImplicitPchPath);
    const std::string BuildGlobalDefinesPath =
        extractBuildGlobalDefinesPathFromPchHeader(PchHeaderPath);
    const bool AddedMacroInclude = replayBuildGlobalDefinesAsMacroInclude(
        *Invocation, BuildGlobalDefinesPath);
    logSemanticTokenDiag(
        llvm::Twine("Replay BuildGlobalDefines macro include pch_header=") +
        (PchHeaderPath.empty() ? llvm::Twine("<missing>")
                               : llvm::Twine(PchHeaderPath)) +
        " build_global_defines=" +
        (BuildGlobalDefinesPath.empty() ? llvm::Twine("<missing>")
                                        : llvm::Twine(BuildGlobalDefinesPath)) +
        " added=" + llvm::Twine(AddedMacroInclude ? 1 : 0));
  }
  if (shouldReplaySemanticTokenMinimalWindowsApi()) {
    const std::string PchHeaderPath =
        derivePchHeaderPath(ParentImplicitPchPath);
    const std::string MinimalWindowsApiPath =
        extractMinimalWindowsApiPathFromPchHeader(PchHeaderPath);
    std::string ResolvedMinimalWindowsApiPath =
        resolveSemanticTokenReplayIncludePath(*ParentCI, MinimalWindowsApiPath);
    if (ResolvedMinimalWindowsApiPath == MinimalWindowsApiPath) {
      std::string ResolvedFromRsp = resolveSemanticTokenReplayIncludePathFromRsp(
          PchHeaderPath, MinimalWindowsApiPath);
      if (!ResolvedFromRsp.empty())
        ResolvedMinimalWindowsApiPath = std::move(ResolvedFromRsp);
    }
    unsigned MinimalWindowsApiFilteredKeptLines = 0U;
    unsigned MinimalWindowsApiFilteredDroppedLines = 0U;
    std::string EffectiveMinimalWindowsApiPath = ResolvedMinimalWindowsApiPath;
    if (shouldReplaySemanticTokenMinimalWindowsApiPpOnly()) {
      std::string PpOnlyPath = createSemanticTokenMinimalWindowsApiPpOnlyReplay(
          ResolvedMinimalWindowsApiPath, MinimalWindowsApiFilteredKeptLines,
          MinimalWindowsApiFilteredDroppedLines);
      if (!PpOnlyPath.empty())
        EffectiveMinimalWindowsApiPath = std::move(PpOnlyPath);
    } else if (shouldReplaySemanticTokenMinimalWindowsApiDeclOnly()) {
      std::string DeclOnlyPath =
          createSemanticTokenMinimalWindowsApiDeclOnlyReplay(
              ResolvedMinimalWindowsApiPath, MinimalWindowsApiFilteredKeptLines,
              MinimalWindowsApiFilteredDroppedLines);
      if (!DeclOnlyPath.empty())
        EffectiveMinimalWindowsApiPath = std::move(DeclOnlyPath);
    }
    const bool UsePpOnlyMinimalWindowsApi =
        shouldReplaySemanticTokenMinimalWindowsApiPpOnly() &&
        EffectiveMinimalWindowsApiPath != ResolvedMinimalWindowsApiPath;
    const bool UseDeclOnlyMinimalWindowsApi =
        shouldReplaySemanticTokenMinimalWindowsApiDeclOnly() &&
        EffectiveMinimalWindowsApiPath != ResolvedMinimalWindowsApiPath;
    const std::string MinimalWindowsApiIncludeRoot =
        (UsePpOnlyMinimalWindowsApi || UseDeclOnlyMinimalWindowsApi)
            ? std::string()
            : deriveMinimalWindowsApiIncludeRoot(ResolvedMinimalWindowsApiPath);
    const bool AddedIncludeRoot = (UsePpOnlyMinimalWindowsApi ||
                                  UseDeclOnlyMinimalWindowsApi)
                                      ? false
                                      : replaySemanticTokenIncludeRoot(
                                            *Invocation,
                                            MinimalWindowsApiIncludeRoot);
    const bool AddedInclude = replaySemanticTokenInclude(
        *Invocation, EffectiveMinimalWindowsApiPath);
    logSemanticTokenDiag(
        llvm::Twine("Replay MinimalWindowsApi include pch_header=") +
        (PchHeaderPath.empty() ? llvm::Twine("<missing>")
                               : llvm::Twine(PchHeaderPath)) +
        " include=" +
        (MinimalWindowsApiPath.empty() ? llvm::Twine("<missing>")
                                       : llvm::Twine(MinimalWindowsApiPath)) +
        " resolved=" +
        (ResolvedMinimalWindowsApiPath.empty()
             ? llvm::Twine("<missing>")
             : llvm::Twine(ResolvedMinimalWindowsApiPath)) +
        " effective=" +
        (EffectiveMinimalWindowsApiPath.empty()
             ? llvm::Twine("<missing>")
             : llvm::Twine(EffectiveMinimalWindowsApiPath)) +
        " pp_only=" + llvm::Twine(UsePpOnlyMinimalWindowsApi ? 1 : 0) +
        " decl_only=" + llvm::Twine(UseDeclOnlyMinimalWindowsApi ? 1 : 0) +
        " decl_slice=" +
        (getSemanticTokenMinimalWindowsApiDeclSlice().empty()
             ? llvm::Twine("<full>")
             : llvm::Twine(getSemanticTokenMinimalWindowsApiDeclSlice())) +
        " kept_lines=" + llvm::Twine(MinimalWindowsApiFilteredKeptLines) +
        " dropped_lines=" + llvm::Twine(MinimalWindowsApiFilteredDroppedLines) +
        " include_root=" +
        (MinimalWindowsApiIncludeRoot.empty()
             ? llvm::Twine("<missing>")
             : llvm::Twine(MinimalWindowsApiIncludeRoot)) +
        " root_added=" + llvm::Twine(AddedIncludeRoot ? 1 : 0) +
        " added=" + llvm::Twine(AddedInclude ? 1 : 0));
  }
  if (shouldReplaySemanticTokenPchApiMacros()) {
    const std::string PchHeaderPath =
        derivePchHeaderPath(ParentImplicitPchPath);
    const unsigned ReplayedCount = replayPchApiMacros(*Invocation,
                                                      PchHeaderPath);
    logSemanticTokenDiag(
        llvm::Twine("Replay PCH API macros pch_header=") +
        (PchHeaderPath.empty() ? llvm::Twine("<missing>")
                               : llvm::Twine(PchHeaderPath)) +
        " count=" + llvm::Twine(ReplayedCount));
  }
  logSemanticTokenInvocationState("child invocation", *Invocation);
  Invocation->getFrontendOpts().Inputs.clear();
  Invocation->getFrontendOpts().CodeCompletionAt = {};
  Invocation->getFrontendOpts().Inputs.emplace_back(
      FileName, Language::CXX, InputKind::Source);

  auto ChildCI = std::make_unique<CompilerInstance>(
      std::move(Invocation), ParentCI->getPCHContainerOperations());
  auto* DiagBuffer = new TextDiagnosticBuffer();
  ChildCI->createDiagnostics(DiagBuffer, /*ShouldOwnClient=*/true);
  if (ParentCI->hasVirtualFileSystem())
    ChildCI->setVirtualFileSystem(ParentCI->getVirtualFileSystemPtr());
  else
    ChildCI->createVirtualFileSystem();
  ChildCI->createFileManager();
  ChildCI->createSourceManager();

  if (!ChildCI->createTarget()) {
    logSemanticTokenDiag("Skip child parse: createTarget failed");
    return Tokens;
  }

  ChildCI->createPreprocessor(TU_Complete);
  ChildCI->createASTContext();

   auto ASTExternalSource = llvm::makeIntrusiveRefCnt<SemanticTokenExternalSource>(
      ChildCI->getASTContext(), ChildCI->getFileManager(),
      ParentCI->getASTContext(), ParentCI->getFileManager());
  ChildCI->getASTContext().setExternalSource(ASTExternalSource);
  ChildCI->getASTContext().getTranslationUnitDecl()->setHasExternalVisibleStorage(
      true);

  if (shouldPreloadSemanticTokenLookups()) {
    unsigned LookupCount = 0U;
    for (auto It = ChildCI->getASTContext().getTranslationUnitDecl()->lookups().begin();
         It != ChildCI->getASTContext().getTranslationUnitDecl()->lookups().end();
         ++It)
      ++LookupCount;
    logSemanticTokenDiag(llvm::Twine("Preloaded child TU lookups count=") +
                         llvm::Twine(LookupCount));
  }

  auto& SM = ChildCI->getSourceManager();
  FileID DraftFile =
      SM.createFileID(llvm::MemoryBuffer::getMemBufferCopy(Code, FileName));
  SM.setMainFileID(DraftFile);

  ChildCI->setASTConsumer(std::make_unique<SemanticTokenASTConsumer>(
      Tokens, LineOffset, ColumnOffset));

  ChildCI->createSema(TU_Complete, nullptr);
  logSemanticTokenDiag("Invoke ParseAST");
  ParseAST(ChildCI->getSema(), ChildCI->getFrontendOpts().ShowStats,
           ChildCI->getFrontendOpts().SkipFunctionBodies);

  unsigned ErrorCount = 0U;
  unsigned WarningCount = 0U;
  unsigned NoteCount = 0U;
  for (auto It = DiagBuffer->err_begin(); It != DiagBuffer->err_end(); ++It)
    ++ErrorCount;
  for (auto It = DiagBuffer->warn_begin(); It != DiagBuffer->warn_end(); ++It)
    ++WarningCount;
  for (auto It = DiagBuffer->note_begin(); It != DiagBuffer->note_end(); ++It)
    ++NoteCount;

  logSemanticTokenDiagEntries("error: ", DiagBuffer->err_begin(),
                              DiagBuffer->err_end());
  logSemanticTokenDiagEntries("warning: ", DiagBuffer->warn_begin(),
                              DiagBuffer->warn_end());
  logSemanticTokenDiagEntries("note: ", DiagBuffer->note_begin(),
                              DiagBuffer->note_end());

  logSemanticTokenDiag(llvm::Twine("ParseAST completed tokens=") +
                       llvm::Twine(Tokens.size()) + " errors=" +
                       llvm::Twine(ErrorCount) + " warnings=" +
                       llvm::Twine(WarningCount) + " notes=" +
                       llvm::Twine(NoteCount));

  std::sort(Tokens.begin(), Tokens.end(), [](const SemanticTokenRecord& L,
                                             const SemanticTokenRecord& R) {
    if (L.line != R.line)
      return L.line < R.line;
    if (L.column != R.column)
      return L.column < R.column;
    if (L.length != R.length)
      return L.length < R.length;
    return static_cast<int>(L.kind) < static_cast<int>(R.kind);
  });
  Tokens.erase(std::unique(Tokens.begin(), Tokens.end(),
                           [](const SemanticTokenRecord& L,
                              const SemanticTokenRecord& R) {
                             return L.line == R.line && L.column == R.column &&
                                    L.length == R.length && L.kind == R.kind &&
                                    L.spelling == R.spelling;
                           }),
               Tokens.end());
  return Tokens;
}

static std::vector<SemanticTokenRecord>
collectSemanticTokens(CppInterpWrapper& Wrapper, const char* Code,
                      const char* VirtualFileName,
                      unsigned LineOffset, unsigned ColumnOffset) {
  std::lock_guard<std::recursive_mutex> Guard(getSemanticTokenMutex());
  return collectSemanticTokensWithChildCompiler(Wrapper, Code, VirtualFileName,
                                                LineOffset, ColumnOffset);
}

} // namespace

void CppInterpWrapper::GetSemanticTokensForCode(
    CppCallback<void(const SemanticTokenInfo*, size_t)> callback,
    const char* code,
    const char* virtual_file_name,
    unsigned line_offset,
    unsigned column_offset) {
  if (!callback)
    return;

  std::vector<SemanticTokenRecord> Collected =
      collectSemanticTokens(*this, code, virtual_file_name, line_offset,
                            column_offset);
  logSemanticTokenDiag(llvm::Twine("GetSemanticTokensForCode returning_count=") +
                       llvm::Twine(Collected.size()));
  std::vector<SemanticTokenInfo> Results;
  Results.reserve(Collected.size());
  for (const SemanticTokenRecord& Token : Collected) {
    SemanticTokenInfo Info;
    Info.line = Token.line;
    Info.column = Token.column;
    Info.length = Token.length;
    Info.kind = Token.kind;
    Info.spelling = Token.spelling.c_str();
    Results.push_back(Info);
  }
  callback(Results.data(), Results.size());
}

void CppInterpWrapper::GetSymbolInfoAt(
    CppCallback<void(const SymbolLocationInfo&)> callback,
    const char* code,
    unsigned line,
    unsigned column,
    const char* virtual_file_name) {
  if (!callback)
    return;

  SymbolLocationInfo EmptyResult{};
  if (!code || !code[0] || line == 0U || column == 0U) {
    callback(EmptyResult);
    return;
  }

  std::vector<SemanticTokenRecord> Collected =
      collectSemanticTokens(*this, code, virtual_file_name, 0U, 0U);
  const SemanticTokenRecord* Best = nullptr;
  for (const SemanticTokenRecord& Token : Collected) {
    if (!Token.contains(line, column))
      continue;
    if (!Best || isBetterSymbolMatch(Token, *Best, column))
      Best = &Token;
  }

  if (!Best) {
    callback(EmptyResult);
    return;
  }

  SymbolLocationInfo Info;
  Info.line = Best->line;
  Info.column = Best->column;
  Info.kind = Best->kind;
  Info.spelling = Best->spelling.c_str();
  Info.qualified_name =
      Best->qualifiedName.empty() ? nullptr : Best->qualifiedName.c_str();
  callback(Info);
}

static void insertTargetAndModeArgs(const clang::driver::ParsedClangName &NameParts,
                                    SmallVectorImpl<const char *> &ArgVector,
                                    llvm::StringSet<> &SavedStrings) {
  int InsertionPoint = 0;
  if (ArgVector.size() > 0)
    ++InsertionPoint;

  if (NameParts.DriverMode) {
    ArgVector.insert(ArgVector.begin() + InsertionPoint,
                     GetStableCStr(SavedStrings, NameParts.DriverMode));
  }

  if (NameParts.TargetIsValid) {
    const char *arr[] = {"-target", GetStableCStr(SavedStrings,
                                                  NameParts.TargetPrefix)};
    ArgVector.insert(ArgVector.begin() + InsertionPoint,
                     std::begin(arr), std::end(arr));
  }
}

int cc1_main(ArrayRef<const char *> Argv, const char *Argv0, void *MainAddr) {
  IntrusiveRefCntPtr<DiagnosticIDs> DiagID = DiagnosticIDs::create();

  auto PCHOps = std::make_shared<PCHContainerOperations>();
  PCHOps->registerWriter(std::make_unique<ObjectFilePCHContainerWriter>());
  PCHOps->registerReader(std::make_unique<ObjectFilePCHContainerReader>());

  llvm::InitializeAllTargets();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmPrinters();
  llvm::InitializeAllAsmParsers();

  DiagnosticOptions DiagOpts;
  TextDiagnosticBuffer *DiagsBuffer = new TextDiagnosticBuffer;
  DiagnosticsEngine Diags(DiagID, DiagOpts, DiagsBuffer);

  if (find(Argv, StringRef("-Rround-trip-cc1-args")) != Argv.end())
    Diags.setSeverity(diag::remark_cc1_round_trip_generated,
                      diag::Severity::Remark, {});

  auto Invocation = std::make_shared<CompilerInvocation>();
  bool Success =
      CompilerInvocation::CreateFromArgs(*Invocation, Argv, Diags, Argv0);

  auto Clang = std::make_unique<CompilerInstance>(std::move(Invocation),
                                                  std::move(PCHOps));

  if (Clang->getFrontendOpts().PrintSupportedCPUs)
    return 1;

  if (Clang->getFrontendOpts().PrintSupportedExtensions)
    return 1;

  if (Clang->getFrontendOpts().PrintEnabledExtensions)
    return 1;

  if (Clang->getHeaderSearchOpts().UseBuiltinIncludes &&
      Clang->getHeaderSearchOpts().ResourceDir.empty())
    Clang->getHeaderSearchOpts().ResourceDir =
        GetResourcesPath(Argv0, MainAddr);

  auto VFS = llvm::vfs::getRealFileSystem();
  Clang->createVirtualFileSystem(std::move(VFS), DiagsBuffer);

  Clang->createDiagnostics();

  DiagsBuffer->FlushDiagnostics(Clang->getDiagnostics());
  if (!Success) {
    Clang->getDiagnosticClient().finish();
    return 1;
  }

  {
    bool TimePasses = Clang->getCodeGenOpts().TimePasses;
    if (TimePasses)
      Clang->createFrontendTimer();
    Success = ExecuteCompilerInvocation(Clang.get());
  }

  if (Clang->getFrontendOpts().DisableFree) {
    llvm::BuryPointer(std::move(Clang));
    return !Success;
  }

  return !Success;
}

int CppInterpWrapper::CreatePCH(const std::string& rsp_file) {
  bool ClangCLMode = false;
  SmallVector<const char *, 256> Args;
  Args.insert(Args.begin(), rsp_file.c_str());
  llvm::BumpPtrAllocator A;
  llvm::StringSaver Saver(A);
  if (llvm::Error Err = clang::driver::expandResponseFiles(Args, ClangCLMode, A)) {
    llvm::errs() << toString(std::move(Err)) << '\n';
    return 1;
  }

  llvm::StringSet<> SavedStrings;
  std::string Path;
  const char *ProgName = "clang";

  DiagnosticOptions DiagOpts;
  TextDiagnosticPrinter *DiagClient
    = new TextDiagnosticPrinter(llvm::errs(), DiagOpts);
  DiagClient->setPrefix("clang");

  IntrusiveRefCntPtr<DiagnosticIDs> DiagID = DiagnosticIDs::create();

  DiagnosticsEngine Diags(DiagID, DiagOpts, DiagClient);
  
  auto VFS = llvm::vfs::getRealFileSystem();
  ProcessWarningOptions(Diags, DiagOpts, *VFS);
  clang::driver::Driver TheDriver(Path, llvm::sys::getDefaultTargetTriple(), Diags,
                   "clang LLVM compiler", VFS);
  auto TargetAndMode = clang::driver::ToolChain::getTargetAndModeFromProgramName(ProgName);
  TheDriver.setTargetAndMode(TargetAndMode);

  insertTargetAndModeArgs(TargetAndMode, Args, SavedStrings);

  std::unique_ptr<clang::driver::Compilation> C(TheDriver.BuildCompilation(Args));
  cc1_main(C->getJobs().getJobs()[0]->getArguments(), nullptr, nullptr);
  
  Diags.getClient()->finish();
  
  return 0;
}

static std::string gJITDLLTemplateRoot;
static std::string gJITDebugOutputDir;

void SetJITDLLTemplateRoot(const char* path) {
  if (path)
    gJITDLLTemplateRoot = path;
}

void CppInterpWrapper::SetJITDebugOutputDir(const char* path) {
  if (path)
    gJITDebugOutputDir = path;
}

std::unique_ptr<llvm::RuntimeDyld::MemoryManager> createJITPDBMemoryManager(const MemoryBuffer &InBuffer)
{
  static std::atomic<int> moduleCounter{0};
  int currentModuleId = moduleCounter.fetch_add(1);
  
  llvm::SmallString<128> TempDir;
  if (!gJITDebugOutputDir.empty()) {
    TempDir = gJITDebugOutputDir;
  } else {
    llvm::sys::path::system_temp_directory(true, TempDir);
    llvm::sys::path::append(TempDir, "llvm_jit_debug");
  }
  std::error_code EC = llvm::sys::fs::create_directories(TempDir);
  if (EC) {
    llvm::errs() << "Failed to create JIT temp dir: " << EC.message() << "\n";
  }
  
  llvm::SmallString<256> pdbPath(TempDir);
  llvm::sys::path::append(pdbPath, "jit_module_" + std::to_string(currentModuleId) + ".pdb");
  
  // Try to find DLL templates. 
  // Priority: 1. SetJITDLLTemplateRoot, 2. Environment variable, 3. Default
  std::string templateRoot;
  if (!gJITDLLTemplateRoot.empty()) {
    templateRoot = gJITDLLTemplateRoot;
  } else if (const char* envPath = std::getenv("CPPINTEROP_JIT_DLL_TEMPLATE")) {
    templateRoot = envPath;
  } else {
    // Default: try to find it in the same directory as the executable
    llvm::SmallString<256> execPath;
    if (llvm::sys::fs::getMainExecutable(nullptr, nullptr).empty()) {
        templateRoot = "template";
    } else {
        execPath = llvm::sys::path::parent_path(llvm::sys::fs::getMainExecutable(nullptr, nullptr));
        llvm::sys::path::append(execPath, "template");
        templateRoot = std::string(execPath.str());
    }
  }

  auto memMgr = std::make_unique<llvm::JITPDBMemoryManager>(
    std::string(pdbPath),
    templateRoot,
    nullptr
  );
  
  memMgr->setVerbose(false);
  
  return memMgr;
}

void CppInterpWrapper::EnableDebug(bool Enable) {
#ifdef _WIN32
  if (auto Interpreter = m_Interpreter) {
    auto ES = Interpreter->getExecutionEngine();
    
    auto& ObjectLinkingLayer = ES->getObjLinkingLayer();
    auto RTDyldObjectLinkingLayer = llvm::dyn_cast<llvm::orc::RTDyldObjectLinkingLayer>(&ObjectLinkingLayer);
  
    if (RTDyldObjectLinkingLayer) {
      (RTDyldObjectLinkingLayer->*TPrivateAccessor<RTDyldObjectLinkingLayerGetMemoryManagerAccess>::MemberPtr) = 
        &createJITPDBMemoryManager;
    }
  }
#else
  (void)Enable;
#endif
}

#ifndef _WIN32
pid_t CppInterpWrapper::GetExecutorPID() {
#ifdef LLVM_BUILT_WITH_OOP_JIT
  auto& I = getInterp();
  return I.getOutOfProcessExecutorPID();
#endif
  return getpid();
}

#endif

// ============================================================
// Free wrapper functions for backward compatibility and Dispatch mechanism
// These delegate to sActiveWrapper (the current active interpreter)
// ============================================================


} // namespace CppImpl
