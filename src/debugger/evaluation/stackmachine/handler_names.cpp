// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/handler_names.h"
#include "metadata/helpers.h"
#include "utils/hresult.h"
#include <cassert>
#include <utility>
#include <vector>

namespace DNCDbg::EvalStackMachine
{

HRESULT IdentifierName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string & /*output*/,
                       const EvalData & /*ed*/)
{
    // The internal names are restored in place, since the copy is needed for the stack entry anyway.
    std::string argString = opcode.str;
    ReplaceInternalNames(argString, true);

    EvalStackEntry &entry = evalStack.emplace_front();
    entry.identifiers.emplace_back(std::move(argString));
    entry.editable = true;
    return S_OK;
}

HRESULT GenericName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                    const EvalData &ed)
{
    HRESULT hr = S_OK;
    const uint32_t argCount = opcode.count;
    // Note, the generic types are collected back to front, since the front stack entry holds the last generic argument.
    std::vector<ToRelease<ICorDebugType>> trGenericTypes;
    trGenericTypes.reserve(argCount);
    for (uint32_t i = 0; i < argCount; ++i)
    {
        ToRelease<ICorDebugValue> trValue;
        ToRelease<ICorDebugType> trType;
        hr = GetFrontStackEntryValue(evalStack, ed, &trValue, nullptr, output);
        if (hr == S_OK)
        {
            ToRelease<ICorDebugValue2> trValue2;
            IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
            IfFailRet(trValue2->GetExactType(&trType));
        }
        else
        {
            IfFailRet(GetFrontStackEntryType(evalStack, ed, &trType, output));
        }

        trGenericTypes.emplace_back(trType.Detach());
        evalStack.pop_front();
    }

    // The identifier must hold the generic type names in source order, which is opposite to the order in
    // which the types were collected. So the names are generated from the collected types back to front and
    // appended to the identifier, without repeated insertion at the front.
    std::string argString = opcode.str;
    argString.push_back('<');
    std::string genericTypeName;
    for (uint32_t i = argCount; i > 0; --i)
    {
        if (i != argCount)
        {
            argString.push_back(',');
        }

        IfFailRet(MetadataHelpers::GetFQDisplayTypeName(trGenericTypes.at(i - 1).GetPtr(), genericTypeName));
        argString += genericTypeName;
    }
    argString.push_back('>');

    EvalStackEntry &entry = evalStack.emplace_front();
    entry.identifiers.emplace_back(std::move(argString));
    entry.trGenericTypeCache = std::move(trGenericTypes);
    entry.editable = true;
    return S_OK;
}

HRESULT MemberBindingExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack,
                                std::string &output, const EvalData &ed)
{
    assert(evalStack.size() > 1);
    assert(evalStack.front().identifiers.size() == 1); // Exactly one unresolved identifier must be here.
    assert(!evalStack.front().trValue);                // The front element should hold only an unresolved identifier.

    // The identifier is moved out, since the entry holding it is removed from the stack.
    std::string identifier = std::move(evalStack.front().identifiers.at(0));
    // Only the member's generics are needed, so the cache is moved out together with the identifier and is then
    // either moved to the entry of the object or dropped. Move-assignment replaces (and so releases) any generics
    // cached for the object.
    std::vector<ToRelease<ICorDebugType>> trGenericTypes = std::move(evalStack.front().trGenericTypeCache);
    evalStack.pop_front();

    EvalStackEntry &resultEntry = evalStack.front();
    if (resultEntry.preventBinding)
    {
        return S_OK;
    }

    HRESULT hr = S_OK;
    ToRelease<ICorDebugValue> trValue;
    std::unique_ptr<Walkers::SetterData> setterData;
    IfFailRet(GetFrontStackEntryValue(evalStack, ed, &trValue, &setterData, output));
    // The resolved value may be the value that the entry already holds, so the previous reference is released
    // by the move assignment itself; assigning the detached pointer would not release it.
    resultEntry.trValue = std::move(trValue);
    resultEntry.realDisplayTypeName.clear();
    resultEntry.identifiers.clear();
    resultEntry.setterData = std::move(setterData);

    ToRelease<ICorDebugReferenceValue> trReferenceValue;
    IfFailRet(
        resultEntry.trValue->QueryInterface(IID_ICorDebugReferenceValue, reinterpret_cast<void **>(&trReferenceValue)));
    BOOL isNull = FALSE;
    IfFailRet(trReferenceValue->IsNull(&isNull));

    if (isNull == TRUE)
    {
        // The member of a null object is not bound, so the rest of the expression is short-circuited.
        resultEntry.preventBinding = true;
    }
    else
    {
        resultEntry.identifiers.emplace_back(std::move(identifier));
        resultEntry.trGenericTypeCache = std::move(trGenericTypes);
    }

    return S_OK;
}

HRESULT SimpleMemberAccessExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack,
                                     std::string & /*output*/, const EvalData & /*ed*/)
{
    assert(evalStack.size() > 1);
    assert(!evalStack.front().trValue);                // The front element should hold only an unresolved identifier.
    assert(evalStack.front().identifiers.size() == 1); // Exactly one unresolved identifier must be here.

    // The identifier is moved out, since the entry holding it is removed from the stack.
    std::string identifier = std::move(evalStack.front().identifiers.at(0));
    // Only the method's generics are needed, so the cache is moved out and then either moved to the left
    // operand entry or dropped. Move-assignment replaces (and so releases) any generics cached for the left operand.
    std::vector<ToRelease<ICorDebugType>> trGenericTypes = std::move(evalStack.front().trGenericTypeCache);
    evalStack.pop_front();
    if (!evalStack.front().preventBinding)
    {
        evalStack.front().identifiers.emplace_back(std::move(identifier));
        evalStack.front().trGenericTypeCache = std::move(trGenericTypes);
    }
    return S_OK;
}

HRESULT QualifiedName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                      const EvalData &ed)
{
    return SimpleMemberAccessExpression(opcode, evalStack, output, ed);
}

HRESULT ThisExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack,
                       std::string & /*output*/, const EvalData & /*ed*/)
{
    EvalStackEntry &entry = evalStack.emplace_front();
    entry.identifiers.emplace_back("this");
    entry.editable = true;
    return S_OK;
}

} // namespace DNCDbg::EvalStackMachine
