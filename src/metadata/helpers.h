// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef METADATA_HELPERS_H
#define METADATA_HELPERS_H

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include "metadata/sigparse.h"
#include "utils/utf.h"
#include <gsl/span>
#include <string>
#include <string_view>
#include <vector>

namespace DNCDbg::MetadataHelpers
{

// clang-format off
// Naming conventions for type names:
// "metadata" prefix, for example "metadataTypeName", for metadata/CLR-related names, for example "MyNamespace.Class1`2+NestedClass`1"
// "display" prefix, for example "displayTypeName", for display-related names, for example "MyNamespace.Class1<string,int>.NestedClass<int>"
//                                                  or "MyNamespace.Class1<,>.NestedClass<>" in case generic types are not available
// clang-format on

// Get fully-qualified "metadata" (FQMD) type name.
HRESULT GetFQMDTypeNameByToken(mdToken token, IMetaDataImport *pMDImport, std::string &metadataName);
// Get fully-qualified "metadata" (FQMD) type name.
HRESULT GetFQMDTypeNameByICorType(ICorDebugType *pType, std::string &metadataName);
// Get fully-qualified "metadata" (FQMD) type name.
HRESULT GetFQMDTypeNameByICorValue(ICorDebugValue *pValue, std::string &metadataName);

// Get fully-qualified "display" name for token.
// When "pArgs" is non-null, generic arguments are consumed from it to fill the "<...>" parameter list.
// When null, empty placeholders (e.g. "Dictionary<,>") are emitted for generic types.
HRESULT GetFQDisplayNameForToken(mdToken token, IMetaDataImport *pMDImport, std::string &displayName,
                                 gsl::span<std::string> *pArgs);
// Get fully-qualified display name for typedef token.
HRESULT GetFQDisplayNameForTypeDef(mdTypeDef tkTypeDef, IMetaDataImport *pMDImport, std::string &displayTypeName,
                                   gsl::span<std::string> *pArgs);

// Get fully-qualified "display" type name.
HRESULT GetFQDisplayTypeName(ICorDebugType *pType, std::string &displayElemType, std::string &displayArrayType);
// Get fully-qualified "display" type name.
HRESULT GetFQDisplayTypeName(ICorDebugType *pType, std::string &displayTypeName);
// Get fully-qualified "display" type name.
HRESULT GetFQDisplayTypeName(ICorDebugValue *pValue, std::string &displayTypeName);

// Get the fully-qualified "display" type and method names for the given method definition.
// Generic parameters of the method and its declaring type are used as generic argument names.
HRESULT GetDisplayTypeAndMethodName(ICorDebugFrame *pFrame, mdMethodDef methodDef, std::string &displayTypeName,
                                    std::string &displayMethodName);
HRESULT GetDisplayTypeAndMethodName(ICorDebugModule *pModule, mdMethodDef methodDef, std::string &displayTypeName,
                                    std::string &displayMethodName);

// Parse generic type/method arguments from a "display" type/method name (e.g. "Dictionary<int, string>").
// Returns the vector of generic argument "display" names and writes the "metadata" name (e.g. "Dictionary`2") to
// "metadataName".
std::vector<std::string> ConvertDisplayToMetadataName(std::string_view displayName, std::string &metadataName);
// Convert a "metadata" type/method name (e.g. "Dictionary`2") into a "display" name (e.g. "Dictionary<int, string>").
// When "pArgs" is non-null, generic arguments are consumed from it to fill the "<...>" parameter list.
// When null, empty placeholders (e.g. "Dictionary<,>") are emitted for generic types.
[[nodiscard]] std::string ConvertMetadataToDisplayName(std::string_view metadataName, gsl::span<std::string> *pArgs);
// Split a fully-qualified (FQ) "displayTypeName" into dot-separated "display" identifier components
// (namespace/class path). When "ranks" is non-null, array ranks encountered are appended to it.
[[nodiscard]] std::vector<std::string> SplitFQDisplayTypeName(std::string_view displayTypeName,
                                                              std::vector<int> *pRanks = nullptr);

// Get generic type parameters as an array of SigElementTypes.
HRESULT GetGenericTypeParameters(ICorDebugType *pType, std::vector<SigElementType> &genericTypeParameters);
// Get the generic type arguments of the current frame as a vector of fully-qualified "display" type names.
HRESULT GetGenericArgs(ICorDebugFrame *pFrame, std::vector<std::string> &args);

// Collect the names of generic parameters declared on the given type or method token.
// The returned vector is ordered by the generic parameter ordinal (number), so the
// element at index N corresponds to the N-th generic parameter (VAR/MVAR number N).
// On failure or when the token has no generic parameters, an empty vector is returned.
std::vector<std::string> GetGenericParamNames(IMetaDataImport2 *pMDImport2, mdToken token);

// Returns the C# keyword/name for a built-in CorElementType (e.g. "void", "int", "string", "object").
// Returns E_FAIL for element types that are not built-in primitives or keywords.
HRESULT GetBuiltInTypeName(CorElementType elemType, std::string &typeName);

// Resolves a native code address for the given IL offset of a function by mapping IL offsets
// to native offsets via the JIT-generated IL-to-native map. Returns E_FAIL when mapping data
// is unavailable (e.g., lightweight/dynamic methods).
HRESULT GetNativeAddress(ICorDebugFunction *pFunction, uint32_t ilOffset, CORDB_ADDRESS &nativeAddress);
// Fast conversion of a CORDB_ADDRESS to a std::string for DAP memory address related fields.
// The result includes the "0x" prefix followed by 16 hexadecimal digits.
std::string AddrToString(CORDB_ADDRESS corAddr);
// Parse a DAP "memoryReference" string (hexadecimal with the "0x" prefix, as produced by
// AddrToString(), or plain decimal) into a CORDB_ADDRESS.
HRESULT StringToAddr(std::string_view memoryReference, CORDB_ADDRESS &corAddr);

// Find the kickoff method for an async state machine `MoveNext` method.
// If possible, call the faster `DebugInfo::GetStateMachineKickoffMethod()` first.
HRESULT GetStateMachineKickoffMethod(ICorDebugModule *pModule, mdMethodDef moveNextMethodToken,
                                     mdMethodDef &kickoffMethodToken);

enum class GeneratedCodeKind : uint8_t
{
    Normal,
    Async,
    Lambda
};

enum class GeneratedNameKind : uint8_t
{
    None,
    ThisProxyField,
    HoistedLocalField,
    DisplayClassLocalOrField,
    PrimaryConstructorParameterField
};

// https://github.com/dotnet/roslyn/blob/3fdd28bc26238f717ec1124efc7e1f9c2158bce2/src/Compilers/CSharp/Portable/Symbols/Synthesized/GeneratedNameParser.cs#L139-L159
HRESULT TryParseSlotIndex(const WSTRING &mdName, int32_t &index);
// https://github.com/dotnet/roslyn/blob/3fdd28bc26238f717ec1124efc7e1f9c2158bce2/src/Compilers/CSharp/Portable/Symbols/Synthesized/GeneratedNameParser.cs#L20-L59
HRESULT TryParseGeneratedName(const WSTRING &mdName, WSTRING &wGeneratedName);
// https://github.com/dotnet/roslyn/blob/d1e617ded188343ba43d24590802dd51e68e8e32/src/Compilers/CSharp/Portable/Symbols/Synthesized/GeneratedNameParser.cs#L13
bool IsSynthesizedLocalName(const WSTRING &mdName);
GeneratedNameKind GetLocalOrFieldNameKind(const WSTRING &localOrFieldName);
HRESULT GetGeneratedCodeKind(IMetaDataImport *pMDImport, const WSTRING &methodName, mdTypeDef typeDef,
                             GeneratedCodeKind &result);

// Parse the total generic arity of a "metadata" type name, i.e. the sum of the numbers after '`'
// in all '+'-separated parts (trailing array suffixes are ignored), e.g. "Ns.Outer`2+Nested`1" -> 3.
// Returns 0 if there is no '`' character or if no valid arity can be parsed.
[[nodiscard]] uint32_t ParseTotalGenericArity(std::string_view metadataTypeName);

} // namespace DNCDbg::MetadataHelpers

#endif // METADATA_HELPERS_H
