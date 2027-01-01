// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the name handler tests (src/debugger/evaluation/stackmachine/handler_names.cpp).
//
// The name handlers take the values and the types of the generic type arguments of a generic name and the object
// value of a member binding from the evaluation stack through the stack machine helpers, and the identifier name
// handler restores the internal names of an identifier through the internal name replacement. The doubles below
// replace those helpers: they record the calls of the handlers in NamesStub (see handler_names_test_util.h) and return
// the values and the types stored there, so a test configures the value and the setter function of every stack entry
// and checks which helpers the handlers called, with which arguments and in which order.
//
// The stack machine helpers are doubled by the other test suites as well, so the name handlers and the doubles below
// are compiled with the stack machine namespace renamed for the name handler tests (see unit-tests/CMakeLists.txt),
// which lets the real handlers and these doubles be linked into the test executable together with the doubles of the
// other test suites. The real internal name replacement is covered by the literal handler tests and by the stack
// machine helper tests, which compile the helper of internal_helpers.cpp.

#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "unit-tests/debugger/evaluation/stackmachine/handler_names_test_util.h"
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace NamesTestUtil
{

NamesStub &GetStub()
{
    static NamesStub stub;
    return stub;
}

// Joins the identifiers with '.', which is the key that the tests use to configure the results of the stack machine
// helpers for an identifier list, and the key that the doubles below look the configured values and types of the
// stack entries up with.
std::string JoinIdentifiers(const std::vector<std::string> &identifiers)
{
    std::string key;
    for (const std::string &identifier : identifiers)
    {
        if (!key.empty())
        {
            key.push_back('.');
        }
        key += identifier;
    }

    return key;
}

} // namespace NamesTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the stack machine helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using NamesTestUtil::GetStub;
using NamesTestUtil::JoinIdentifiers;
using NamesTestUtil::NamesStub;

// Records the request and reports the value of the front stack entry. The value is looked up by the identifiers of
// the entry, joined with '.', and an entry that holds no identifier reports its own value (for example the value of
// a literal or of a predefined type). A request without a configured value fails, the same way as the resolver fails
// a name that the debuggee does not declare, and a failed request writes the configured message into the output.
HRESULT GetFrontStackEntryValue(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                                ICorDebugValue **ppResultValue, std::unique_ptr<Walkers::SetterData> *pResultSetterData,
                                std::string &output)
{
    NamesStub &stub = GetStub();
    const EvalStackEntry &entry = evalStack.front();
    const std::string identifier = JoinIdentifiers(entry.identifiers);

    NamesStub::FrontValueRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    request.receivesSetterData = pResultSetterData != nullptr;
    stub.frontValueRequests.push_back(std::move(request));

    if (ppResultValue != nullptr)
    {
        *ppResultValue = nullptr;
    }

    const auto findIt = stub.frontValues.find(identifier);
    if (findIt == stub.frontValues.cend())
    {
        // The entry of a literal or of a type holds its value, so the value is reported without any identifier lookup.
        if (entry.trValue != nullptr)
        {
            if (ppResultValue != nullptr)
            {
                entry.trValue->AddRef();
                *ppResultValue = entry.trValue.GetPtr();
            }

            return S_OK;
        }

        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return E_FAIL;
    }

    const NamesStub::FrontValue &frontValue = findIt->second;
    if (FAILED(frontValue.hr))
    {
        if (!stub.frontValueMessage.empty())
        {
            output = stub.frontValueMessage;
        }

        return frontValue.hr;
    }

    if (pResultSetterData != nullptr && frontValue.pSetterFunction != nullptr)
    {
        *pResultSetterData =
            std::make_unique<Walkers::SetterData>(frontValue.pValue, nullptr, frontValue.pSetterFunction);
    }

    if (ppResultValue != nullptr && frontValue.pValue != nullptr)
    {
        frontValue.pValue->AddRef();
        *ppResultValue = frontValue.pValue;
    }

    return S_OK;
}

// Records the request and reports the type of the front stack entry. The type is looked up by the identifiers of the
// entry, joined with '.'. A request without a configured type fails, the same way as the resolver fails to resolve a
// name that the debuggee does not declare, and a failed request writes the configured message into the output.
HRESULT GetFrontStackEntryType(std::list<EvalStackEntry> &evalStack, const EvalData & /*ed*/,
                               ICorDebugType **ppResultType, std::string &output)
{
    NamesStub &stub = GetStub();
    const std::string identifier = JoinIdentifiers(evalStack.front().identifiers);

    NamesStub::FrontTypeRequest request;
    request.identifier = identifier;
    request.stackSize = evalStack.size();
    stub.frontTypeRequests.push_back(std::move(request));

    if (ppResultType == nullptr)
    {
        return E_INVALIDARG;
    }

    *ppResultType = nullptr;

    const auto findIt = stub.frontTypes.find(identifier);
    if (findIt == stub.frontTypes.cend())
    {
        if (!stub.frontTypeMessage.empty())
        {
            output = stub.frontTypeMessage;
        }

        return E_FAIL;
    }

    const NamesStub::FrontType &frontType = findIt->second;
    if (FAILED(frontType.hr))
    {
        if (!stub.frontTypeMessage.empty())
        {
            output = stub.frontTypeMessage;
        }

        return frontType.hr;
    }

    if (frontType.pType != nullptr)
    {
        frontType.pType->AddRef();
        *ppResultType = frontType.pType;
    }

    return S_OK;
}

// Records the request and keeps the text of the identifier unchanged, since the double restores nothing. The real
// restoration is covered by the literal handler tests, which compile the real helper.
// NOLINTNEXTLINE(misc-const-correctness) - preserve the method signature
void ReplaceInternalNames(std::string &expression, bool restore)
{
    NamesStub &stub = GetStub();

    NamesStub::InternalNameReplacementRequest request;
    request.text = expression;
    request.restore = restore;
    stub.replaceInternalNamesRequests.push_back(std::move(request));
}

} // namespace DNCDbg::EvalStackMachine
