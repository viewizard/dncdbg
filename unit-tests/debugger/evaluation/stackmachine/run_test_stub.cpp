// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the stack machine run tests (src/debugger/evaluation/stackmachine/run.cpp).
//
// The run replaces the internal names of an expression before the syntax analysis, generates the stack program of the
// expression with the expression parser and executes the opcodes of the program, dispatching every opcode to the
// handler of its syntax kind until the last opcode or the first failure. The doubles below replace the parser and the
// handlers: they record the calls of the run in RunStub (see run_test_util.h) and return the results stored there, so
// a test configures the program that the parser reports, the results of the handlers, the stack entries that the
// handlers push and the messages that the handlers write, and checks which handlers the run called, with which
// opcodes, arguments and output, and in which order.
//
// The other test suites link the real expression parser and the real handlers, so the run and the doubles below are
// compiled with the expression parser and the stack machine renamed for the stack machine run tests (see
// unit-tests/CMakeLists.txt), which lets the real run and these doubles be linked into the test executable together
// with the real expression parser and the real handlers of the other test suites. The internal name replacement is the
// real one: the double below forwards to the real helper, which internal_helpers.cpp provides under the namespace of
// the stack machine helper tests.

#include "debugger/evaluation/stackmachine/handler_elementaccess.h"
#include "debugger/evaluation/stackmachine/handler_invocation.h"
#include "debugger/evaluation/stackmachine/handler_literals.h"
#include "debugger/evaluation/stackmachine/handler_names.h"
#include "debugger/evaluation/stackmachine/handler_operators.h"
#include "unit-tests/debugger/evaluation/stackmachine/run_test_util.h"
#include <cstddef>
#include <list>
#include <string>
#include <string_view>
#include <utility>

namespace RunTestUtil
{

RunStub &GetStub()
{
    static RunStub stub;
    return stub;
}

} // namespace RunTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the expression parser
// -----------------------------------------------------------------------------

namespace DNCDbg::Parser
{

using RunTestUtil::GetStub;
using RunTestUtil::RunStub;

// Records the request and fills the collection of the caller with the configured program, the same way as the real
// parser appends the opcodes of an expression to the collection that it is given. A failed parse reports the
// configured result and writes the configured message into the output, the same way as the real parser reports the
// reason why it cannot parse an expression.
HRESULT GenerateProgram(std::string_view expression, std::list<Opcode> &stackProgram, std::string &output)
{
    RunStub &stub = GetStub();
    stub.parseRequests.emplace_back(expression);

    if (FAILED(stub.parseResult))
    {
        output = stub.parseMessage;
        return stub.parseResult;
    }

    for (const Opcode &opcode : stub.program)
    {
        stackProgram.push_back(opcode);
    }

    return S_OK;
}

} // namespace DNCDbg::Parser

// -----------------------------------------------------------------------------
// Test doubles of the stack machine handlers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalStackMachine
{

using RunTestUtil::GetStub;
using RunTestUtil::Handler;
using RunTestUtil::RunStub;

namespace
{

// Records the call of a handler, writes the configured message into the output, pushes the configured stack entries
// onto the front of the evaluation stack and reports the configured result. A call without a configured result
// succeeds, and a call without a configured message leaves the output unchanged. The entries are pushed the same way
// as the handlers push the operands and the results of an expression, so the entry of every call holds the text of
// its opcode.
HRESULT RecordHandlerCall(Handler handler, const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                          std::string &output, const EvalData &ed)
{
    RunStub &stub = GetStub();

    RunStub::HandlerCall call;
    call.handler = handler;
    call.kind = opcode.kind;
    call.opcodeText = opcode.str;
    call.opcodeCount = opcode.count;
    call.ed = ed;
    call.stackSize = evalStack.size();
    call.outputBefore = output;
    const size_t callIndex = stub.handlerCalls.size();
    stub.handlerCalls.push_back(std::move(call));

    if (callIndex < stub.handlerMessages.size() && !stub.handlerMessages.at(callIndex).empty())
    {
        output = stub.handlerMessages.at(callIndex);
    }

    for (size_t i = 0; i < stub.stackEntriesPerCall; ++i)
    {
        EvalStackEntry &entry = evalStack.emplace_front();
        entry.identifiers.emplace_back(opcode.str);
    }

    return callIndex < stub.handlerResults.size() ? stub.handlerResults.at(callIndex) : S_OK;
}

} // unnamed namespace

// Every handler of the stack machine records its call through RecordHandlerCall(), so the doubles differ only in the
// handler that they report.

HRESULT IdentifierName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                       const EvalData &ed)
{
    return RecordHandlerCall(Handler::IdentifierName, opcode, evalStack, output, ed);
}

HRESULT GenericName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                    const EvalData &ed)
{
    return RecordHandlerCall(Handler::GenericName, opcode, evalStack, output, ed);
}

HRESULT InvocationExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                             const EvalData &ed)
{
    return RecordHandlerCall(Handler::InvocationExpression, opcode, evalStack, output, ed);
}

HRESULT ObjectCreationExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                 std::string &output, const EvalData &ed)
{
    return RecordHandlerCall(Handler::ObjectCreationExpression, opcode, evalStack, output, ed);
}

HRESULT ElementAccessExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                                const EvalData &ed)
{
    return RecordHandlerCall(Handler::ElementAccessExpression, opcode, evalStack, output, ed);
}

HRESULT ElementBindingExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                 std::string &output, const EvalData &ed)
{
    return RecordHandlerCall(Handler::ElementBindingExpression, opcode, evalStack, output, ed);
}

HRESULT NumericLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                 std::string &output, const EvalData &ed)
{
    return RecordHandlerCall(Handler::NumericLiteralExpression, opcode, evalStack, output, ed);
}

HRESULT StringLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                                const EvalData &ed)
{
    return RecordHandlerCall(Handler::StringLiteralExpression, opcode, evalStack, output, ed);
}

HRESULT CharacterLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                   std::string &output, const EvalData &ed)
{
    return RecordHandlerCall(Handler::CharacterLiteralExpression, opcode, evalStack, output, ed);
}

HRESULT PredefinedType(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                       const EvalData &ed)
{
    return RecordHandlerCall(Handler::PredefinedType, opcode, evalStack, output, ed);
}

HRESULT QualifiedName(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                      const EvalData &ed)
{
    return RecordHandlerCall(Handler::QualifiedName, opcode, evalStack, output, ed);
}

HRESULT MemberBindingExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                                const EvalData &ed)
{
    return RecordHandlerCall(Handler::MemberBindingExpression, opcode, evalStack, output, ed);
}

HRESULT SimpleMemberAccessExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                     std::string &output, const EvalData &ed)
{
    return RecordHandlerCall(Handler::SimpleMemberAccessExpression, opcode, evalStack, output, ed);
}

HRESULT BinaryOperator(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                       const EvalData &ed)
{
    return RecordHandlerCall(Handler::BinaryOperator, opcode, evalStack, output, ed);
}

HRESULT UnaryOperator(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                      const EvalData &ed)
{
    return RecordHandlerCall(Handler::UnaryOperator, opcode, evalStack, output, ed);
}

HRESULT TrueLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                              const EvalData &ed)
{
    return RecordHandlerCall(Handler::TrueLiteralExpression, opcode, evalStack, output, ed);
}

HRESULT FalseLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                               const EvalData &ed)
{
    return RecordHandlerCall(Handler::FalseLiteralExpression, opcode, evalStack, output, ed);
}

HRESULT NullLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                              const EvalData &ed)
{
    return RecordHandlerCall(Handler::NullLiteralExpression, opcode, evalStack, output, ed);
}

HRESULT SizeOfExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                         const EvalData &ed)
{
    return RecordHandlerCall(Handler::SizeOfExpression, opcode, evalStack, output, ed);
}

HRESULT CoalesceExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                           const EvalData &ed)
{
    return RecordHandlerCall(Handler::CoalesceExpression, opcode, evalStack, output, ed);
}

HRESULT ThisExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                       const EvalData &ed)
{
    return RecordHandlerCall(Handler::ThisExpression, opcode, evalStack, output, ed);
}

} // namespace DNCDbg::EvalStackMachine

// -----------------------------------------------------------------------------
// Test doubles of the stack machine helpers
// -----------------------------------------------------------------------------

// The real internal name replacement, which internal_helpers.cpp compiles under the stack machine namespace of the
// stack machine helper tests (see unit-tests/CMakeLists.txt). The declaration is repeated here, since the header of the
// helpers is included under the stack machine namespace of these tests.
namespace DNCDbg::EvalStackMachineInternalHelpersTest
{

void ReplaceInternalNames(std::string &expression, bool restore);

} // namespace DNCDbg::EvalStackMachineInternalHelpersTest

namespace DNCDbg::EvalStackMachine
{

// Forwards the replacement of the internal names of an expression to the real helper, which changes the text of the
// expression in place, the same way as the run calls that helper before the syntax analysis.
void ReplaceInternalNames(std::string &expression, bool restore)
{
    DNCDbg::EvalStackMachineInternalHelpersTest::ReplaceInternalNames(expression, restore);
}

} // namespace DNCDbg::EvalStackMachine
