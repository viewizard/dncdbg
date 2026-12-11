// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/handler_elementaccess.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "utils/hresult.h"
#include <cassert>
#include <cstdint>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace dncdbg::EvalStackMachine
{

namespace
{

// Whether binding on a null object must be prevented. This is the case for a conditional element access
// (`a?[1]`), where a null object short-circuits the rest of the expression instead of failing.
enum class PreventBindingOnNull : uint8_t
{
    No = 0,
    Yes = 1
};

// Call the indexer (`this[...]`) of a non-array object. The result is stored in resultEntry.
// Kept separate from ElementAccessHelper() to keep the stack frame of the array path small.
HRESULT CallIndexer(const EvalData &ed, ICorDebugValue *pObjectValue, ICorDebugValue *pRealValue,
                    const std::vector<ToRelease<ICorDebugValue>> &trIndexValues, EvalStackEntry &resultEntry)
{
    HRESULT hr = S_OK;
    const auto argCount = static_cast<uint32_t>(trIndexValues.size());

    std::vector<SigElementType> funcArgs(argCount);
    for (uint32_t i = 0; i < argCount; ++i)
    {
        ToRelease<ICorDebugValue> trValueArg;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trIndexValues.at(i), &trValueArg, nullptr));
        IfFailRet(GetArgData(trValueArg, funcArgs.at(i).metadataTypeName, funcArgs.at(i).elemType));
    }

    ToRelease<ICorDebugValue2> trRealValue2;
    IfFailRet(pRealValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trRealValue2)));
    ToRelease<ICorDebugType> trRealType;
    IfFailRet(trRealValue2->GetExactType(&trRealType));

    ToRelease<ICorDebugFunction> trFunc;
    IfFailRet(Walkers::WalkIndexers(trRealType,
        [&](std::vector<SigElementType> &methodArgs,
            const Walkers::GetFunctionCallback &getFunction) -> HRESULT
        {
            if (funcArgs.size() != methodArgs.size())
            {
                return S_OK; // Return success to continue walking.
            }

            for (size_t i = 0; i < funcArgs.size(); ++i)
            {
                // TODO: implicit casts must be handled here.
                if (funcArgs.at(i) != methodArgs.at(i))
                {
                    return S_OK; // Return success to continue walking.
                }
            }
            IfFailRet(getFunction(&trFunc));
            return S_CAN_EXIT; // Fast exit from the loop, since we already found trFunc.
        }));

    if (trFunc == nullptr)
    {
        return E_INVALIDARG;
    }

    // The object value is passed as the `this` argument, followed by the index values.
    std::vector<ICorDebugValue *> pValueArgs;
    pValueArgs.reserve(argCount + 1);
    pValueArgs.emplace_back(pObjectValue);
    for (uint32_t i = 0; i < argCount; ++i)
    {
        pValueArgs.emplace_back(trIndexValues.at(i).GetPtr());
    }

    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(pObjectValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));

    resultEntry.ResetEntry();
    return EvalExec::CallFunction(ed.pThread, trFunc, trType.GetPtr(), nullptr, pValueArgs.data(),
                                  argCount + 1, ed.specifier, &resultEntry.trValue);
}

HRESULT ElementAccessHelper(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                            const EvalData &ed, PreventBindingOnNull preventBindingOnNull)
{
    const uint32_t argCount = opcode.count;
    assert(evalStack.size() > argCount); // The object of the element access (at least) must be on the stack.

    // The object entry lies below the index entries. Its state is checked before any index is resolved,
    // so the index entries of a short-circuited access (`a?.b[expr]` on a null `a`) are discarded unresolved.
    // Note, the reference to the object entry stays valid, since pop_front() and erase() only remove other elements.
    const auto objectIt = std::next(evalStack.begin(), argCount);
    EvalStackEntry &resultEntry = *objectIt;
    if (resultEntry.preventBinding)
    {
        evalStack.erase(evalStack.begin(), objectIt);
        return S_OK;
    }

    HRESULT hr = S_OK;
    std::vector<ToRelease<ICorDebugValue>> trIndexValues(argCount);
    // The front stack entry holds the last argument, so the index values are collected back to front.
    for (uint32_t argIndex = argCount; argIndex > 0; --argIndex)
    {
        IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trIndexValues.at(argIndex - 1), nullptr, output));
        evalStack.pop_front();
    }

    ToRelease<ICorDebugValue> trObjectValue;
    std::unique_ptr<Walkers::SetterData> setterData;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trObjectValue, &setterData, output));

    ToRelease<ICorDebugValue> trRealValue;
    BOOL isNull = FALSE;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trObjectValue, &trRealValue, &isNull));
    if (isNull == TRUE)
    {
        if (preventBindingOnNull == PreventBindingOnNull::Yes)
        {
            resultEntry.preventBinding = true;
            return S_OK;
        }

        return E_INVALIDARG;
    }

    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(trRealValue->GetType(&elemType));

    if (elemType == ELEMENT_TYPE_SZARRAY || elemType == ELEMENT_TYPE_ARRAY)
    {
        // ICorDebugArrayValue::GetElement expects uint32_t indices in the rank (argument) order.
        std::vector<uint32_t> indexes(argCount);
        for (uint32_t i = 0; i < argCount; ++i)
        {
            IfFailRet(PrimitiveTypes::ForceCastToUint(trIndexValues.at(i), indexes.at(i)));
        }

        resultEntry.trValue.Free();
        resultEntry.realDisplayTypeName.clear();
        resultEntry.identifiers.clear();
        resultEntry.setterData = std::move(setterData);
        return EvalValueHelpers::GetArrayElement(trRealValue, indexes, &resultEntry.trValue);
    }

    if (elemType == ELEMENT_TYPE_STRING ||
        elemType == ELEMENT_TYPE_CLASS ||
        elemType == ELEMENT_TYPE_VALUETYPE)
    {
        return CallIndexer(ed, trObjectValue.GetPtr(), trRealValue.GetPtr(), trIndexValues, resultEntry);
    }

    return E_INVALIDARG;
}

} // unnamed namespace

HRESULT ElementAccessExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output, const EvalData &ed)
{
    return ElementAccessHelper(opcode, evalStack, output, ed, PreventBindingOnNull::No);
}

HRESULT ElementBindingExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output, const EvalData &ed)
{
    return ElementAccessHelper(opcode, evalStack, output, ed, PreventBindingOnNull::Yes);
}

} // namespace dncdbg::EvalStackMachine
