// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "metadata/sigparse.h"
#include "metadata/corhelpers.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include "utils/int_to_string.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <gsl/span>
#include <limits>

namespace DNCDbg
{

namespace
{

// https://github.com/dotnet/runtime/blob/57bfe474518ab5b7cfe6bf7424a79ce3af9d6657/docs/design/coreclr/profiling/davbr-blog-archive/samples/sigparse.cpp
constexpr ULONG sigCallingConvMask = 0xF; // the lowest 4 bits hold the calling convention kind
constexpr ULONG sigMethodVararg = 0x5;    // vararg calling convention
constexpr ULONG sigField = 0x6;           // field calling convention
constexpr ULONG sigMethodGeneric = 0x10;  // used to indicate that the method has one or more generic parameters.

// Skip array shape data in the signature (rank, sizes, lower bounds) and return the rank.
HRESULT SkipArrayShape(PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, ULONG &rank)
{
    HRESULT hr = S_OK;
    IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, rank));
    if (rank != 0)
    {
        ULONG sizeDim = 0;
        ULONG ulTemp = 0;
        IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, sizeDim));
        for (ULONG i = 0; i < sizeDim; ++i)
        {
            IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, ulTemp));
        }
        ULONG lowerBound = 0;
        int iTemp = 0;
        IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, lowerBound));
        for (ULONG i = 0; i < lowerBound; ++i)
        {
            IfFailRet(CorSigUncompressSignedInt_EndPtr(pSig, pSigEnd, iTemp));
        }
    }

    return S_OK;
}

// Advance the signature pointer past one element type without building a result.
// This is used to skip generic arguments in GENERICINST that are not needed.
// `work` is a scratch work-stack owned by the caller and reused across calls, so
// repeated calls (one per generic argument) do not allocate; its content is cleared
// on entry.
HRESULT SkipElementType(std::vector<int> &work, PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd)
{
    HRESULT hr = S_OK;
    // Work items: positive value N means "skip N element types";
    // negative value -1 means "skip array shape data".
    constexpr int skipArrayShape = -1;
    work.clear();
    work.push_back(1); // skip one element type

    while (!work.empty())
    {
        int &top = work.back();
        if (top == skipArrayShape)
        {
            work.pop_back();
            ULONG rank = 0;
            IfFailRet(SkipArrayShape(pSig, pSigEnd, rank));
            continue;
        }
        if (top <= 0)
        {
            work.pop_back();
            continue;
        }
        --top;

        CorElementType elemType = ELEMENT_TYPE_MAX;
        IfFailRet(CorSigUncompressElementType_EndPtr(pSig, pSigEnd, elemType));

        switch (elemType)
        {
            // Primitive types — no additional data to skip.
            case ELEMENT_TYPE_VOID:
            case ELEMENT_TYPE_BOOLEAN:
            case ELEMENT_TYPE_CHAR:
            case ELEMENT_TYPE_I1:
            case ELEMENT_TYPE_U1:
            case ELEMENT_TYPE_I2:
            case ELEMENT_TYPE_U2:
            case ELEMENT_TYPE_I4:
            case ELEMENT_TYPE_U4:
            case ELEMENT_TYPE_I8:
            case ELEMENT_TYPE_U8:
            case ELEMENT_TYPE_R4:
            case ELEMENT_TYPE_R8:
            case ELEMENT_TYPE_STRING:
            case ELEMENT_TYPE_OBJECT:
            case ELEMENT_TYPE_U:
            case ELEMENT_TYPE_I:
            case ELEMENT_TYPE_TYPEDBYREF:
                break;

            // Token-based types — skip the compressed token.
            case ELEMENT_TYPE_VALUETYPE:
            case ELEMENT_TYPE_CLASS:
            {
                mdToken token = mdTokenNil;
                IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                break;
            }

            // Generic parameter references — skip the compressed number.
            case ELEMENT_TYPE_VAR:
            case ELEMENT_TYPE_MVAR:
            {
                ULONG num = 0;
                IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, num));
                break;
            }

            // Single-dimensional zero-based array — wraps one inner type.
            case ELEMENT_TYPE_SZARRAY:
                work.push_back(1); // skip the inner element type
                break;

            // Multi-dimensional array — wraps one inner type, followed by array shape.
            case ELEMENT_TYPE_ARRAY:
                // Push array shape skip first (will be processed after inner type).
                work.push_back(skipArrayShape);
                // Then push inner element type skip (will be processed first — LIFO).
                work.push_back(1);
                break;

            // Generic instantiation — skip underlying type token + N generic arguments.
            case ELEMENT_TYPE_GENERICINST:
            {
                CorElementType innerElemType = ELEMENT_TYPE_MAX;
                IfFailRet(CorSigUncompressElementType_EndPtr(pSig, pSigEnd, innerElemType));
                mdToken token = mdTokenNil;
                IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                ULONG number = 0;
                IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, number));
                assert(number <= static_cast<ULONG>(std::numeric_limits<int>::max()));
                work.push_back(static_cast<int>(number)); // skip N generic arg element types
                break;
            }

            // Custom modifiers — skip the modifier type token, then the modified (inner) type.
            case ELEMENT_TYPE_CMOD_REQD:
            case ELEMENT_TYPE_CMOD_OPT:
            {
                mdToken token = mdTokenNil;
                IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                work.push_back(1);
                break;
            }

            // Modifier types that wrap one inner type.
            case ELEMENT_TYPE_PTR:
            case ELEMENT_TYPE_BYREF:
            case ELEMENT_TYPE_PINNED:
                work.push_back(1);
                break;

            default:
                break;
        }
    }

    return S_OK;
}

// Insert the collected array suffixes (SZARRAY/ARRAY wrappers) into `name` in place,
// so no per-wrapper strings are created.
// Wrappers are collected outermost-first, while the array shape data in the signature
// appears right after the wrapped type (innermost shape first), so the shape data is
// read in reverse wrapper order. Each suffix is inserted right after the wrapped type
// name, so the already inserted (inner) suffixes are shifted to the right; the resulting
// outermost-first order matches C# type syntax, for example "int[,][]" for a
// two-dimensional array of single-dimensional arrays.
HRESULT ApplyTypeWrappers(const std::vector<CorElementType> &wrappers, PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd,
                          std::string &name)
{
    HRESULT hr = S_OK;

    // The CLR supports up to 32 array dimensions. Clamping the rank keeps a corrupted signature
    // from producing an oversized name.
    // https://learn.microsoft.com/en-us/cpp/extensions/arrays-cpp-component-extensions
    constexpr ULONG maxArrayRank = 32;

    const size_t baseSize = name.size();
    for (size_t i = wrappers.size(); i > 0; --i)
    {
        const CorElementType wrapper = wrappers.at(i - 1);
        if (wrapper == ELEMENT_TYPE_SZARRAY)
        {
            // Single-dimensional zero-based array.
            name.insert(baseSize, "[]");
        }
        else if (wrapper == ELEMENT_TYPE_ARRAY)
        {
            ULONG rank = 0;
            IfFailRet(SkipArrayShape(pSig, pSigEnd, rank));
            if (rank != 0)
            {
                const size_t commas = std::min(rank - 1, maxArrayRank - 1);
                name.insert(baseSize, "[");
                name.insert(baseSize + 1, commas, ',');
                name.insert(baseSize + 1 + commas, "]");
            }
        }
    }

    return S_OK;
}

// Parse one `Type` from the signature blob and build its "display" name, for example
// "System.Collections.Generic.List<System.Collections.Generic.List<int>>".
//
// ELEMENT_TYPE_GENERICINST could be used multiple times in the same signature blob
// (nested generic type parameters like List<List<List<int>>>), so this method must not
// rely on recursion. Instead, an explicit stack of "frames" is used, where each frame
// represents one generic instantiation with generic arguments that are not parsed yet.
// Since the signature stores types in prefix order (generic type first, then its generic
// arguments), a frame can be finalized (its "<...>" argument list filled in) as soon as
// all its generic arguments are resolved, and the resulting string is handed over to the
// enclosing frame as one of its generic arguments (or returned as the final result for the
// outermost/root type).
HRESULT ParseGenTypeDisplayName(IMetaDataImport *pMDImport, PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd,
                                std::string &displayName)
{
    HRESULT hr = S_OK;
    displayName.clear();

    // One pending generic instantiation (ELEMENT_TYPE_GENERICINST).
    struct GenericInstFrame
    {
        std::string baseMetadataName;         // "metadata" name of the generic type, for example "...List`1"
        ULONG argsLeft{0};                    // count of generic arguments that are not parsed yet
        std::vector<std::string> args;        // "display" names of already parsed generic arguments
        std::vector<CorElementType> wrappers; // array wrappers applied to the whole generic type
    };
    std::vector<GenericInstFrame> frames;

    bool rootDone = false; // the outermost (root) type is completely resolved

    // Scratch buffers reused between loop iterations, so that parsing each generic
    // argument does not construct new buffers. The wrappers vector is moved into a
    // GenericInstFrame when a generic instantiation is pushed, and is re-filled
    // from scratch on the next iteration.
    std::vector<CorElementType> wrappers;
    std::string typeName;

    // Store a completely resolved type name as the next generic argument of the innermost
    // pending generic instantiation, or as the final result in case of the root type.
    const auto deliverTypeName = [&frames, &displayName, &rootDone](std::string &&name)
    {
        if (frames.empty())
        {
            displayName = std::move(name);
            rootDone = true;
            return;
        }

        GenericInstFrame &parent = frames.back();
        assert(parent.argsLeft != 0);
        parent.args.emplace_back(std::move(name));
        --parent.argsLeft;
    };

    // Note, each iteration either consumes signature data or pops one frame, so the loop
    // is bounded by the signature blob size (pSigEnd) and cannot spin forever.
    while (!rootDone)
    {
        // 1. Finalize the innermost generic instantiation with all generic arguments resolved.
        if (!frames.empty() && frames.back().argsLeft == 0)
        {
            GenericInstFrame frame = std::move(frames.back());
            frames.pop_back();
            // Note, ConvertMetadataToDisplayName() consumes `args` in order to fill the
            // "<...>" argument list(s) and converts "metadata" nested type delimiters ('+')
            // into "display" ones ('.').
            gsl::span<std::string> argsView(frame.args);
            std::string name = MetadataHelpers::ConvertMetadataToDisplayName(frame.baseMetadataName, &argsView);
            // The array shape data follows the whole wrapped type in the signature; this is
            // why it must be processed only after all generic arguments have been parsed.
            IfFailRet(ApplyTypeWrappers(frame.wrappers, pSig, pSigEnd, name));
            deliverTypeName(std::move(name));
            continue;
        }

        // 2. Parse next type from the signature - the root type at the very first iteration,
        //    the next generic argument of the innermost pending generic instantiation after that.
        wrappers.clear();
        typeName.clear();
        bool genericInstPushed = false;

        // Peel off wrapping element types (SZARRAY, ARRAY) that modify the inner type.
        for (;;)
        {
            CorElementType elemType = ELEMENT_TYPE_MAX;
            IfFailRet(CorSigUncompressElementType_EndPtr(pSig, pSigEnd, elemType));

            if (elemType == ELEMENT_TYPE_SZARRAY || elemType == ELEMENT_TYPE_ARRAY)
            {
                // Record the array wrapper and continue the loop to parse the inner type.
                // The shape data of ARRAY follows the inner type in the signature, so it is
                // consumed later by ApplyTypeWrappers().
                wrappers.push_back(elemType);
                continue;
            }

            switch (elemType)
            {
                case ELEMENT_TYPE_VOID:
                case ELEMENT_TYPE_BOOLEAN:
                case ELEMENT_TYPE_CHAR:
                case ELEMENT_TYPE_I1:
                case ELEMENT_TYPE_U1:
                case ELEMENT_TYPE_I2:
                case ELEMENT_TYPE_U2:
                case ELEMENT_TYPE_I4:
                case ELEMENT_TYPE_U4:
                case ELEMENT_TYPE_I8:
                case ELEMENT_TYPE_U8:
                case ELEMENT_TYPE_R4:
                case ELEMENT_TYPE_R8:
                case ELEMENT_TYPE_U:
                case ELEMENT_TYPE_I:
                case ELEMENT_TYPE_STRING:
                case ELEMENT_TYPE_OBJECT:
                    hr = MetadataHelpers::GetBuiltInTypeName(elemType, typeName);
                    assert(SUCCEEDED(hr));
                    break;

                case ELEMENT_TYPE_VALUETYPE:
                case ELEMENT_TYPE_CLASS:
                {
                    mdToken token = mdTokenNil;
                    IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                    std::string metadataName;
                    IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(token, pMDImport, metadataName));
                    // Note, this is a non-generic type here (generic types are always represented
                    // by ELEMENT_TYPE_GENERICINST in the signature); the conversion is needed only
                    // for nested type delimiters ('+' in "metadata" name, '.' in "display" name).
                    typeName = MetadataHelpers::ConvertMetadataToDisplayName(metadataName, nullptr);
                    break;
                }

                case ELEMENT_TYPE_GENERICINST: // A type modifier for generic types - List<>, Dictionary<>, ...
                {
                    CorElementType innerElemType = ELEMENT_TYPE_MAX;
                    IfFailRet(CorSigUncompressElementType_EndPtr(pSig, pSigEnd, innerElemType));
                    if (innerElemType != ELEMENT_TYPE_CLASS && innerElemType != ELEMENT_TYPE_VALUETYPE)
                    {
                        return E_NOTIMPL;
                    }
                    mdToken token = mdTokenNil;
                    IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));

                    frames.emplace_back();
                    GenericInstFrame &frame = frames.back();
                    IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(token, pMDImport, frame.baseMetadataName));
                    IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, frame.argsLeft));
                    // Every generic argument occupies at least one byte of the signature, so a count that
                    // exceeds the remaining signature size is malformed. Checking it before reserve()
                    // prevents huge allocations driven by corrupted metadata.
                    if (static_cast<size_t>(frame.argsLeft) > static_cast<size_t>(pSigEnd - pSig))
                    {
                        return META_E_BAD_SIGNATURE;
                    }
                    frame.args.reserve(frame.argsLeft);
                    frame.wrappers = std::move(wrappers);
                    genericInstPushed = true;
                    break;
                }

                case ELEMENT_TYPE_VAR: // Generic parameter in a generic type definition, represented as number
                {
                    ULONG num = 0;
                    IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, num));
                    // FIXME: produces the type name List<!1> (generic parameter not resolved)
                    typeName = '!';
                    AppendInteger(typeName, num);
                    break;
                }

                case ELEMENT_TYPE_MVAR: // Generic parameter in a generic method definition, represented as number
                {
                    ULONG num = 0;
                    IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, num));
                    // FIXME: produces the type name List<!!1> (generic parameter not resolved)
                    typeName = "!!";
                    AppendInteger(typeName, num);
                    break;
                }

                default:
                    return E_INVALIDARG;
            }

            // Base type resolved, exit the peeling loop.
            break;
        }

        if (genericInstPushed)
        {
            // Generic arguments of this generic instantiation (which could be generic
            // instantiations too) will be parsed by subsequent loop iterations.
            continue;
        }

        IfFailRet(ApplyTypeWrappers(wrappers, pSig, pSigEnd, typeName));
        deliverTypeName(std::move(typeName));
    }

    return S_OK;
}

// Replace a VAR/MVAR reference in `methodArg` with the corresponding entry of
// `genericParameters` (indexed by the parameter number).
// An array wrapper around the generic parameter is kept, so for example `T[]`
// with `T` replaced by `string[]` becomes `string[][]`.
HRESULT ApplyGenericParameters(const std::vector<SigElementType> &genericParameters, CorElementType genericElemType,
                               SigElementType &methodArg)
{
    if (methodArg.genericElemType != genericElemType)
    {
        return S_OK;
    }

    if (methodArg.varNum >= genericParameters.size())
    {
        return E_INVALIDARG;
    }

    const SigElementType &replacement = genericParameters.at(methodArg.varNum);

    // ParseElementType() stores an array wrapper around the generic parameter in `elemType` (the outermost wrapper
    // type) and its suffix chain in `metadataTypeName`, so the replacement name must be inserted before the wrapper
    // suffix chain.
    if (methodArg.elemType != ELEMENT_TYPE_SZARRAY && methodArg.elemType != ELEMENT_TYPE_ARRAY)
    {
        methodArg.elemType = replacement.elemType;
        methodArg.metadataTypeName = replacement.metadataTypeName;
        methodArg.genericElemType = ELEMENT_TYPE_END;
        methodArg.varNum = 0;
        return S_OK;
    }

    // The replacement may be an array itself, so its own suffix chain follows the chain of the wrapper.
    const std::string &replacementName = replacement.metadataTypeName;
    size_t suffixPos = replacementName.size();
    while (suffixPos > 0 && replacementName.at(suffixPos - 1) == ']')
    {
        // Brackets of generic arguments (for example, "List<int[]>") are not part of the suffix chain,
        // so the chain is found by walking back over the trailing "[...]" groups only.
        const size_t openPos = replacementName.rfind('[', suffixPos - 1);
        if (openPos == std::string::npos)
        {
            break;
        }
        suffixPos = openPos;
    }

    std::string metadataTypeName(replacementName, 0, suffixPos);
    if (metadataTypeName.empty())
    {
        // Built-in element types carry no name in the debugger type data, so the C# keyword is used for the name.
        // If the element type has no built-in name either, the empty base name is kept and only the suffix is added.
        MetadataHelpers::GetBuiltInTypeName(replacement.elemType, metadataTypeName);
    }
    metadataTypeName += methodArg.metadataTypeName;
    metadataTypeName.append(replacementName, suffixPos, std::string::npos);

    methodArg.metadataTypeName = std::move(metadataTypeName);
    methodArg.genericElemType = ELEMENT_TYPE_END;
    methodArg.varNum = 0;
    return S_OK;
}

} // unnamed namespace

bool SigElementType::isAlias(const CorElementType elemType1, const CorElementType elemType2, const std::string &name2)
{
    // Primitive element types and their equivalent System.* types. A switch over the
    // element type avoids heap allocation and static initialization, and the dense
    // case values compile to a jump table.
    switch (elemType1)
    {
        case ELEMENT_TYPE_BOOLEAN:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Boolean";
        case ELEMENT_TYPE_CHAR:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Char";
        case ELEMENT_TYPE_I1:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.SByte";
        case ELEMENT_TYPE_U1:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Byte";
        case ELEMENT_TYPE_R8:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Double";
        case ELEMENT_TYPE_R4:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Single";
        case ELEMENT_TYPE_I4:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Int32";
        case ELEMENT_TYPE_U4:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.UInt32";
        case ELEMENT_TYPE_I8:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Int64";
        case ELEMENT_TYPE_U8:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.UInt64";
        case ELEMENT_TYPE_OBJECT:
            return elemType2 == ELEMENT_TYPE_CLASS && name2 == "System.Object";
        case ELEMENT_TYPE_I2:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.Int16";
        case ELEMENT_TYPE_U2:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.UInt16";
        case ELEMENT_TYPE_STRING:
            return elemType2 == ELEMENT_TYPE_CLASS && name2 == "System.String";
        case ELEMENT_TYPE_I:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.IntPtr";
        case ELEMENT_TYPE_U:
            return elemType2 == ELEMENT_TYPE_VALUETYPE && name2 == "System.UIntPtr";
        default:
            return false;
    }
}

bool SigElementType::areEqual(const SigElementType &arg) const
{
    return (elemType == arg.elemType &&
            metadataTypeName == arg.metadataTypeName &&
            // in case of generic type, must be applied to real type first
            genericElemType == ELEMENT_TYPE_END && arg.genericElemType == ELEMENT_TYPE_END) ||
           isAlias(elemType, arg.elemType, arg.metadataTypeName) ||
           isAlias(arg.elemType, elemType, metadataTypeName);
}

// https://github.com/dotnet/runtime/blob/57bfe474518ab5b7cfe6bf7424a79ce3af9d6657/docs/design/coreclr/profiling/davbr-blog-archive/samples/sigparse.cpp
// This blog post originally appeared on David Broman's blog on 10/13/2005

// Sig ::= MethodDefSig | MethodRefSig | StandAloneMethodSig | FieldSig | PropertySig | LocalVarSig
// MethodDefSig ::= [[HASTHIS] [EXPLICITTHIS]] (DEFAULT|VARARG|GENERIC GenParamCount) ParamCount RetType Param*
// MethodRefSig ::= [[HASTHIS] [EXPLICITTHIS]] VARARG ParamCount RetType Param* [SENTINEL Param+]
// StandAloneMethodSig ::= [[HASTHIS] [EXPLICITTHIS]] (DEFAULT|VARARG|C|STDCALL|THISCALL|FASTCALL) ParamCount RetType
// Param* [SENTINEL Param+] FieldSig ::= FIELD CustomMod* Type PropertySig ::= PROPERTY [HASTHIS] ParamCount CustomMod*
// Type Param* LocalVarSig ::= LOCAL_SIG Count (TYPEDBYREF | ([CustomMod] [Constraint])* [BYREF] Type)+

// -------------

// CustomMod ::= ( CMOD_OPT | CMOD_REQD ) ( TypeDefEncoded | TypeRefEncoded )
// Constraint ::= #define ELEMENT_TYPE_PINNED
// Param ::= CustomMod* ( TYPEDBYREF | [BYREF] Type )
// RetType ::= CustomMod* ( VOID | TYPEDBYREF | [BYREF] Type )
// Type ::= ( BOOLEAN | CHAR | I1 | U1 | U2 | U2 | I4 | U4 | I8 | U8 | R4 | R8 | I | U |
// | VALUETYPE TypeDefOrRefEncoded
// | CLASS TypeDefOrRefEncoded
// | STRING
// | OBJECT
// | PTR CustomMod* VOID
// | PTR CustomMod* Type
// | FNPTR MethodDefSig
// | FNPTR MethodRefSig
// | ARRAY Type ArrayShape
// | SZARRAY CustomMod* Type
// | GENERICINST (CLASS | VALUETYPE) TypeDefOrRefEncoded GenArgCount Type*
// | VAR Number
// | MVAR Number

// ArrayShape ::= Rank NumSizes Size* NumLoBounds LoBound*

// TypeDefOrRefEncoded ::= TypeDefEncoded | TypeRefEncoded
// TypeDefEncoded ::= 32-bit-3-part-encoding-for-typedefs-and-typerefs
// TypeRefEncoded ::= 32-bit-3-part-encoding-for-typedefs-and-typerefs

// ParamCount ::= 29-bit-encoded-integer
// GenArgCount ::= 29-bit-encoded-integer
// Count ::= 29-bit-encoded-integer
// Rank ::= 29-bit-encoded-integer
// NumSizes ::= 29-bit-encoded-integer
// Size ::= 29-bit-encoded-integer
// NumLoBounds ::= 29-bit-encoded-integer
// LoBounds ::= 29-bit-encoded-integer
// Number ::= 29-bit-encoded-integer

HRESULT ParseElementType(IMetaDataImport *pMDImport, PCCOR_SIGNATURE &pSig, PCCOR_SIGNATURE pSigEnd, DWORD flags,
                         SigElementType &sigElementType, std::vector<std::string> *pArgs, bool addElementTypeName)
{
    HRESULT hr = S_OK;

    // Collect array wrappers iteratively instead of recursing.
    std::vector<CorElementType> wrappers;

    // Scratch work-stack for SkipElementType(), reused across the generic arguments of
    // a GENERICINST element type, so that skipping them performs no per-argument
    // allocations.
    std::vector<int> skipWork;

    // Peel off wrapping element types (SZARRAY, ARRAY, BYREF) that modify the inner
    // type, then post-process the result.
    for (;;)
    {
        CorElementType elemType = ELEMENT_TYPE_MAX;
        IfFailRet(CorSigUncompressElementType_EndPtr(pSig, pSigEnd, elemType));
        sigElementType.elemType = elemType;

        if (elemType == ELEMENT_TYPE_SZARRAY || elemType == ELEMENT_TYPE_ARRAY)
        {
            // Record the array wrapper and continue the loop to parse the inner type.
            // The shape data of ARRAY follows the inner type in the signature, so it is
            // consumed after the loop by ApplyTypeWrappers().
            wrappers.push_back(elemType);
            // The inner type always needs its name.
            addElementTypeName = true;
            continue;
        }

        if (elemType == ELEMENT_TYPE_BYREF)
        {
            // In .NET metadata: 'out' has pdOut only, 'in' has pdIn only,
            // 'ref' has both pdIn and pdOut, or neither flag set.
            if ((flags & pdOut) != 0U && (flags & pdIn) == 0U)
            {
                sigElementType.parameterModifier = "out";
            }
            else if ((flags & pdIn) != 0U && (flags & pdOut) == 0U)
            {
                sigElementType.parameterModifier = "in";
            }
            else
            {
                sigElementType.parameterModifier = "ref";
            }

            addElementTypeName = true;
            continue;
        }

        switch (sigElementType.elemType)
        {
            case ELEMENT_TYPE_VOID:
            case ELEMENT_TYPE_BOOLEAN:
            case ELEMENT_TYPE_CHAR:
            case ELEMENT_TYPE_I1:
            case ELEMENT_TYPE_U1:
            case ELEMENT_TYPE_I2:
            case ELEMENT_TYPE_U2:
            case ELEMENT_TYPE_I4:
            case ELEMENT_TYPE_U4:
            case ELEMENT_TYPE_I8:
            case ELEMENT_TYPE_U8:
            case ELEMENT_TYPE_R4:
            case ELEMENT_TYPE_R8:
            case ELEMENT_TYPE_U:
            case ELEMENT_TYPE_I:
            case ELEMENT_TYPE_STRING:
            case ELEMENT_TYPE_OBJECT:
                if (addElementTypeName)
                {
                    hr = MetadataHelpers::GetBuiltInTypeName(sigElementType.elemType, sigElementType.metadataTypeName);
                    assert(SUCCEEDED(hr));
                }
                break;

            case ELEMENT_TYPE_VALUETYPE:
            case ELEMENT_TYPE_CLASS:
            {
                mdToken token = mdTokenNil;
                IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                sigElementType.typeToken = token;
                IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(token, pMDImport, sigElementType.metadataTypeName));
                break;
            }

            case ELEMENT_TYPE_VAR: // Generic parameter in a generic type definition, represented as number
            {
                ULONG num = 0;
                IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, num));
                sigElementType.genericElemType = ELEMENT_TYPE_VAR;
                sigElementType.varNum = num;
                break;
            }

            case ELEMENT_TYPE_MVAR: // Generic parameter in a generic method definition, represented as number
            {
                ULONG num = 0;
                IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, num));
                sigElementType.genericElemType = ELEMENT_TYPE_MVAR;
                sigElementType.varNum = num;
                break;
            }

            case ELEMENT_TYPE_GENERICINST: // A type modifier for generic types - List<>, Dictionary<>, ...
            {
                CorElementType innerElemType = ELEMENT_TYPE_MAX;
                IfFailRet(CorSigUncompressElementType_EndPtr(pSig, pSigEnd, innerElemType));
                if (innerElemType != ELEMENT_TYPE_CLASS && innerElemType != ELEMENT_TYPE_VALUETYPE)
                {
                    return E_NOTIMPL;
                }
                mdToken token = mdTokenNil;
                IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                sigElementType.typeToken = token;
                sigElementType.elemType = innerElemType;
                IfFailRet(MetadataHelpers::GetFQMDTypeNameByToken(token, pMDImport, sigElementType.metadataTypeName));
                ULONG number = 0;
                IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, number));
                for (ULONG i = 0; i < number; ++i)
                {
                    if (pArgs == nullptr)
                    {
                        IfFailRet(SkipElementType(skipWork, pSig, pSigEnd));
                    }
                    else
                    {
                        // Note, ParseGenTypeDisplayName() supports nested generic type parameters
                        // (for example, List<List<List<int>>>) and provides a ready-to-use "display" name.
                        std::string displayName;
                        IfFailRet(ParseGenTypeDisplayName(pMDImport, pSig, pSigEnd, displayName));
                        pArgs->emplace_back(std::move(displayName));
                    }
                }
                break;
            }

            case ELEMENT_TYPE_CMOD_REQD:
            case ELEMENT_TYPE_CMOD_OPT:
            {
                // Skip a custom modifier; for example, a `volatile` field has a
                // `modreq(System.Runtime.CompilerServices.IsVolatile)` modifier.
                mdToken token = mdTokenNil;
                IfFailRet(CorSigUncompressToken_EndPtr(pSig, pSigEnd, token));
                continue;
            }

            // TODO
            case ELEMENT_TYPE_TYPEDBYREF:
            case ELEMENT_TYPE_PTR: // int* ptr (unsafe code only)
                return E_NOTIMPL;

            default:
                return E_INVALIDARG;
        }

        // Base type resolved, exit the peeling loop.
        break;
    }

    // Apply the collected array suffixes ("[]", "[,]", ...) to the resolved type name.
    IfFailRet(ApplyTypeWrappers(wrappers, pSig, pSigEnd, sigElementType.metadataTypeName));

    // Set the outermost elemType if there were any wrappers.
    if (!wrappers.empty())
    {
        sigElementType.elemType = wrappers.front();
    }

    return S_OK;
}

HRESULT ParseMethodSig(IMetaDataImport *pMDImport, mdMethodDef methodDef, PCCOR_SIGNATURE pSig, PCCOR_SIGNATURE pSigEnd,
                       SigElementType &returnElementType, std::vector<SigElementType> &argElementTypes,
                       bool addElementTypeName, uint32_t *pMethodGenParamCount)
{
    HRESULT hr = S_OK;
    ULONG gParams = 0; // Count of signature generics
    ULONG cParams = 0; // Count of signature parameters.
    ULONG convFlags = 0;

    returnElementType.Clear();
    argElementTypes.clear();
    if (pMethodGenParamCount != nullptr)
    {
        *pMethodGenParamCount = 0;
    }

    // 1. calling convention for MethodDefSig:
    // [[HASTHIS] [EXPLICITTHIS]] (DEFAULT|VARARG|GENERIC GenParamCount)
    IfFailRet(CorSigUncompressCallingConv_EndPtr(pSig, pSigEnd, convFlags));

    // TODO add VARARG methods support.
    if ((convFlags & sigCallingConvMask) == sigMethodVararg)
    {
        return E_NOTIMPL;
    }

    // 2. count of generics if any
    if ((convFlags & sigMethodGeneric) != 0U)
    {
        IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, gParams));
        if (pMethodGenParamCount != nullptr)
        {
            *pMethodGenParamCount = static_cast<uint32_t>(gParams);
        }
    }

    // 3. count of params
    IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, cParams));

    // 4. return type
    IfFailRet(ParseElementType(pMDImport, pSig, pSigEnd, 0, returnElementType, nullptr, addElementTypeName));

    // 5. get next element from method signature.
    // Every parameter occupies at least one byte of the signature, so a param count larger than the
    // number of remaining bytes is malformed. Checking it before resize() prevents huge allocations
    // driven by corrupted metadata.
    if (static_cast<size_t>(cParams) > static_cast<size_t>(pSigEnd - pSig))
    {
        return META_E_BAD_SIGNATURE;
    }
    argElementTypes.resize(cParams);
    for (ULONG i = 0; i < cParams; ++i)
    {
        // The Param table is optional — not every parameter has a Param row.
        // If GetParamForMethodIndex fails, default to flags = 0 (plain 'ref').
        mdParamDef paramDef = mdParamDefNil;
        DWORD flags = 0;
        if (SUCCEEDED(pMDImport->GetParamForMethodIndex(methodDef, i + 1, &paramDef)) && paramDef != mdParamDefNil)
        {
            // Ignore GetParamProps failure — flags will remain 0.
            pMDImport->GetParamProps(paramDef, nullptr, nullptr, nullptr, 0, nullptr, &flags, nullptr, nullptr,
                                     nullptr);
        }
        IfFailRet(
            ParseElementType(pMDImport, pSig, pSigEnd, flags, argElementTypes.at(i), nullptr, addElementTypeName));
    }

    return S_OK;
}

HRESULT ParseFieldSig(IMetaDataImport *pMDImport, PCCOR_SIGNATURE pSig, PCCOR_SIGNATURE pSigEnd,
                      SigElementType &sigElementType, bool addElementTypeName, std::vector<std::string> *pArgs)
{
    HRESULT hr = S_OK;

    // 1. calling convention for FieldSig: FIELD
    ULONG convFlags = 0;
    IfFailRet(CorSigUncompressCallingConv_EndPtr(pSig, pSigEnd, convFlags));
    if (convFlags != sigField)
    {
        return E_INVALIDARG;
    }

    // 2. CustomMod* Type
    return ParseElementType(pMDImport, pSig, pSigEnd, 0, sigElementType, pArgs, addElementTypeName);
}

HRESULT ParseLiteralFieldSig(IMetaDataImport *pMDImport, PCCOR_SIGNATURE pSig, PCCOR_SIGNATURE pSigEnd,
                             SigConstant &sigConstant)
{
    if (pMDImport == nullptr || pSig == nullptr || pSigEnd == nullptr)
    {
        return E_POINTER;
    }

    sigConstant.Clear();

    // FieldSig ::= FIELD CustomMod* Type
    // Note, the constant value itself is not part of the signature: for fields it is stored in
    // the metadata Constant table (see IMetaDataImport::GetFieldProps()).
    return ParseFieldSig(pMDImport, pSig, pSigEnd, sigConstant.elementType, true, &sigConstant.args);
}

HRESULT ParseLiteralLocalSig(IMetaDataImport *pMDImport, PCCOR_SIGNATURE pSig, PCCOR_SIGNATURE pSigEnd,
                             SigConstant &sigConstant)
{
    if (pMDImport == nullptr || pSig == nullptr || pSigEnd == nullptr)
    {
        return E_POINTER;
    }

    sigConstant.Clear();

    // The local constant signature format is: CustomMod* Type Value
    HRESULT hr = S_OK;
    IfFailRet(ParseElementType(pMDImport, pSig, pSigEnd, 0, sigConstant.elementType, &sigConstant.args, true));

    // For local constants, the value is encoded in the signature right after the type.
    sigConstant.pRawValue = pSig;
    sigConstant.rawValueLength = static_cast<ULONG>(pSigEnd - pSig);

    // A null string constant is encoded as a single 0xFF byte.
    constexpr uint8_t nullStringMarker = 0xFF;
    if (sigConstant.elementType.elemType == ELEMENT_TYPE_STRING &&
        sigConstant.rawValueLength == 1 &&
        *sigConstant.pRawValue == nullStringMarker)
    {
        sigConstant.rawValueLength = 0;
    }

    return S_OK;
}

HRESULT ApplyGenericTypeParameters(const std::vector<SigElementType> &genericTypeParameters, SigElementType &methodArg)
{
    return ApplyGenericParameters(genericTypeParameters, ELEMENT_TYPE_VAR, methodArg);
}

HRESULT ApplyGenericMethodParameters(const std::vector<SigElementType> &genericMethodParameters,
                                     SigElementType &methodArg)
{
    return ApplyGenericParameters(genericMethodParameters, ELEMENT_TYPE_MVAR, methodArg);
}

HRESULT GetMethodArgCount(PCCOR_SIGNATURE pSig, PCCOR_SIGNATURE pSigEnd, uint32_t &count)
{
    HRESULT hr = S_OK;
    ULONG cParams = 0; // Count of signature parameters.
    ULONG convFlags = 0;

    count = 0;

    // 1. calling convention for MethodDefSig:
    // [[HASTHIS] [EXPLICITTHIS]] (DEFAULT|VARARG|GENERIC GenParamCount)
    IfFailRet(CorSigUncompressCallingConv_EndPtr(pSig, pSigEnd, convFlags));

    // TODO add VARARG methods support.
    if ((convFlags & sigCallingConvMask) == sigMethodVararg)
    {
        return E_NOTIMPL;
    }

    // 2. skip count of generics if any
    if ((convFlags & sigMethodGeneric) != 0U)
    {
        ULONG gParams = 0; // Count of signature generics
        IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, gParams));
    }

    // 3. count of params
    IfFailRet(CorSigUncompressData_EndPtr(pSig, pSigEnd, cParams));

    count = static_cast<uint32_t>(cParams);

    return S_OK;
}

} // namespace DNCDbg
