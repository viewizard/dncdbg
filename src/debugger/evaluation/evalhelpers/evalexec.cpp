// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "config/config.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/valueprint.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "metadata/helpers.h"
#include "metadata/modules.h"
#include "utils/utf.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <gsl/span>
#include <iterator>
#include <limits>
#include <mutex>

namespace DNCDbg::EvalExec
{

namespace
{

// The in-memory System.Decimal layout (matches DotNetDecimal in expressionparser/helpers.cpp):
// flags (uint32: scale in bits 16-23, sign in bit 31), hi, lo, mid.
// The struct is used as a stack buffer to assemble the constant value without an intermediate copy.
struct DecimalMemoryLayout
{
    uint32_t flags = 0;
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint32_t mid = 0;
};
static_assert(sizeof(DecimalMemoryLayout) == 4 * sizeof(uint32_t), "Unexpected System.Decimal memory layout.");

// ToRelease wraps a single raw COM pointer, so an array of ToRelease can be passed to COM as an array of raw pointers.
static_assert(sizeof(ToRelease<ICorDebugType>) == sizeof(ICorDebugType *), "ToRelease must wrap a single raw pointer.");

std::mutex &GetTrSuppressFinalizeMutex()
{
    static std::mutex trSuppressFinalizeMutex;
    return trSuppressFinalizeMutex;
}

ToRelease<ICorDebugFunction> &GetTrSuppressFinalize()
{
    static ToRelease<ICorDebugFunction> trSuppressFinalize;
    return trSuppressFinalize;
}

HRESULT CreateLiteralValueImpl(ICorDebugThread *pThread, const SigConstant &sigConstant, UVCP_CONSTANT pRawValue,
                               ULONG rawValueLength, ICorDebugValue **ppLiteralValue, std::string &realDisplayTypeName,
                               bool valueInlineInSig = false)
{
    if (pThread == nullptr || ppLiteralValue == nullptr)
    {
        return E_POINTER;
    }

    *ppLiteralValue = nullptr;
    realDisplayTypeName.clear();
    HRESULT hr = S_OK;

    const SigElementType &sigElementType = sigConstant.elementType;
    const mdToken typeToken = sigElementType.typeToken;

    auto createByTypeDef = [&](ICorDebugModule *pModule, mdTypeDef typeDef) -> HRESULT
    {
        if (pModule == nullptr)
        {
            return E_POINTER;
        }

        ToRelease<ICorDebugClass> trClass;
        IfFailRet(pModule->GetClassFromToken(typeDef, &trClass));
        ToRelease<ICorDebugEval> trEval;
        IfFailRet(pThread->CreateEval(&trEval));
        IfFailRet(trEval->CreateValue(ELEMENT_TYPE_CLASS, trClass, ppLiteralValue));
        return S_OK;
    };

    // Create by fully-qualified metadata (FQMD) name.
    const auto createByFQMDName = [&](const WSTRING &wName) -> HRESULT
    {
        if (wName.empty())
        {
            return E_INVALIDARG;
        }

        IfFailRet(Modules::ForEachModule(pThread, [&](ICorDebugModule *pModule) -> HRESULT
        {
            if (pModule == nullptr)
            {
                return E_POINTER;
            }

            ToRelease<IMetaDataImport> trMDImportDef;
            IfFailRet(
                pModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImportDef)));

            mdTypeDef typeDef = mdTypeDefNil;
            if (FAILED(trMDImportDef->FindTypeDefByName(wName.c_str(), mdTypeDefNil, &typeDef)))
            {
                return S_OK; // Return success to continue walking.
            }

            IfFailRet(createByTypeDef(pModule, typeDef));
            return S_CAN_EXIT; // Fast exit from the loop.
        }));

        // Note, the walk reports success even when no module declares the type, so the created value stays unset
        // when the type was not found.
        if (*ppLiteralValue == nullptr)
        {
            return E_INVALIDARG;
        }

        return S_OK;
    };

    const auto createNullObjectValue = [&]() -> HRESULT
    {
        ToRelease<ICorDebugEval> trEval;
        IfFailRet(pThread->CreateEval(&trEval));
        IfFailRet(trEval->CreateValue(ELEMENT_TYPE_CLASS, nullptr, ppLiteralValue));
        return S_OK;
    };

    CorElementType elemType = sigElementType.elemType;

    switch (elemType)
    {
        case ELEMENT_TYPE_OBJECT:
        {
            IfFailRet(createNullObjectValue());
            break;
        }
        case ELEMENT_TYPE_ARRAY:
        case ELEMENT_TYPE_SZARRAY:
        {
            // Note, ConvertMetadataToDisplayName() consumes the generic arguments from the span,
            // so an owned copy of the arguments is required here.
            std::vector<std::string> argsStorage = sigConstant.args;
            gsl::span<std::string> args(argsStorage);
            realDisplayTypeName = MetadataHelpers::ConvertMetadataToDisplayName(sigElementType.metadataTypeName, &args);

            IfFailRet(createNullObjectValue());
            break;
        }
        case ELEMENT_TYPE_VALUETYPE:
        {
            // TODO add support for generic types
            if (MetadataHelpers::ParseTotalGenericArity(sigElementType.metadataTypeName) != 0)
            {
                return E_NOTIMPL;
            }

            ToRelease<ICorDebugFrame> trFrame;
            IfFailRet(pThread->GetActiveFrame(&trFrame));
            if (trFrame == nullptr)
            {
                return E_FAIL; // The active frame is native, so there is no module to resolve the constant type in.
            }
            ToRelease<ICorDebugFunction> trFunction;
            IfFailRet(trFrame->GetFunction(&trFunction));
            ToRelease<ICorDebugModule> trModule;
            IfFailRet(trFunction->GetModule(&trModule));

            // The signature value holds the whole 13-byte decimal, so a shorter value is a malformed signature.
            // Check it before the debuggee allocates the value, so nothing is created for a malformed signature.
            const bool isSignatureDecimal = valueInlineInSig && sigElementType.metadataTypeName == "System.Decimal";
            constexpr size_t decimalSignatureValueSize = 13;
            if (isSignatureDecimal && rawValueLength < decimalSignatureValueSize)
            {
                return E_INVALIDARG; // Do not read the value past its end.
            }

            ToRelease<ICorDebugClass> trClass;
            if (TypeFromToken(typeToken) == mdtTypeDef)
            {
                IfFailRet(trModule->GetClassFromToken(typeToken, &trClass));
            }
            else if (TypeFromToken(typeToken) == mdtTypeRef)
            {
                ToRelease<IMetaDataImport> trMDImport;
                IfFailRet(
                    trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

                // Note, IMetaDataImport::GetTypeRefProps() returns a fully-qualified name.
                ULONG nameSize = 0;
                IfFailRet(trMDImport->GetTypeRefProps(typeToken, nullptr, nullptr, 0, &nameSize));
                WSTRING wName(nameSize, '\0');
                IfFailRet(trMDImport->GetTypeRefProps(typeToken, nullptr, wName.data(), nameSize, nullptr));

                IfFailRet(Modules::ForEachModule(pThread, [&](ICorDebugModule *pModule) -> HRESULT
                {
                    if (pModule == nullptr)
                    {
                        return E_POINTER;
                    }

                    ToRelease<IMetaDataImport> trMDImportDef;
                    IfFailRet(pModule->GetMetaDataInterface(IID_IMetaDataImport,
                                                            reinterpret_cast<IUnknown **>(&trMDImportDef)));

                    mdTypeDef typeDef = mdTypeDefNil;
                    if (FAILED(trMDImportDef->FindTypeDefByName(wName.c_str(), mdTypeDefNil, &typeDef)))
                    {
                        return S_OK; // Return success to continue walking.
                    }

                    IfFailRet(pModule->GetClassFromToken(typeDef, &trClass));

                    return S_CAN_EXIT; // Fast exit from the loop.
                }));
            }
            else if (TypeFromToken(typeToken) == mdtTypeSpec)
            {
                return E_NOTIMPL;
            }
            else
            {
                return E_INVALIDARG;
            }

            if (trClass == nullptr)
            {
                return E_INVALIDARG;
            }

            ToRelease<ICorDebugValue> trBoxedValue;
            IfFailRet(EvalWaiter::WaitEvalResult(pThread, &trBoxedValue, [&](ICorDebugEval *pEval) -> HRESULT
            {
                // Note, this code execution is protected by the EvalWaiter mutex.
                ToRelease<ICorDebugEval2> trEval2;
                IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
                IfFailRet(trEval2->NewParameterizedObjectNoConstructor(trClass, 0, nullptr));
                return S_OK;
            }));

            if (trBoxedValue == nullptr)
            {
                return E_FAIL;
            }

            ToRelease<ICorDebugValue> trValue;
            IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trBoxedValue, &trValue, nullptr));

            ToRelease<ICorDebugGenericValue> trGenericValue;
            IfFailRet(trValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));

            // Note, for local constants Roslyn serializes System.Decimal in the PDB local constant signature
            // format (13 bytes: 1 scale byte with the sign in bit 7 and three uint32 values lo, mid, hi), not as the
            // raw 16-byte in-memory struct (flags, hi, lo, mid).
            const void *pSetValueData = pRawValue;
            DecimalMemoryLayout decimalValue{};
            if (isSignatureDecimal)
            {
                // Local constant signature decimal layout:
                //   byte 0:     packed scale byte (sign in bit 7, scale in bits 0-6)
                //   bytes 1-4:  lo  (uint32 LE)
                //   bytes 5-8:  mid (uint32 LE)
                //   bytes 9-12: hi  (uint32 LE)
                constexpr uint32_t scaleValueMask = 0x7F;
                constexpr uint32_t scaleSignMask = 0x80;
                // Flags uint32 encoding (scale in bits 16-23, sign in bit 31).
                constexpr uint32_t flagsScaleShift = 16;
                constexpr uint32_t flagsSignBit = 0x80000000U;
                // Local constant signature decimal byte offsets (LE uint32 after the scale byte).
                constexpr size_t blobOffLo = 1;
                constexpr size_t blobOffMid = 5;
                constexpr size_t blobOffHi = 9;

                const auto *pBlob = static_cast<const uint8_t *>(pRawValue);
                const uint8_t scaleByte = pBlob[0];
                const uint32_t scale = scaleByte & scaleValueMask;
                const bool isNegative = (scaleByte & scaleSignMask) != 0;
                // Fill in the in-memory layout directly: flags, hi, lo, mid.
                decimalValue.flags = scale << flagsScaleShift;
                if (isNegative)
                {
                    decimalValue.flags |= flagsSignBit;
                }
                std::memcpy(&decimalValue.lo, pBlob + blobOffLo, sizeof(uint32_t));
                std::memcpy(&decimalValue.mid, pBlob + blobOffMid, sizeof(uint32_t));
                std::memcpy(&decimalValue.hi, pBlob + blobOffHi, sizeof(uint32_t));
                pSetValueData = &decimalValue;
            }

            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
            IfFailRet(trGenericValue->SetValue(const_cast<void *>(pSetValueData)));
            *ppLiteralValue = trValue.Detach();
            break;
        }
        case ELEMENT_TYPE_CLASS:
        {
            // TODO add support for generic types
            if (MetadataHelpers::ParseTotalGenericArity(sigElementType.metadataTypeName) != 0)
            {
                return E_NOTIMPL;
            }

            ToRelease<ICorDebugFrame> trFrame;
            IfFailRet(pThread->GetActiveFrame(&trFrame));
            if (trFrame == nullptr)
            {
                return E_FAIL; // The active frame is native, so there is no module to resolve the constant type in.
            }
            ToRelease<ICorDebugFunction> trFunction;
            IfFailRet(trFrame->GetFunction(&trFunction));
            ToRelease<ICorDebugModule> trModule;
            IfFailRet(trFunction->GetModule(&trModule));

            if (TypeFromToken(typeToken) == mdtTypeDef)
            {
                IfFailRet(createByTypeDef(trModule, typeToken));
            }
            else if (TypeFromToken(typeToken) == mdtTypeRef)
            {
                ToRelease<IMetaDataImport> trMDImport;
                IfFailRet(
                    trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

                // Note, IMetaDataImport::GetTypeRefProps() returns a fully-qualified name.
                ULONG nameSize = 0;
                IfFailRet(trMDImport->GetTypeRefProps(typeToken, nullptr, nullptr, 0, &nameSize));
                WSTRING wName(nameSize, '\0');
                IfFailRet(trMDImport->GetTypeRefProps(typeToken, nullptr, wName.data(), nameSize, nullptr));
                IfFailRet(createByFQMDName(wName));
            }
            else if (TypeFromToken(typeToken) == mdtTypeSpec)
            {
                // Note, ConvertMetadataToDisplayName() consumes the generic arguments from the span,
                // so an owned copy of the arguments is required here.
                std::vector<std::string> argsStorage = sigConstant.args;
                gsl::span<std::string> args(argsStorage);
                realDisplayTypeName =
                    MetadataHelpers::ConvertMetadataToDisplayName(sigElementType.metadataTypeName, &args);

                IfFailRet(createNullObjectValue());
            }
            else
            {
                return E_INVALIDARG;
            }
            break;
        }
        case ELEMENT_TYPE_STRING:
        {
            if (rawValueLength == 0)
            {
                ToRelease<ICorDebugClass> trClass;
                IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::String, &trClass));
                ToRelease<ICorDebugEval> trEval;
                IfFailRet(pThread->CreateEval(&trEval));
                IfFailRet(trEval->CreateValue(ELEMENT_TYPE_CLASS, trClass, ppLiteralValue));
            }
            else
            {
                const auto *pStrValue = reinterpret_cast<const WCHAR *>(pRawValue);
                const auto strLen = static_cast<ULONG>(rawValueLength / sizeof(WCHAR));
                IfFailRet(EvalWaiter::WaitEvalResult(pThread, ppLiteralValue, [&](ICorDebugEval *pEval) -> HRESULT
                {
                    // Note, this code execution is protected by the EvalWaiter mutex.
                    ToRelease<ICorDebugEval2> trEval2;
                    IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
                    IfFailRet(trEval2->NewStringWithLength(pStrValue, strLen));
                    return S_OK;
                }));
            }
            break;
        }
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
        case ELEMENT_TYPE_I:
        case ELEMENT_TYPE_U:
        {
            // Note, ELEMENT_TYPE_I/U are not supported by ICorDebugEval::CreateValue(), so the
            // value is created as the same-width ELEMENT_TYPE_I4/U4 primitive (ELEMENT_TYPE_I8/U8
            // for the 64-bit debugger) instead, with the real display type name overridden. Also,
            // the constant value blob for native-sized integers may be shorter than the value
            // size (Roslyn stores nint/nuint constants in the smallest fitting size, e.g. a
            // 4-byte blob for a value that fits in 32 bits), while
            // ICorDebugGenericValue::SetValue() copies the full value size: copy only the known
            // blob size bytes into a pointer-sized buffer, extending the value to the full size
            // (zero-extension for ELEMENT_TYPE_U, sign-extension for ELEMENT_TYPE_I), otherwise
            // the memory past the blob would be read.
            const void *pSetValueData = pRawValue;
            uintptr_t rawValue = 0;
            if (elemType == ELEMENT_TYPE_I || elemType == ELEMENT_TYPE_U)
            {
                size_t copySize = 0;
                if (pRawValue != nullptr && rawValueLength > 0)
                {
                    // The value size is known (e.g. for local constants the value is encoded in
                    // the signature).
                    copySize = std::min<size_t>(rawValueLength, sizeof(uintptr_t));
                }
                else if (pRawValue != nullptr)
                {
                    // Note, GetFieldProps() reports pcchValue == 0 for non-string constants, so
                    // rawValueLength cannot be used to get the constant value blob size for field
                    // constants. The constant value points into the metadata #Blob heap right
                    // after the entry compressed length prefix (ECMA-335 II.24.2.4), and Roslyn
                    // stores native-sized integer constants in the smallest fitting size (e.g. a
                    // 4-byte blob for a value that fits in 32 bits), so read that prefix byte as
                    // the blob size. If the prefix does not look like a numeric constant blob
                    // size, do not read the blob at all to avoid reading memory past it.
                    constexpr size_t intConstantBlobSize32 = 4;
                    constexpr size_t intConstantBlobSize64 = 8;

                    const size_t blobSize = static_cast<const uint8_t *>(pRawValue)[-1];
                    if (blobSize == intConstantBlobSize32 || blobSize == intConstantBlobSize64)
                    {
                        copySize = std::min(blobSize, sizeof(uintptr_t));
                    }
                }

                // Note, when the blob already holds the full value, it is passed to SetValue() as is, without a copy.
                // Otherwise, the shorter blob is widened into a local buffer.
                if (copySize != sizeof(uintptr_t))
                {
                    if (copySize > 0)
                    {
                        std::memcpy(&rawValue, pRawValue, copySize);
                        if (elemType == ELEMENT_TYPE_I)
                        {
                            // Sign-extend the truncated value (e.g., a negative nint constant).
                            const size_t signBitOffset = (copySize * std::numeric_limits<uint8_t>::digits) - 1;
                            const uintptr_t signBit = static_cast<uintptr_t>(1) << signBitOffset;
                            if ((rawValue & signBit) != 0)
                            {
                                rawValue |= ~(signBit - 1);
                            }
                        }
                    }
                    // Note, rawValue stays zero when the blob size is unknown, so a zero-initialized value is created.
                    pSetValueData = &rawValue;
                }

                if (elemType == ELEMENT_TYPE_I)
                {
                    realDisplayTypeName = "nint";
                    elemType = sizeof(intptr_t) == 4 ? ELEMENT_TYPE_I4 : ELEMENT_TYPE_I8;
                }
                else
                {
                    realDisplayTypeName = "nuint";
                    elemType = sizeof(uintptr_t) == 4 ? ELEMENT_TYPE_U4 : ELEMENT_TYPE_U8;
                }
            }

            ToRelease<ICorDebugEval> trEval;
            IfFailRet(pThread->CreateEval(&trEval));
            ToRelease<ICorDebugValue> trValue;
            IfFailRet(trEval->CreateValue(elemType, nullptr, &trValue));
            ToRelease<ICorDebugGenericValue> trGenericValue;
            IfFailRet(trValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
            IfFailRet(trGenericValue->SetValue(const_cast<void *>(pSetValueData)));
            *ppLiteralValue = trValue.Detach();
            break;
        }
        default:
            return E_INVALIDARG;
    }
    return S_OK;
}

// Returns CORDBG_E_DEBUGGING_DISABLED if function evaluation is disabled by the eval flags
// and the specifier does not force evaluation.
HRESULT CheckFuncEvalAllowed(FormatSpecifier specifier)
{
    if ((specifier & FormatSpecifier::ForceEvaluation) == FormatSpecifier::None &&
        (Config::GetEvalFlags() & Config::evalNoFuncEval) != 0U)
    {
        return CORDBG_E_DEBUGGING_DISABLED;
    }

    return S_OK;
}

} // unnamed namespace

HRESULT CallFunction(ICorDebugThread *pThread, ICorDebugFunction *pFunc, ICorDebugType *pArgType,
                     std::vector<ToRelease<ICorDebugType>> *pTrMethodGenericTypes, ICorDebugValue **ppArgsValue,
                     uint32_t argsValueCount, FormatSpecifier specifier, ICorDebugValue **ppEvalResult)
{
    assert((ppArgsValue == nullptr && argsValueCount == 0) || (ppArgsValue != nullptr && argsValueCount > 0));

    HRESULT hr = S_OK;
    IfFailRet(CheckFuncEvalAllowed(specifier));

    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    if (pArgType != nullptr)
    {
        EvalMetadataHelpers::EnumerateTypeParameters(pArgType, trTypeParams);
    }
    if (pTrMethodGenericTypes != nullptr && !pTrMethodGenericTypes->empty())
    {
        if (trTypeParams.empty())
        {
            // Note, take over the whole storage, since ToRelease is move-only.
            trTypeParams = std::move(*pTrMethodGenericTypes);
        }
        else
        {
            // Note, move the entries in bulk, since ToRelease is move-only.
            trTypeParams.insert(trTypeParams.end(), std::make_move_iterator(pTrMethodGenericTypes->begin()),
                                std::make_move_iterator(pTrMethodGenericTypes->end()));
        }
        pTrMethodGenericTypes->clear();
    }

#ifdef BIT64
    assert(trTypeParams.size() <= static_cast<size_t>(std::numeric_limits<uint32_t>::max()));
#endif

    return EvalWaiter::WaitEvalResult(pThread, ppEvalResult, [&](ICorDebugEval *pEval) -> HRESULT
    {
        // Note, this code execution is protected by the EvalWaiter mutex.
        HRESULT hr = S_OK;
        ToRelease<ICorDebugEval2> trEval2;
        IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
        IfFailRet(trEval2->CallParameterizedFunction(pFunc, static_cast<uint32_t>(trTypeParams.size()),
                                                     reinterpret_cast<ICorDebugType **>(trTypeParams.data()),
                                                     argsValueCount, ppArgsValue));
        return S_OK;
    });
}

HRESULT CallOverriddenToString(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                               std::string &output)
{
    if ((Config::GetEvalFlags() & Config::evalNoToString) != 0U)
    {
        return CORDBG_E_DEBUGGING_DISABLED;
    }

    HRESULT hr = S_OK;

    ToRelease<ICorDebugValue2> trInputValue2;
    IfFailRet(pInputValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trInputValue2)));
    ToRelease<ICorDebugType> trInputType;
    IfFailRet(trInputValue2->GetExactType(&trInputType));

    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(Walkers::WalkMethods(trInputType, false, nullptr,
                                   [&](bool isStatic, const std::string &methodName, Walkers::ReturnElementType &,
                                       std::vector<SigElementType> &methodArgs, uint32_t /*methodGenParamCount*/,
                                       const Walkers::GetFunctionCallback &getFunction) -> HRESULT
    {
        if (isStatic || !methodArgs.empty() || methodName != "ToString")
        {
            return S_OK; // Return success to continue walking.
        }

        IfFailRet(getFunction(&trFunc));

        return S_CAN_EXIT; // Fast exit from the loop, since we already found trFunc.
    }));

    if (trFunc == nullptr)
    {
        return E_INVALIDARG;
    }

    ToRelease<ICorDebugValue> trRefValue;
    IfFailRet(CallFunction(pThread, trFunc, trInputType.GetPtr(), nullptr, &pInputValue, 1, specifier, &trRefValue));

    if (trRefValue == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trRefValue, &trValue, nullptr));
    return PrintStringValue(trValue, output);
}

HRESULT CallConstructor(ICorDebugThread *pThread, ICorDebugFunction *pConstrFunc,
                        std::vector<ToRelease<ICorDebugType>> &trTypeParams, ICorDebugValue **ppArgsValue,
                        uint32_t argsValueCount, ICorDebugValue **ppEvalResult)
{
    assert((ppArgsValue == nullptr && argsValueCount == 0) || (ppArgsValue != nullptr && argsValueCount > 0));

    HRESULT hr = S_OK;

    IfFailRet(EvalWaiter::WaitEvalResult(pThread, ppEvalResult, [&](ICorDebugEval *pEval) -> HRESULT
    {
        // Note, this code execution is protected by the EvalWaiter mutex.
        ToRelease<ICorDebugEval2> trEval2;
        IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));

        // Note, ICorDebugEval2::NewParameterizedObject uses the VALIDATE_POINTER_TO_OBJECT_ARRAY macro
        // unconditionally (unlike CallParameterizedFunction, which guards it with `if (nArgs > 0)`),
        // so rgpArgs must be non-null even when nArgs == 0, otherwise it returns E_INVALIDARG (0x80070057).
        // To satisfy this requirement when there are no arguments, pass a pointer to a local null value.
        ICorDebugValue *pEmptyArgs = nullptr;
        IfFailRet(trEval2->NewParameterizedObject(pConstrFunc, static_cast<uint32_t>(trTypeParams.size()),
                                                  reinterpret_cast<ICorDebugType **>(trTypeParams.data()),
                                                  argsValueCount, ppArgsValue != nullptr ? ppArgsValue : &pEmptyArgs));
        return S_OK;
    }));

    return S_OK;
}

// Runs the class initialization (the static constructor) for the type if it has not run yet.
// Note, the static constructor is triggered by allocating the type object itself, so no constructor is called directly.
HRESULT CallStaticConstructor(ICorDebugThread *pThread, ICorDebugType *pType, FormatSpecifier specifier)
{
    HRESULT hr = S_OK;
    IfFailRet(CheckFuncEvalAllowed(specifier));

    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(pType->GetType(&elemType));

    std::vector<ToRelease<ICorDebugType>> trTypeParams;
    EvalMetadataHelpers::EnumerateTypeParameters(pType, trTypeParams);

#ifdef BIT64
    assert(trTypeParams.size() <= static_cast<size_t>(std::numeric_limits<uint32_t>::max()));
#endif

    ToRelease<ICorDebugClass> trClass;
    IfFailRet(pType->GetClass(&trClass));

    ToRelease<ICorDebugValue> trTypeObject;
    IfFailRet(EvalWaiter::WaitEvalResult(pThread, &trTypeObject, [&](ICorDebugEval *pEval) -> HRESULT
    {
        // Note, this code execution is protected by the EvalWaiter mutex.
        ToRelease<ICorDebugEval2> trEval2;
        IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
        IfFailRet(
            trEval2->NewParameterizedObjectNoConstructor(trClass, static_cast<uint32_t>(trTypeParams.size()),
                                                         reinterpret_cast<ICorDebugType **>(trTypeParams.data())));
        return S_OK;
    }));

    if (elemType == ELEMENT_TYPE_CLASS)
    {
        const std::scoped_lock lock(GetTrSuppressFinalizeMutex());
        ToRelease<ICorDebugFunction> &trSuppressFinalize = GetTrSuppressFinalize();

        if (trSuppressFinalize == nullptr)
        {
            static const std::string moduleFileName("System.Private.CoreLib.dll");
            static const WSTRING gcTypeName(W("System.GC"));
            static const WSTRING suppressFinalizeMethodName(W("SuppressFinalize"));
            IfFailRet(EvalMetadataHelpers::FindFunctionInModule(pThread, moduleFileName, gcTypeName,
                                                                suppressFinalizeMethodName, &trSuppressFinalize));
            if (trSuppressFinalize == nullptr)
            {
                return E_FAIL;
            }
        }

        IfFailRet(
            CallFunction(pThread, trSuppressFinalize, pType, nullptr, trTypeObject.GetRef(), 1, specifier, nullptr));
    }

    return S_OK;
}

HRESULT CreateArray(ICorDebugThread *pThread, ICorDebugType *pElementType, std::vector<uint32_t> &dimensions,
                    ICorDebugValue **ppEvalResult)
{
    if (dimensions.empty())
    {
        return E_INVALIDARG;
    }

    HRESULT hr = S_OK;

    IfFailRet(EvalWaiter::WaitEvalResult(pThread, ppEvalResult, [&](ICorDebugEval *pEval) -> HRESULT
    {
        // Note, this code execution is protected by the EvalWaiter mutex.
        ToRelease<ICorDebugEval2> trEval2;
        IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));

        // The `lowBounds` parameter is not used in `ICorDebugEval2::NewParameterizedArray`; ignore it.
        // https://github.com/dotnet/runtime/blob/cb8ddc8cac0182e932903d921bd09300be7ae2a6/src/coreclr/debug/di/rsthread.cpp#L10178
        IfFailRet(trEval2->NewParameterizedArray(pElementType, static_cast<uint32_t>(dimensions.size()),
                                                 dimensions.data(), nullptr));
        return S_OK;
    }));

    return S_OK;
}

HRESULT CreateBooleanValue(ICorDebugThread *pThread, ICorDebugValue **ppValue, bool setToTrue)
{
    if (pThread == nullptr || ppValue == nullptr)
    {
        return E_INVALIDARG;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugEval> trEval;
    IfFailRet(pThread->CreateEval(&trEval));

    ToRelease<ICorDebugValue> trValue;
    IfFailRet(trEval->CreateValue(ELEMENT_TYPE_BOOLEAN, nullptr, &trValue));

    if (setToTrue)
    {
        uint8_t boolValue = 1; // TRUE

        // The managed debugging API copies the whole value, so the TRUE value can only be written into a value that
        // has the size of a boolean.
        uint32_t cbSize = 0;
        IfFailRet(trValue->GetSize(&cbSize));
        if (cbSize != sizeof(boolValue))
        {
            return E_FAIL;
        }

        ToRelease<ICorDebugGenericValue> trGenericValue;
        IfFailRet(trValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
        IfFailRet(trGenericValue->SetValue(static_cast<void *>(&boolValue)));
    }

    *ppValue = trValue.Detach();
    return S_OK;
}

HRESULT CreateLiteralFieldValue(ICorDebugThread *pThread, const SigConstant &sigConstant, UVCP_CONSTANT pRawValue,
                                ULONG rawValueLength, ICorDebugValue **ppLiteralValue, std::string &realDisplayTypeName)
{
    // https://learn.microsoft.com/en-us/dotnet/csharp/programming-guide/classes-and-structs/constants
    // Only the C# built-in types may be declared as const. Reference type constants other than String can only be
    // initialized with a null value. User-defined types, including classes, structs, and arrays, cannot be const.

    if (pRawValue == nullptr || pThread == nullptr || ppLiteralValue == nullptr)
    {
        return E_INVALIDARG;
    }

    if (sigConstant.elementType.elemType == ELEMENT_TYPE_STRING)
    {
        // https://learn.microsoft.com/en-us/dotnet/core/unmanaged-api/metadata/interfaces/imetadataimport-getfieldprops-method
        // pcchValue [out] The size in chars of ppValue, or zero if no string exists.
        // In case of ELEMENT_TYPE_STRING this is the length in WCHARs, so convert it to a length in bytes
        // since CreateLiteralValueImpl() relies on this.
        rawValueLength = static_cast<ULONG>(rawValueLength * sizeof(WCHAR));
    }

    return CreateLiteralValueImpl(pThread, sigConstant, pRawValue, rawValueLength, ppLiteralValue, realDisplayTypeName);
}

HRESULT CreateLiteralLocalValue(ICorDebugThread *pThread, const SigConstant &sigConstant,
                                ICorDebugValue **ppLiteralValue, std::string &realDisplayTypeName)
{
    // https://learn.microsoft.com/en-us/dotnet/csharp/programming-guide/classes-and-structs/constants
    // Only the C# built-in types may be declared as const. Reference type constants other than String can only be
    // initialized with a null value. User-defined types, including classes, structs, and arrays, cannot be const.

    if (pThread == nullptr || sigConstant.pRawValue == nullptr || ppLiteralValue == nullptr)
    {
        return E_INVALIDARG;
    }

    // For local constants, the value is encoded in the signature (see ParseLiteralLocalSig()).
    return CreateLiteralValueImpl(pThread, sigConstant, sigConstant.pRawValue, sigConstant.rawValueLength,
                                  ppLiteralValue, realDisplayTypeName, true);
}

HRESULT CreateNullValue(ICorDebugThread *pThread, ICorDebugValue **ppValue)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugEval> trEval;
    IfFailRet(pThread->CreateEval(&trEval));
    // ICorDebugEval::CreateValue
    // If the value of elementType is ELEMENT_TYPE_CLASS, you get an "ICorDebugReferenceValue" (returned in ppValue)
    // representing the null object reference. You can use this object to pass null to a function evaluation that has
    // object reference parameters. You cannot set the ICorDebugValue to anything; it always remains null.
    return trEval->CreateValue(ELEMENT_TYPE_CLASS, nullptr, ppValue);
}

// Creates a default (zero-initialized) value for the given signature element type.
// Used as a fallback when ICorDebugType::GetStaticFieldValue() reports CORDBG_E_STATIC_VAR_NOT_AVAILABLE,
// i.e., when the static field storage has not been allocated yet (e.g., a `ThreadStatic` field).
HRESULT CreateStaticFieldDefaultValue(ICorDebugThread *pThread, const SigElementType &sigElementType,
                                      ICorDebugValue **ppResultValue, std::string &realDisplayTypeName)
{
    HRESULT hr = S_OK;
    realDisplayTypeName.clear();
    CorElementType elemType = sigElementType.elemType;

    switch (elemType)
    {
        case ELEMENT_TYPE_OBJECT:
        {
            ToRelease<ICorDebugEval> trEval;
            IfFailRet(pThread->CreateEval(&trEval));
            return trEval->CreateValue(ELEMENT_TYPE_CLASS, nullptr, ppResultValue);
        }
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
        case ELEMENT_TYPE_I:
        case ELEMENT_TYPE_U:
        {
            if (elemType == ELEMENT_TYPE_I)
            {
                realDisplayTypeName = "nint";
                elemType = sizeof(intptr_t) == 4 ? ELEMENT_TYPE_I4 : ELEMENT_TYPE_I8;
            }
            else if (elemType == ELEMENT_TYPE_U)
            {
                realDisplayTypeName = "nuint";
                elemType = sizeof(uintptr_t) == 4 ? ELEMENT_TYPE_U4 : ELEMENT_TYPE_U8;
            }

            return PrimitiveTypes::CreateICorValue(pThread, elemType, nullptr, ppResultValue);
        }
        case ELEMENT_TYPE_STRING:
        {
            ToRelease<ICorDebugClass> trClass;
            IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::String, &trClass));
            ToRelease<ICorDebugEval> trEval;
            IfFailRet(pThread->CreateEval(&trEval));
            return trEval->CreateValue(ELEMENT_TYPE_CLASS, trClass, ppResultValue);
        }
        case ELEMENT_TYPE_ARRAY:
        case ELEMENT_TYPE_SZARRAY:
        {
            // TODO add support for generic array element types
            if (sigElementType.genericElemType != ELEMENT_TYPE_END ||
                MetadataHelpers::ParseTotalGenericArity(sigElementType.metadataTypeName) != 0)
            {
                return E_NOTIMPL;
            }

            ToRelease<ICorDebugClass> trClass;
            IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::Array, &trClass));
            ToRelease<ICorDebugClass2> trClass2;
            IfFailRet(trClass->QueryInterface(IID_ICorDebugClass2, reinterpret_cast<void **>(&trClass2)));
            ToRelease<ICorDebugType> trType;
            IfFailRet(trClass2->GetParameterizedType(ELEMENT_TYPE_CLASS, 0, nullptr, &trType));

            ToRelease<ICorDebugEval> trEval;
            IfFailRet(pThread->CreateEval(&trEval));
            ToRelease<ICorDebugEval2> trEval2;
            IfFailRet(trEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
            IfFailRet(trEval2->CreateValueForType(trType, ppResultValue));

            // TODO use the real displayTypeName with proper type parameters
            //      and the corresponding ICorDebugAppDomain2::GetArrayOrPointerType() logic
            realDisplayTypeName = sigElementType.metadataTypeName;
            std::replace(realDisplayTypeName.begin(), realDisplayTypeName.end(), '+', '.');
            return S_OK;
        }
        case ELEMENT_TYPE_VALUETYPE:
        {
            // TODO add support for generic types
            if (MetadataHelpers::ParseTotalGenericArity(sigElementType.metadataTypeName) != 0)
            {
                return E_NOTIMPL;
            }

            // TODO use the real displayTypeName with proper type parameters for FindType()
            std::string fakeDisplayTypeName = sigElementType.metadataTypeName;
            std::replace(fakeDisplayTypeName.begin(), fakeDisplayTypeName.end(), '+', '.');
            std::vector<std::string> identifiers = MetadataHelpers::SplitFQDisplayTypeName(fakeDisplayTypeName);

            int nextIdentifier = 0;
            ToRelease<ICorDebugType> trType;
            const PDB::ImportsAndAliases pdbImports;
            IfFailRet(
                EvalMetadataHelpers::FindType(identifiers, nextIdentifier, pThread, nullptr, pdbImports, &trType));

            ToRelease<ICorDebugClass> trClass;
            IfFailRet(trType->GetClass(&trClass));
            IfFailRet(CreateValueType(pThread, trClass, nullptr, ppResultValue));
            return S_OK;
        }
        case ELEMENT_TYPE_CLASS:
        {
            // TODO add support for generic types
            if (MetadataHelpers::ParseTotalGenericArity(sigElementType.metadataTypeName) != 0)
            {
                return E_NOTIMPL;
            }

            // TODO use the real displayTypeName with proper type parameters for FindType()
            std::string fakeDisplayTypeName = sigElementType.metadataTypeName;
            std::replace(fakeDisplayTypeName.begin(), fakeDisplayTypeName.end(), '+', '.');
            std::vector<std::string> identifiers = MetadataHelpers::SplitFQDisplayTypeName(fakeDisplayTypeName);

            int nextIdentifier = 0;
            ToRelease<ICorDebugType> trType;
            const PDB::ImportsAndAliases pdbImports;
            IfFailRet(
                EvalMetadataHelpers::FindType(identifiers, nextIdentifier, pThread, nullptr, pdbImports, &trType));

            ToRelease<ICorDebugEval> trEval;
            IfFailRet(pThread->CreateEval(&trEval));
            ToRelease<ICorDebugEval2> trEval2;
            IfFailRet(trEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
            IfFailRet(trEval2->CreateValueForType(trType, ppResultValue));
            return S_OK;
        }
        default:
            return E_NOTIMPL;
    }
}

HRESULT CreateString(ICorDebugThread *pThread, const std::string &value, ICorDebugValue **ppNewString)
{
    const auto value16t = ToUtf16(value);
    return EvalWaiter::WaitEvalResult(pThread, ppNewString, [&](ICorDebugEval *pEval) -> HRESULT
    {
        // Note, this code execution is protected by the EvalWaiter mutex.
        HRESULT hr = S_OK;
        IfFailRet(pEval->NewString(value16t.c_str()));
        return S_OK;
    });
}

HRESULT CreateValueType(ICorDebugThread *pThread, ICorDebugClass *pValueTypeClass, void *pValueData,
                        ICorDebugValue **ppValue)
{
    HRESULT hr = S_OK;
    // Create value (without calling a constructor)
    IfFailRet(EvalWaiter::WaitEvalResult(pThread, ppValue, [&](ICorDebugEval *pEval) -> HRESULT
    {
        // Note, this code execution is protected by the EvalWaiter mutex.
        ToRelease<ICorDebugEval2> trEval2;
        IfFailRet(pEval->QueryInterface(IID_ICorDebugEval2, reinterpret_cast<void **>(&trEval2)));
        IfFailRet(trEval2->NewParameterizedObjectNoConstructor(pValueTypeClass, 0, nullptr));
        return S_OK;
    }));

    if (pValueData == nullptr)
    {
        return S_OK;
    }

    if (*ppValue == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugValue> trEditableValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(*ppValue, &trEditableValue, nullptr));

    ToRelease<ICorDebugGenericValue> trGenericValue;
    IfFailRet(trEditableValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
    return trGenericValue->SetValue(pValueData);
}

void Cleanup()
{
    const std::scoped_lock lock(GetTrSuppressFinalizeMutex());

    GetTrSuppressFinalize().Free();
}

} // namespace DNCDbg::EvalExec
