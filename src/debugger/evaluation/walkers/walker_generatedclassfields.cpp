// Copyright (c) 2020-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "debuginfo/debuginfo.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "utils/hresult.h"
#include "utils/torelease.h"
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace DNCDbg::Walkers
{

namespace
{

// Number of field tokens fetched per enumeration call. Display classes are usually small,
// so one batch covers most of them without keeping a per-frame vector of all field tokens.
constexpr ULONG displayClassFieldBatchSize = 8;

// Owns a metadata field enumerator, so the handle is closed on every exit path,
// including early exits from the walk and exceptions thrown while pushing frames.
class FieldEnumerator
{
  public:

    FieldEnumerator() = default;
    ~FieldEnumerator()
    {
        Close();
    }

    FieldEnumerator(const FieldEnumerator &) = delete;
    FieldEnumerator &operator=(const FieldEnumerator &) = delete;

    FieldEnumerator(FieldEnumerator &&other) noexcept
        : m_pMDImport(other.m_pMDImport),
          m_hEnum(other.m_hEnum)
    {
        other.m_pMDImport = nullptr;
        other.m_hEnum = nullptr;
    }

    FieldEnumerator &operator=(FieldEnumerator &&other) noexcept
    {
        if (this != &other)
        {
            Close();
            m_pMDImport = other.m_pMDImport;
            m_hEnum = other.m_hEnum;
            other.m_pMDImport = nullptr;
            other.m_hEnum = nullptr;
        }
        return *this;
    }

    // Fetches the next batch of fields. `fieldCount` is zero when the enumeration is exhausted.
    [[nodiscard]] HRESULT FetchNextBatch(IMetaDataImport *pMDImport, mdTypeDef typeDef, mdFieldDef *pFields,
                                         ULONG &fieldCount)
    {
        fieldCount = 0;
        m_pMDImport = pMDImport;
        const HRESULT hr = pMDImport->EnumFields(&m_hEnum, typeDef, pFields, displayClassFieldBatchSize, &fieldCount);
        if (FAILED(hr) || fieldCount == 0)
        {
            Close();
        }
        return hr;
    }

  private:

    void Close()
    {
        if (m_hEnum != nullptr)
        {
            if (m_pMDImport != nullptr)
            {
                m_pMDImport->CloseEnum(m_hEnum);
            }
            m_hEnum = nullptr;
        }
        m_pMDImport = nullptr;
    }

    IMetaDataImport *m_pMDImport = nullptr;
    HCORENUM m_hEnum = nullptr;
};

// A single compiler-generated display class (closure) being walked.
// Frames are kept on an explicit stack instead of recursing into nested display classes.
struct DisplayClassFrame
{
    // Owns the nested display class value; empty for the root frame, whose value is owned by the caller.
    ToRelease<ICorDebugValue> trOwnedValue;
    // The input value of this display class: borrowed for the root frame, owned via trOwnedValue for nested frames.
    ICorDebugValue *pInputValue = nullptr;
    ToRelease<ICorDebugClass> trClass;
    mdTypeDef typeDef = mdTypeDefNil;
    // Fields are enumerated lazily, so a frame keeps only the current batch instead of all field tokens.
    FieldEnumerator fieldEnumerator;
    std::array<mdFieldDef, displayClassFieldBatchSize> fieldBatch{};
    ULONG fieldBatchCount = 0;
    ULONG nextFieldIndex = 0;
};

// Initializes `frame` with the display class of pValue. Null values and null references are skipped,
// which leaves `frame.pInputValue` as nullptr.
HRESULT InitDisplayClassFrame(ICorDebugValue *pValue, ToRelease<ICorDebugValue> trOwnedValue, DisplayClassFrame &frame)
{
    HRESULT hr = S_OK;
    if (pValue == nullptr)
    {
        return S_OK;
    }

    BOOL isNull = FALSE;
    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pValue, &trValue, &isNull));
    if (isNull == TRUE)
    {
        return S_OK;
    }

    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));
    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trType->GetClass(&trClass));
    mdTypeDef currentTypeDef = mdTypeDefNil;
    IfFailRet(trClass->GetToken(&currentTypeDef));

    frame.trOwnedValue = std::move(trOwnedValue);
    frame.pInputValue = pValue;
    frame.trClass = std::move(trClass);
    frame.typeDef = currentTypeDef;
    return S_OK;
}

// Gets the field value of the display class. The value is dereferenced again on every call,
// since it could be neutered by an eval call in `cb` on a previous iteration.
HRESULT GetDisplayClassFieldValue(ICorDebugValue *pInputValue, ICorDebugClass *pClass, mdFieldDef fieldDef,
                                  ICorDebugValue **ppResultValue)
{
    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pInputValue, &trValue));
    ToRelease<ICorDebugObjectValue> trObjValue;
    IfFailRet(trValue->QueryInterface(IID_ICorDebugObjectValue, reinterpret_cast<void **>(&trObjValue)));
    return trObjValue->GetFieldValue(pClass, fieldDef, ppResultValue);
}

} // unnamed namespace

// Note, could return S_CAN_EXIT for fast exit.
HRESULT WalkGeneratedClassFields(IMetaDataImport *pMDImport, ICorDebugValue *pInputValue, uint32_t currentIlOffset,
                                 std::unordered_set<WSTRING> &usedNames, mdMethodDef methodDef,
                                 ICorDebugModule *pModule, const WalkStackVarsCallback &cb)
{
    HRESULT hr = S_OK;
    // The root display class is kept on the stack. Nested display classes are kept in a vector,
    // which is allocated only when a nested display class is found.
    DisplayClassFrame rootFrame;
    IfFailRet(InitDisplayClassFrame(pInputValue, ToRelease<ICorDebugValue>(), rootFrame));
    if (rootFrame.pInputValue == nullptr)
    {
        return S_OK;
    }
    // Declared after rootFrame, so the nested frames are destroyed first.
    std::vector<DisplayClassFrame> nestedFrames;

    // Reused for every field to avoid a heap allocation per field.
    WSTRING mdName;
    while (true)
    {
        // The last nested display class is the current frame; the root display class is current when there are none.
        DisplayClassFrame &frame = nestedFrames.empty() ? rootFrame : nestedFrames.back();
        if (frame.nextFieldIndex >= frame.fieldBatchCount)
        {
            frame.nextFieldIndex = 0;
            IfFailRet(frame.fieldEnumerator.FetchNextBatch(pMDImport, frame.typeDef, frame.fieldBatch.data(),
                                                           frame.fieldBatchCount));
            if (frame.fieldBatchCount == 0)
            {
                if (nestedFrames.empty())
                {
                    break; // The root display class is walked completely.
                }
                nestedFrames.pop_back();
                continue;
            }
        }

        const mdFieldDef fieldDef = frame.fieldBatch.at(frame.nextFieldIndex);
        ++frame.nextFieldIndex;

        // Read the field name and attributes together. The common case needs a single metadata call and no
        // heap allocation, since MetadataName::ReadWString() reads typical names into a stack buffer.
        DWORD fieldAttr = 0;
        const auto readFieldName = [&](WCHAR *pName, ULONG nameSize, ULONG *pNameNeeded) -> HRESULT
        {
            return pMDImport->GetFieldProps(fieldDef, nullptr, pName, nameSize, pNameNeeded, &fieldAttr, nullptr,
                                            nullptr, nullptr, nullptr, nullptr);
        };
        if (FAILED(MetadataName::ReadWString(readFieldName, mdName)))
        {
            continue; // Continue walking.
        }
        if ((fieldAttr & (fdStatic | fdLiteral)) != 0)
        {
            continue; // Continue walking.
        }

        // Copy the value pointers out of the frame, since pushing a nested display class can reallocate
        // the nested frames vector and invalidate the frame reference.
        ICorDebugValue *const pFrameValue = frame.pInputValue;
        ICorDebugClass *const pFrameClass = frame.trClass.GetPtr();
        const auto getValue = [pFrameValue, pFrameClass, fieldDef](ICorDebugValue **ppResultValue,
                                                                   std::string *) -> HRESULT
        {
            return GetDisplayClassFieldValue(pFrameValue, pFrameClass, fieldDef, ppResultValue);
        };

        // The cheap synthesized-name check first skips the generated-name kind scans for normal fields.
        if (MetadataHelpers::IsSynthesizedLocalName(mdName))
        {
            const MetadataHelpers::GeneratedNameKind generatedNameKind =
                MetadataHelpers::GetLocalOrFieldNameKind(mdName);
            if (generatedNameKind == MetadataHelpers::GeneratedNameKind::DisplayClassLocalOrField)
            {
                // The nested display class is walked next, before the remaining fields of the current class.
                ToRelease<ICorDebugValue> trDisplayClassValue;
                IfFailRet(GetDisplayClassFieldValue(pFrameValue, pFrameClass, fieldDef, &trDisplayClassValue));
                // Take the raw pointer before the move: argument evaluation order is unspecified.
                ICorDebugValue *const pDisplayClassValue = trDisplayClassValue.GetPtr();
                DisplayClassFrame nestedFrame;
                IfFailRet(InitDisplayClassFrame(pDisplayClassValue, std::move(trDisplayClassValue), nestedFrame));
                if (nestedFrame.pInputValue != nullptr)
                {
                    nestedFrames.push_back(std::move(nestedFrame));
                }
            }
            else if (generatedNameKind == MetadataHelpers::GeneratedNameKind::HoistedLocalField)
            {
                // Check that the hoisted local is in scope before parsing its name, so out-of-scope hoisted locals
                // are skipped without allocating the parsed name.
                // Note, if this check fails for any reason, ignore it and show the variable anyway, since it is not a
                // fatal error.
                int32_t index = 0;
                if (SUCCEEDED(MetadataHelpers::TryParseSlotIndex(mdName, index)) &&
                    index >= 0 &&
                    !DebugInfo::IsHoistedLocalInScope(pModule, methodDef, currentIlOffset,
                                                      static_cast<uint32_t>(index)))
                {
                    continue; // Continue walking.
                }

                WSTRING wLocalName;
                if (FAILED(MetadataHelpers::TryParseGeneratedName(mdName, wLocalName)) ||
                    usedNames.find(wLocalName) != usedNames.cend())
                {
                    continue; // Continue walking.
                }

                IfFailRet(cb(ToUtf8(wLocalName.c_str()), getValue));
                if (hr == S_CAN_EXIT)
                {
                    return S_CAN_EXIT; // Fast exit from the loop.
                }
                usedNames.insert(std::move(wLocalName));
            }
            // Ignore any other compiler-generated fields.
        }
        else if (usedNames.find(mdName) == usedNames.cend())
        {
            IfFailRet(cb(ToUtf8(mdName.c_str()), getValue));
            if (hr == S_CAN_EXIT)
            {
                return S_CAN_EXIT; // Fast exit from the loop.
            }
            usedNames.insert(mdName);
        }
    }

    return S_OK;
}

} // namespace DNCDbg::Walkers
