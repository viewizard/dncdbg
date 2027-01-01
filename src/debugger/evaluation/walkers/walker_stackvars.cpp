// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/metadata.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debugger/frames.h" // NOLINT(misc-include-cleaner) - unit tests related nolint
#include "debuginfo/debuginfo.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "metadata/sigparse.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace DNCDbg::Walkers
{

namespace
{

HRESULT WalkPrimaryConstructorParameterFields(IMetaDataImport *pMDImport, ICorDebugClass *pClass, mdTypeDef typeDef,
                                              ICorDebugValue *pInputValue, std::unordered_set<WSTRING> &usedNames,
                                              const WalkStackVarsCallback &cb)
{
    HRESULT hr = S_OK;
    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pInputValue, &trValue, &isNull));
    if (isNull == TRUE)
    {
        return S_OK;
    }

    // Reused for every field, so the walk does not allocate name buffers per field.
    WSTRING fieldName;
    WSTRING parameterName;
    std::string parameterNameUtf8;

    return MetadataEnumerations::ForEachField(pMDImport, typeDef, [&](mdFieldDef fieldDef) -> HRESULT
    {
        DWORD fieldAttr = 0;
        // Read the field name and attributes together. The common case needs a single metadata call and no
        // heap allocation, since MetadataName::ReadWString() reads typical names into a stack buffer.
        const auto readFieldName = [&](WCHAR *pName, ULONG nameSize, ULONG *pNameNeeded) -> HRESULT
        {
            return pMDImport->GetFieldProps(fieldDef, nullptr, pName, nameSize, pNameNeeded, &fieldAttr, nullptr,
                                            nullptr, nullptr, nullptr, nullptr);
        };
        if (FAILED(MetadataName::ReadWString(readFieldName, fieldName)))
        {
            return S_OK; // Return success to continue walking.
        }
        if ((fieldAttr & (fdStatic | fdLiteral)) != 0)
        {
            return S_OK; // Return success to continue walking.
        }

        // The cheap synthesized-name check first skips the generated-name kind scan for normal fields.
        if (!MetadataHelpers::IsSynthesizedLocalName(fieldName) ||
            MetadataHelpers::GetLocalOrFieldNameKind(fieldName) !=
                MetadataHelpers::GeneratedNameKind::PrimaryConstructorParameterField ||
            FAILED(MetadataHelpers::TryParseGeneratedName(fieldName, parameterName)) ||
            usedNames.find(parameterName) != usedNames.cend())
        {
            return S_OK; // Return success to continue walking.
        }

        const auto getValue = [&](ICorDebugValue **ppResultValue, std::string *) -> HRESULT
        {
            trValue.Free();
            IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pInputValue, &trValue, nullptr));
            ToRelease<ICorDebugObjectValue> trObjValue;
            IfFailRet(trValue->QueryInterface(IID_ICorDebugObjectValue, reinterpret_cast<void **>(&trObjValue)));
            IfFailRet(trObjValue->GetFieldValue(pClass, fieldDef, ppResultValue));
            return S_OK;
        };

        AssignUtf8Name(parameterName, parameterNameUtf8);
        IfFailRet(cb(parameterNameUtf8, getValue));
        if (hr == S_CAN_EXIT)
        {
            return S_CAN_EXIT; // Fast exit from the loop.
        }
        usedNames.insert(parameterName);

        return S_OK;
    });
}

} // unnamed namespace

HRESULT WalkStackVars(ICorDebugThread *pThread, FrameLevel frameLevel, const WalkStackVarsCallback &cb)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugFrame> trFrame;
    IfFailRet(GetFrameAt(pThread, frameLevel, &trFrame));
    if (trFrame == nullptr)
    {
        return E_FAIL;
    }

    ToRelease<ICorDebugFunction> trFunction;
    IfFailRet(trFrame->GetFunction(&trFunction));

    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trFunction->GetModule(&trModule));

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    mdMethodDef methodDef = mdMethodDefNil;
    IfFailRet(trFunction->GetToken(&methodDef));

    ToRelease<ICorDebugILFrame> trILFrame;
    IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));

    uint32_t currentIlOffset = 0;
    CorDebugMappingResult mappingResult = MAPPING_NO_INFO;
    IfFailRet(trILFrame->GetIP(&currentIlOffset, &mappingResult));
    if (mappingResult == MAPPING_UNMAPPED_ADDRESS || mappingResult == MAPPING_NO_INFO)
    {
        return E_FAIL;
    }

    // The enumerators are only needed for the counts, so they are released before the walk,
    // which also avoids holding debugger references during it.
    ULONG cLocals = 0;
    {
        ToRelease<ICorDebugValueEnum> trLocalsEnum;
        IfFailRet(trILFrame->EnumerateLocalVariables(&trLocalsEnum));
        IfFailRet(trLocalsEnum->GetCount(&cLocals));
    }

    ULONG cArguments = 0;
    {
        ToRelease<ICorDebugValueEnum> trArgumentEnum;
        IfFailRet(trILFrame->EnumerateArguments(&trArgumentEnum));
        IfFailRet(trArgumentEnum->GetCount(&cArguments));
    }

    // Note, we use the same order as vsdbg:
    // 1. "this" (real, or the "this" proxy field for async methods and lambdas).
    // 2. "real" arguments.
    // 3. "real" local variables.
    // 4. async/lambda object fields.

    DWORD methodAttr = 0;
    PCCOR_SIGNATURE pSig = nullptr;
    ULONG cbSig = 0;
    WSTRING methodName;
    // Read the method name, attributes and signature together. The common case needs a single metadata
    // call and no heap allocation, since MetadataName::ReadWString() reads typical names into a stack buffer.
    const auto readMethodName = [&](WCHAR *pName, ULONG nameSize, ULONG *pNameNeeded) -> HRESULT
    {
        return trMDImport->GetMethodProps(methodDef, nullptr, pName, nameSize, pNameNeeded, &methodAttr, &pSig, &cbSig,
                                          nullptr, nullptr);
    };
    IfFailRet(MetadataName::ReadWString(readMethodName, methodName));

    const bool isStatic = (methodAttr & mdStatic) != 0;

    MetadataHelpers::GeneratedCodeKind generatedCodeKind = MetadataHelpers::GeneratedCodeKind::Normal;
    ToRelease<ICorDebugValue> trCurrentThis; // Current "this". Note, for an async method or lambda this is a special
                                             // object (not the user's "this").
    ToRelease<ICorDebugValue> trUserThis;
    ToRelease<ICorDebugClass> trUserThisClass;
    mdTypeDef userThisTypeDef = mdTypeDefNil;
    // In case of a static method, this is definitely not an async/lambda case.
    if (!isStatic)
    {
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(trFunction->GetClass(&trClass));
        mdTypeDef typeDef = mdTypeDefNil;
        IfFailRet(trClass->GetToken(&typeDef));
        IfFailRet(MetadataHelpers::GetGeneratedCodeKind(trMDImport, methodName, typeDef, generatedCodeKind));
        hr = trILFrame->GetArgument(0, &trCurrentThis);
        if (hr == CORDBG_E_IL_VAR_NOT_AVAILABLE)
        {
            const auto getValue = [&](ICorDebugValue **, std::string *pFallbackTypeName) -> HRESULT
            {
                if (pFallbackTypeName != nullptr)
                {
                    EvalMetadataHelpers::GetFQDisplayRealCodeTypeName(trFrame, *pFallbackTypeName);
                }
                return CORDBG_E_IL_VAR_NOT_AVAILABLE;
            };

            IfFailRet(cb("this", getValue));
            if (hr == S_CAN_EXIT)
            {
                return S_OK;
            }
            // Reset trFrame/trILFrame, since they could be neutered by the `cb` call; we need to track this case.
            trFrame.Free();
            trILFrame.Free();
        }
        else if (FAILED(hr))
        {
            return hr;
        }
        else
        {
            if (generatedCodeKind == MetadataHelpers::GeneratedCodeKind::Normal)
            {
                trCurrentThis->AddRef();
                trUserThis = trCurrentThis.GetPtr();
                trClass->AddRef();
                trUserThisClass = trClass.GetPtr();
                userThisTypeDef = typeDef;
            }
            else
            {
                // Check whether we have a real "this" value (it should be stored in ThisProxyField).
                IfFailRet(EvalMetadataHelpers::FindThisProxyFieldValue(trMDImport, trClass, typeDef, trCurrentThis,
                                                                       &trUserThis));
                if (trUserThis != nullptr)
                {
                    IfFailRet(
                        EvalMetadataHelpers::GetFirstUserCodeEnclosingClass(trMDImport, typeDef, userThisTypeDef));
                    IfFailRet(trModule->GetClassFromToken(userThisTypeDef, &trUserThisClass));
                }
            }

            if (trUserThis != nullptr)
            {
                const auto getValue = [&](ICorDebugValue **ppResultValue, std::string *) -> HRESULT
                {
                    trUserThis->AddRef();
                    *ppResultValue = trUserThis;
                    return S_OK;
                };

                IfFailRet(cb("this", getValue));
                if (hr == S_CAN_EXIT)
                {
                    return S_OK;
                }
                // Reset trFrame/trILFrame, since they could be neutered by the `cb` call; we need to track this case.
                trFrame.Free();
                trILFrame.Free();
            }
        }
    }

    // A lambda can duplicate arguments into a display class local object. Make sure we call "cb" only once per unique
    // name. Note, usedNames is not used by the 'this' related code above, since it has "find first and return" logic.
    // At the same time, all code below ignores the 'this' argument/field check.
    std::unordered_set<WSTRING> usedNames;
    // Reserve space for the arguments and locals, so the set does not rehash while they are walked.
    usedNames.reserve(static_cast<size_t>(cArguments) + static_cast<size_t>(cLocals));

    // Reused for every variable, so the walk does not allocate name buffers per variable.
    WSTRING variableName;
    std::string variableNameUtf8;
    // The method signature is parsed lazily, at most once, when the debugger reports an optimized-away argument.
    bool signatureParseAttempted = false;
    bool signatureParsed = false;
    SigElementType returnElementType;
    std::vector<SigElementType> argElementTypes;

    for (ULONG i = isStatic ? 0 : 1; i < cArguments; i++)
    {
        // https://docs.microsoft.com/en-us/dotnet/framework/unmanaged-api/metadata/imetadataimport-getparamformethodindex-method
        // The ordinal position in the parameter list where the requested parameter occurs. Parameters are numbered
        // starting from one, with the method's return value in position zero. Note,
        // IMetaDataImport::GetParamForMethodIndex() doesn't include "this", but ICorDebugILFrame::GetArgument() does.
        // This is why we have different logic here.
        mdParamDef paramDef = mdParamDefNil;
        const ULONG idx = isStatic ? (i + 1) : i;
        if (FAILED(trMDImport->GetParamForMethodIndex(methodDef, idx, &paramDef)))
        {
            continue;
        }

        // Read the parameter name in one metadata call; typical names fit into a stack buffer.
        const auto readParamName = [&](WCHAR *pName, ULONG nameSize, ULONG *pNameNeeded) -> HRESULT
        {
            return trMDImport->GetParamProps(paramDef, nullptr, nullptr, pName, nameSize, pNameNeeded, nullptr, nullptr,
                                             nullptr, nullptr);
        };
        if (FAILED(MetadataName::ReadWString(readParamName, variableName)))
        {
            continue;
        }

        const auto getValue = [&](ICorDebugValue **ppResultValue, std::string *pFallbackTypeName) -> HRESULT
        {
            if (trFrame == nullptr || trILFrame == nullptr) // Force trFrame/trILFrame update.
            {
                // Release both, since trFrame could be non-null when the previous ICorDebugILFrame query failed.
                trFrame.Free();
                trILFrame.Free();
                IfFailRet(GetFrameAt(pThread, frameLevel, &trFrame));
                if (trFrame == nullptr)
                {
                    return E_FAIL;
                }
                IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));
            }

            hr = trILFrame->GetArgument(i, ppResultValue);
            if (hr == CORDBG_E_IL_VAR_NOT_AVAILABLE && pFallbackTypeName != nullptr)
            {
                // Parse the signature at most once for the method, reusing the buffers across arguments.
                // Note, a parse failure is not fatal: the fallback type name is best-effort only.
                if (!signatureParseAttempted)
                {
                    signatureParseAttempted = true;
                    signatureParsed = SUCCEEDED(ParseMethodSig(trMDImport, methodDef, pSig, pSig + cbSig,
                                                               returnElementType, argElementTypes, true));
                }
                if (signatureParsed)
                {
                    const ULONG index = isStatic ? i : (i - 1);
                    if (argElementTypes.size() > index)
                    {
                        *pFallbackTypeName = argElementTypes.at(index).metadataTypeName;
                    }
                }
            }
            return hr;
        };

        AssignUtf8Name(variableName, variableNameUtf8);
        IfFailRet(cb(variableNameUtf8, getValue));
        if (hr == S_CAN_EXIT)
        {
            return S_OK;
        }
        usedNames.insert(variableName);
        // Reset trFrame/trILFrame, since they could be neutered by the `cb` call; we need to track this case.
        trFrame.Free();
        trILFrame.Free();
    }

    for (uint32_t i = 0; i < cLocals; i++)
    {
        if (FAILED(DebugInfo::GetFrameNamedLocalVariable(trModule, methodDef, currentIlOffset, i, variableName)))
        {
            continue;
        }

        const auto getValue = [&](ICorDebugValue **ppResultValue, std::string *) -> HRESULT
        {
            if (trFrame == nullptr || trILFrame == nullptr) // Force trFrame/trILFrame update.
            {
                // Release both, since trFrame could be non-null when the previous ICorDebugILFrame query failed.
                trFrame.Free();
                trILFrame.Free();
                IfFailRet(GetFrameAt(pThread, frameLevel, &trFrame));
                if (trFrame == nullptr)
                {
                    return E_FAIL;
                }
                IfFailRet(trFrame->QueryInterface(IID_ICorDebugILFrame, reinterpret_cast<void **>(&trILFrame)));
            }
            return trILFrame->GetLocalVariable(i, ppResultValue);
        };

        // Note, this method could have lambdas inside; display class local objects must also be checked,
        // since these objects could hold the current method's local variables too.
        // The cheap synthesized-name check first skips the generated-name kind scan for normal locals.
        if (MetadataHelpers::IsSynthesizedLocalName(variableName) &&
            MetadataHelpers::GetLocalOrFieldNameKind(variableName) ==
                MetadataHelpers::GeneratedNameKind::DisplayClassLocalOrField)
        {
            ToRelease<ICorDebugValue> trDisplayClassValue;
            // A display class local could be unavailable (e.g. optimized away); skip it instead of failing the whole
            // walk.
            if (FAILED(getValue(&trDisplayClassValue, nullptr)))
            {
                continue;
            }
            IfFailRet(WalkGeneratedClassFields(trMDImport, trDisplayClassValue, currentIlOffset, usedNames, methodDef,
                                               trModule, cb));
            if (hr == S_CAN_EXIT)
            {
                return S_OK;
            }
            // Reset trFrame/trILFrame, since they could be neutered by the `cb` calls; we need to track this case.
            trFrame.Free();
            trILFrame.Free();
            continue;
        }

        AssignUtf8Name(variableName, variableNameUtf8);
        IfFailRet(cb(variableNameUtf8, getValue));
        if (hr == S_CAN_EXIT)
        {
            return S_OK;
        }
        usedNames.insert(variableName);
        // Reset trFrame/trILFrame, since they could be neutered by the `cb` call; we need to track this case.
        trFrame.Free();
        trILFrame.Free();
    }

    // Enumerate the local constants (literals) from the PDB.
    {
        std::vector<PDB::LocalConstant> localConstants;
        if (SUCCEEDED(DebugInfo::GetLocalConstants(trModule, methodDef, currentIlOffset, localConstants)))
        {
            for (const auto &constant : localConstants)
            {
                if (usedNames.find(constant.name) != usedNames.cend())
                {
                    continue;
                }

                // Skip compiler-generated constants.
                if (MetadataHelpers::IsSynthesizedLocalName(constant.name))
                {
                    continue;
                }

                const auto getValue = [&](ICorDebugValue **ppResultValue, std::string *pFallbackTypeName) -> HRESULT
                {
                    if (constant.signature.empty())
                    {
                        return E_POINTER;
                    }

                    PCCOR_SIGNATURE pConstSig = constant.signature.data();
                    PCCOR_SIGNATURE pConstSigEnd = pConstSig + constant.signature.size();

                    SigConstant sigConstant;
                    IfFailRet(ParseLiteralLocalSig(trMDImport, pConstSig, pConstSigEnd, sigConstant));

                    std::string realDisplayTypeName;
                    IfFailRet(
                        EvalExec::CreateLiteralLocalValue(pThread, sigConstant, ppResultValue, realDisplayTypeName));

                    if (pFallbackTypeName != nullptr)
                    {
                        *pFallbackTypeName = std::move(realDisplayTypeName);
                    }

                    return S_OK;
                };

                AssignUtf8Name(constant.name, variableNameUtf8);
                IfFailRet(cb(variableNameUtf8, getValue));
                if (hr == S_CAN_EXIT)
                {
                    return S_OK;
                }
                usedNames.insert(constant.name);
            }
        }
    }

    if (generatedCodeKind != MetadataHelpers::GeneratedCodeKind::Normal && trCurrentThis != nullptr)
    {
        IfFailRet(
            WalkGeneratedClassFields(trMDImport, trCurrentThis, currentIlOffset, usedNames, methodDef, trModule, cb));
        if (hr == S_CAN_EXIT)
        {
            return S_OK;
        }
    }

    if (trUserThis != nullptr && trUserThisClass != nullptr && TypeFromToken(userThisTypeDef) == mdtTypeDef)
    {
        IfFailRet(WalkPrimaryConstructorParameterFields(trMDImport, trUserThisClass, userThisTypeDef, trUserThis,
                                                        usedNames, cb));
        // Note, WalkPrimaryConstructorParameterFields() could return S_CAN_EXIT.
    }
    return S_OK;
}

} // namespace DNCDbg::Walkers
