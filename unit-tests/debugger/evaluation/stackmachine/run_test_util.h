// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_RUN_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_RUN_TEST_UTIL_H

// The stub state of the stack machine run tests (src/debugger/evaluation/stackmachine/run.cpp).
//
// The stack machine evaluates an expression by generating the stack program of the expression and executing the
// opcodes of the program one by one: the handler of the syntax kind of an opcode consumes the operands of the
// evaluation stack and pushes the result back. The run generates the program with the expression parser, replaces the
// internal names of the expression before the syntax analysis, dispatches every opcode to the handler of its syntax
// kind until the last opcode or the first failure, and maps the failures of the evaluation to the user-visible
// messages.
//
// The expression parser and the handlers of the stack machine are replaced by the doubles of run_test_stub.cpp: they
// record the calls of the run in RunStub and return the results stored there, so a test configures the program that
// the parser reports, the results of the handlers, the stack entries that the handlers push and the messages that the
// handlers write, and checks which handlers the run called, with which opcodes, arguments and output, and in which
// order. The internal name replacement is the real one: the double of the internal name replacement calls the helper
// of internal_helpers.cpp.
//
// The run and the doubles of its tests are compiled with the expression parser and the stack machine renamed (see
// unit-tests/CMakeLists.txt), which lets the real run and these doubles be linked into the test executable together
// with the real expression parser and the real handlers of the other test suites.

#include "debugger/evaluation/stackmachine/internal_helpers.h"
#include "expressionparser/parser.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace RunTestUtil
{

using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::Parser::Opcode;
using DNCDbg::Parser::SyntaxKind;

// The handler of the stack machine that the dispatch of an opcode reached.
enum class Handler : uint8_t
{
    IdentifierName,
    GenericName,
    InvocationExpression,
    ObjectCreationExpression,
    ElementAccessExpression,
    ElementBindingExpression,
    NumericLiteralExpression,
    StringLiteralExpression,
    CharacterLiteralExpression,
    PredefinedType,
    QualifiedName,
    MemberBindingExpression,
    SimpleMemberAccessExpression,
    BinaryOperator,
    UnaryOperator,
    TrueLiteralExpression,
    FalseLiteralExpression,
    NullLiteralExpression,
    SizeOfExpression,
    CoalesceExpression,
    ThisExpression
};

// The state of the test doubles of the stack machine run tests. The doubles of the expression parser and of the
// handlers record the calls of the run here and return the results stored here, so a test configures the results it
// needs and checks which handlers the run called, with which opcodes, arguments and output, and in which order.
struct RunStub
{
    // A call of a stack machine handler: the handler that the run dispatched the opcode to, the opcode, the evaluation
    // data of the run, the number of the stack entries and the output of the evaluation before the call.
    struct HandlerCall
    {
        Handler handler{Handler::IdentifierName};
        SyntaxKind kind{SyntaxKind::Size};
        std::string opcodeText;
        uint32_t opcodeCount{0};
        EvalData ed;
        size_t stackSize{0};
        std::string outputBefore;
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The program that the expression parser reports, in execution order. An empty program leaves the run with no
    // handler to call, so the run succeeds and leaves the output unchanged.
    std::vector<Opcode> program;

    // The result that the expression parser reports and the message that it writes into the output of the evaluation
    // when the result fails. A successful parse leaves the output unchanged.
    HRESULT parseResult{S_OK};
    std::string parseMessage;

    // The results that the handlers report, in call order; a call without a configured result succeeds.
    std::vector<HRESULT> handlerResults;

    // The messages that the handlers write into the output of the evaluation, in call order; a call without a
    // configured message, or with an empty one, leaves the output unchanged.
    std::vector<std::string> handlerMessages;

    // The number of the stack entries that every handler call pushes onto the front of the evaluation stack.
    size_t stackEntriesPerCall{0};

    // -------------------------------------------------------------------------
    // Calls recorded by the doubles
    // -------------------------------------------------------------------------

    // The expressions that the run passed to the expression parser, in call order.
    std::vector<std::string> parseRequests;

    // The calls of the handlers, in call order.
    std::vector<HandlerCall> handlerCalls;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the run calls the expression
// parser and the handlers through their free functions.
RunStub &GetStub();

} // namespace RunTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_STACKMACHINE_RUN_TEST_UTIL_H
