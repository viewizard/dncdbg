// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The stack machine run (src/debugger/evaluation/stackmachine/run.cpp): the generation of the stack program of an
// expression, the dispatch of the opcodes of the program to the handlers of their syntax kinds and the mapping of the
// failures of the evaluation to the user-visible messages.
//
// The stack machine evaluates an expression by generating the stack program of the expression and executing the
// opcodes of the program one by one: the handler of the syntax kind of an opcode consumes the operands of the
// evaluation stack and pushes the result back. The run replaces the internal names of the expression before the
// syntax analysis, dispatches every opcode to the handler of its syntax kind until the last opcode or the first
// failure, releases the executed opcode right away, rejects an opcode whose syntax kind the stack machine does not
// support, and maps the failures that the evaluation of a function reports to the user-visible messages.
//
// The expression parser and the handlers are replaced by the doubles of run_test_stub.cpp (see run_test_util.h), and
// the thread and the value of the debuggee are served by the doubles of unit-tests/metadata/helpers_test_util.h. The
// internal name replacement is the real one, which internal_helpers.cpp provides. The tests check which handlers the
// run called, with which opcodes, arguments and output, and in which order, what the run reported and what it left on
// the evaluation stack and in the output.
//
// The tests cover the dispatch of every syntax kind that the stack machine supports, the rejection of every syntax
// kind that it does not support, the order of the execution, the evaluation stack and the output that the handlers
// share, the stop at the first failure, the messages of the failures of the evaluation, the failures of the expression
// parser and the replacement of the internal names before the syntax analysis.

#include "debugger/evaluation/stackmachine/run.h"
#include "unit-tests/debugger/evaluation/stackmachine/run_test_util.h"
#include "unit-tests/metadata/helpers_test_util.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <list>
#include <string>
#include <string_view>

namespace
{

namespace EvalStackMachine = DNCDbg::EvalStackMachine;

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameLevel;
using DNCDbg::EvalStackMachine::EvalData;
using DNCDbg::EvalStackMachine::EvalStackEntry;
using DNCDbg::Parser::Opcode;
using DNCDbg::Parser::SyntaxKind;

using MetadataTestUtil::FakeThread;
using MetadataTestUtil::FakeValue;

using RunTestUtil::GetStub;
using RunTestUtil::Handler;
using RunTestUtil::RunStub;

// The user-visible messages of the evaluation, which the run reports for the failures of the program.
constexpr std::string_view invalidSyntaxMessage = "Invalid syntax kind.";
constexpr std::string_view sideEffectsMessage = "This expression causes side effects and will not be evaluated.";
constexpr std::string_view timeoutMessage = "Evaluation timed out.";
constexpr std::string_view canceledMessage = "Evaluation canceled by user.";
constexpr std::string_view allThreadsMessage = "The function evaluation requires all threads to run.";
constexpr std::string_view inconsistentStateMessage =
    "Evaluation timed out, but function evaluation can't be completed or aborted. Debuggee has inconsistent state now.";
constexpr std::string_view threadStateMessage = "Thread is in an invalid state for this operation.";
constexpr std::string_view disabledMessage = "Implicit function evaluation is turned off by the user.";

// The expression of the tests, the text and the count of the opcodes that the expression parser double reports, the
// messages that a handler and the parser write into the output, and the output that an evaluation without a message
// keeps.
constexpr std::string_view expressionText = "a + b";
constexpr std::string_view opcodeText = "operand";
constexpr uint32_t opcodeCount = 7U;
constexpr std::string_view handlerMessage = "handler message";
constexpr std::string_view parseMessage = "Expression has malformed or incomplete syntax.";
constexpr std::string_view initialOutput = "sentinel";

// The internal names of the expression that the run replaces before the syntax analysis and the temporary
// replacements that the parser sees instead of them.
constexpr std::string_view internalNamesExpression = "$pid + $tid";
constexpr std::string_view internalNamesReplacedExpression =
    "__INTERNAL_DNCDBG_PID_VARIABLE + __INTERNAL_DNCDBG_TID_VARIABLE";

// The expression that reaches the parser unchanged although it holds a `$`, which is not an internal name.
constexpr std::string_view otherMarkerExpression = "a$b";

// The identifier of the evaluation stack entry that a test pushes before the run, so that the test checks that the run
// keeps the entries of the caller.
constexpr std::string_view callerEntryIdentifier = "caller";

// A syntax kind and the handler that the run dispatches the opcode of the kind to.
struct KindCase
{
    SyntaxKind kind;
    Handler handler;
};

// Every syntax kind that the stack machine supports, in the order of the dispatch table of the run.
constexpr std::array supportedKindCases{
    KindCase{SyntaxKind::IdentifierName, Handler::IdentifierName},
    KindCase{SyntaxKind::GenericName, Handler::GenericName},
    KindCase{SyntaxKind::InvocationExpression, Handler::InvocationExpression},
    KindCase{SyntaxKind::ObjectCreationExpression, Handler::ObjectCreationExpression},
    KindCase{SyntaxKind::ElementAccessExpression, Handler::ElementAccessExpression},
    KindCase{SyntaxKind::ElementBindingExpression, Handler::ElementBindingExpression},
    KindCase{SyntaxKind::NumericLiteralExpression, Handler::NumericLiteralExpression},
    KindCase{SyntaxKind::StringLiteralExpression, Handler::StringLiteralExpression},
    KindCase{SyntaxKind::CharacterLiteralExpression, Handler::CharacterLiteralExpression},
    KindCase{SyntaxKind::PredefinedType, Handler::PredefinedType},
    KindCase{SyntaxKind::QualifiedName, Handler::QualifiedName},
    KindCase{SyntaxKind::MemberBindingExpression, Handler::MemberBindingExpression},
    KindCase{SyntaxKind::SimpleMemberAccessExpression, Handler::SimpleMemberAccessExpression},
    KindCase{SyntaxKind::AddExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::MultiplyExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::SubtractExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::DivideExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::ModuloExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::LeftShiftExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::RightShiftExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::UnsignedRightShiftExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::BitwiseAndExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::BitwiseOrExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::ExclusiveOrExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::LogicalAndExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::LogicalOrExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::EqualsExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::NotEqualsExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::GreaterThanExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::LessThanExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::GreaterThanOrEqualExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::LessThanOrEqualExpression, Handler::BinaryOperator},
    KindCase{SyntaxKind::UnaryPlusExpression, Handler::UnaryOperator},
    KindCase{SyntaxKind::UnaryMinusExpression, Handler::UnaryOperator},
    KindCase{SyntaxKind::LogicalNotExpression, Handler::UnaryOperator},
    KindCase{SyntaxKind::BitwiseNotExpression, Handler::UnaryOperator},
    KindCase{SyntaxKind::TrueLiteralExpression, Handler::TrueLiteralExpression},
    KindCase{SyntaxKind::FalseLiteralExpression, Handler::FalseLiteralExpression},
    KindCase{SyntaxKind::NullLiteralExpression, Handler::NullLiteralExpression},
    KindCase{SyntaxKind::SizeOfExpression, Handler::SizeOfExpression},
    KindCase{SyntaxKind::CoalesceExpression, Handler::CoalesceExpression},
    KindCase{SyntaxKind::ThisExpression, Handler::ThisExpression}};

// Every syntax kind that the stack machine does not support: the syntax kinds that the expression parser does not
// generate an opcode for yet, and the `Size` value that closes the enumeration of the syntax kinds.
constexpr std::array unsupportedKindCases{SyntaxKind::AliasQualifiedName,
                                          SyntaxKind::ConditionalExpression,
                                          SyntaxKind::PointerMemberAccessExpression,
                                          SyntaxKind::CastExpression,
                                          SyntaxKind::AsExpression,
                                          SyntaxKind::IsExpression,
                                          SyntaxKind::PreIncrementExpression,
                                          SyntaxKind::PostIncrementExpression,
                                          SyntaxKind::PreDecrementExpression,
                                          SyntaxKind::PostDecrementExpression,
                                          SyntaxKind::TypeOfExpression,
                                          SyntaxKind::Size};

// A failure of the evaluation and the message that the run reports for it.
struct FailureCase
{
    HRESULT status;
    std::string_view message;
};

// The failures that the run maps to a user-visible message of the evaluation.
constexpr std::array mappedFailureCases{FailureCase{CORDBG_E_ILLEGAL_IN_PROLOG, sideEffectsMessage},
                                        FailureCase{CORDBG_E_ILLEGAL_IN_NATIVE_CODE, sideEffectsMessage},
                                        FailureCase{CORDBG_E_ILLEGAL_IN_STACK_OVERFLOW, sideEffectsMessage},
                                        FailureCase{CORDBG_E_ILLEGAL_IN_OPTIMIZED_CODE, sideEffectsMessage},
                                        FailureCase{CORDBG_E_ILLEGAL_AT_GC_UNSAFE_POINT, sideEffectsMessage},
                                        FailureCase{COR_E_TIMEOUT, timeoutMessage},
                                        FailureCase{COR_E_OPERATIONCANCELED, canceledMessage},
                                        FailureCase{CORDBG_E_CANT_CALL_ON_THIS_THREAD, allThreadsMessage},
                                        FailureCase{E_UNEXPECTED, inconsistentStateMessage},
                                        FailureCase{COR_E_THREADSTATE, threadStateMessage},
                                        FailureCase{CORDBG_E_DEBUGGING_DISABLED, disabledMessage}};

// The failures that the run reports as is, keeping the message that the handler wrote into the output.
constexpr std::array unmappedFailureCases{
    FailureCase{E_FAIL, handlerMessage}, FailureCase{E_INVALIDARG, handlerMessage},
    FailureCase{E_NOTIMPL, handlerMessage}, FailureCase{E_OUTOFMEMORY, handlerMessage},
    FailureCase{E_ABORT, handlerMessage}};

// The failures of the expression parser and the message that the parser writes into the output for them.
constexpr std::array parseFailureCases{FailureCase{E_INVALIDARG, parseMessage},
                                       FailureCase{E_NOTIMPL, "'as' expression not implemented."},
                                       FailureCase{E_FAIL, "Failed to parse expression."}};

// The results of two handlers, neither of which is a failure, and the result that the run reports for them: the
// result of the last handler.
struct NonFailingResultCase
{
    HRESULT firstResult;
    HRESULT lastResult;
};

constexpr std::array nonFailingResultCases{NonFailingResultCase{S_FALSE, S_OK}, NonFailingResultCase{S_OK, S_FALSE}};

// The fixture of the stack machine run tests. The fixture wires the thread and the value of the debuggee and the
// evaluation data into the run, keeps the evaluation stack and the output of the evaluation, and checks the calls of
// the handlers.
class StackMachineRunTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = RunStub{};
        m_ed.pThread = &m_thread;
        m_ed.frameLevel = FrameLevel(1);
        m_ed.specifier = FormatSpecifier::HexadecimalInteger;
        m_ed.pForcedThisValue = &m_forcedThisValue;
    }

    void TearDown() override
    {
        GetStub() = RunStub{};
    }

    // Runs the expression with the evaluation data, the evaluation stack and the output of the fixture.
    [[nodiscard]] HRESULT RunExpression(const std::string &expression)
    {
        return EvalStackMachine::Run(m_ed, expression, m_evalStack, m_output);
    }

    // Restarts the state of the doubles, the evaluation stack and the output between the cases of a test.
    void ResetEvaluation()
    {
        GetStub() = RunStub{};
        m_evalStack.clear();
        m_output.clear();
    }

    // Checks that the run dispatched the opcode to the given handler, which saw the evaluation data of the fixture,
    // the given number of the stack entries and the given output of the evaluation before the call.
    void ExpectHandlerCall(const RunStub::HandlerCall &call, Handler handler, const Opcode &opcode, size_t stackSize,
                           std::string_view outputBefore) const
    {
        EXPECT_EQ(call.handler, handler);
        EXPECT_EQ(call.kind, opcode.kind);
        EXPECT_EQ(call.opcodeText, opcode.str);
        EXPECT_EQ(call.opcodeCount, opcode.count);
        EXPECT_EQ(call.ed.pThread, m_ed.pThread);
        EXPECT_EQ(call.ed.frameLevel, m_ed.frameLevel);
        EXPECT_EQ(call.ed.specifier, m_ed.specifier);
        EXPECT_EQ(call.ed.pForcedThisValue, m_ed.pForcedThisValue);
        EXPECT_EQ(call.stackSize, stackSize);
        EXPECT_EQ(call.outputBefore, outputBefore);
    }

  public:

    // The thread and the value of the debuggee, the evaluation data of the run, the evaluation stack and the output of
    // the evaluation.
    FakeThread m_thread;
    FakeValue m_forcedThisValue;
    EvalData m_ed;
    std::list<EvalStackEntry> m_evalStack;
    std::string m_output;
};

// -----------------------------------------------------------------------------
// The program of an expression
// -----------------------------------------------------------------------------

// The run passes the expression to the expression parser and dispatches every opcode of its program to the handler of
// the syntax kind of the opcode, in program order, with the evaluation data, the evaluation stack and the output of
// the caller. The run reports the success of the handler of the last opcode and leaves the evaluation data of the
// caller as the caller passed it.
TEST_F(StackMachineRunTest, ExecutesEveryOpcodeOfTheProgram)
{
    const std::string expression(expressionText);
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42", opcodeCount);
    const Opcode add(SyntaxKind::AddExpression, "a + 42");
    GetStub().program = {identifier, number, add};

    ASSERT_EQ(RunExpression(expression), S_OK);
    EXPECT_TRUE(m_output.empty());
    EXPECT_TRUE(m_evalStack.empty());
    EXPECT_EQ(m_ed.pThread, &m_thread);
    EXPECT_EQ(m_ed.frameLevel, FrameLevel(1));
    EXPECT_EQ(m_ed.specifier, FormatSpecifier::HexadecimalInteger);
    EXPECT_EQ(m_ed.pForcedThisValue, &m_forcedThisValue);

    const RunStub &stub = GetStub();
    ASSERT_EQ(stub.parseRequests.size(), 1U);
    EXPECT_EQ(stub.parseRequests.at(0), expression);
    ASSERT_EQ(stub.handlerCalls.size(), 3U);
    ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
    ExpectHandlerCall(stub.handlerCalls.at(1), Handler::NumericLiteralExpression, number, 0U, "");
    ExpectHandlerCall(stub.handlerCalls.at(2), Handler::BinaryOperator, add, 0U, "");
}

// An expression whose program holds no opcodes succeeds without a call of a handler and leaves the output as it was.
TEST_F(StackMachineRunTest, DoesNotExecuteAnEmptyProgram)
{
    m_output = initialOutput;
    const std::string expression(expressionText);

    ASSERT_EQ(RunExpression(expression), S_OK);
    EXPECT_EQ(m_output, initialOutput);
    EXPECT_TRUE(m_evalStack.empty());

    const RunStub &stub = GetStub();
    ASSERT_EQ(stub.parseRequests.size(), 1U);
    EXPECT_EQ(stub.parseRequests.at(0), expression);
    EXPECT_TRUE(stub.handlerCalls.empty());
}

// -----------------------------------------------------------------------------
// The dispatch of the opcodes
// -----------------------------------------------------------------------------

// Every syntax kind that the stack machine supports is dispatched to the handler of that syntax kind, which receives
// the opcode of the syntax kind with its text and count.
TEST_F(StackMachineRunTest, DispatchesEverySupportedSyntaxKind)
{
    for (const KindCase &kindCase : supportedKindCases)
    {
        SCOPED_TRACE(static_cast<int>(kindCase.kind));
        ResetEvaluation();
        const Opcode opcode(kindCase.kind, std::string(opcodeText), opcodeCount);
        GetStub().program = {opcode};

        ASSERT_EQ(RunExpression(std::string(expressionText)), S_OK);
        const RunStub &stub = GetStub();
        ASSERT_EQ(stub.handlerCalls.size(), 1U);
        ExpectHandlerCall(stub.handlerCalls.at(0), kindCase.handler, opcode, 0U, "");
    }
}

// An opcode of a syntax kind that the stack machine does not support fails the run with an invalid argument, reports
// the message of the invalid syntax kind and reaches no handler.
TEST_F(StackMachineRunTest, RejectsEveryUnsupportedSyntaxKind)
{
    for (const SyntaxKind kind : unsupportedKindCases)
    {
        SCOPED_TRACE(static_cast<int>(kind));
        ResetEvaluation();
        GetStub().program = {Opcode(kind, std::string(opcodeText))};

        ASSERT_EQ(RunExpression(std::string(expressionText)), E_INVALIDARG);
        EXPECT_EQ(m_output, invalidSyntaxMessage);
        EXPECT_TRUE(GetStub().handlerCalls.empty());
    }
}

// A syntax kind beyond the enumeration, which the dispatch table cannot index, is rejected as an unsupported syntax
// kind as well, so the bounds check of the dispatch table keeps every such opcode away from the handlers.
TEST_F(StackMachineRunTest, RejectsSyntaxKindBeyondTheEnumeration)
{
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto kind = static_cast<SyntaxKind>(static_cast<uint8_t>(SyntaxKind::Size) + 1U);
    GetStub().program = {Opcode(kind, std::string(opcodeText))};

    ASSERT_EQ(RunExpression(std::string(expressionText)), E_INVALIDARG);
    EXPECT_EQ(m_output, invalidSyntaxMessage);
    EXPECT_TRUE(GetStub().handlerCalls.empty());
}

// The supported and the unsupported syntax kind cases together cover every syntax kind exactly once, so the dispatch
// tests cover every syntax kind that the run can be asked to execute, including the `Size` value that closes the
// enumeration.
TEST_F(StackMachineRunTest, CoversEverySyntaxKind)
{
    // The `Size` value closes the enumeration, so the array has one more entry than the valid syntax kinds to hold it.
    constexpr size_t kindCount = static_cast<size_t>(SyntaxKind::Size) + 1U;
    std::array<uint32_t, kindCount> coveredCounts{};

    for (const KindCase &kindCase : supportedKindCases)
    {
        ++coveredCounts.at(static_cast<size_t>(kindCase.kind));
    }

    for (const SyntaxKind kind : unsupportedKindCases)
    {
        ++coveredCounts.at(static_cast<size_t>(kind));
    }

    for (size_t index = 0; index < kindCount; ++index)
    {
        SCOPED_TRACE(index);
        EXPECT_EQ(coveredCounts.at(index), 1U);
    }
}

// The run stops at an opcode of an unsupported syntax kind: the handler of the next opcode is not called, and the
// message of the invalid syntax kind replaces the message that the handlers wrote before.
TEST_F(StackMachineRunTest, StopsAtUnsupportedSyntaxKind)
{
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode cast(SyntaxKind::CastExpression, "(int)a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42");
    RunStub &stub = GetStub();
    stub.program = {identifier, cast, number};
    stub.handlerMessages = {std::string(handlerMessage)};

    ASSERT_EQ(RunExpression("(int)a"), E_INVALIDARG);
    EXPECT_EQ(m_output, invalidSyntaxMessage);

    ASSERT_EQ(stub.handlerCalls.size(), 1U);
    ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
}

// -----------------------------------------------------------------------------
// The evaluation stack and the output
// -----------------------------------------------------------------------------

// The handlers push the entries of their opcodes onto the evaluation stack of the caller, which the run keeps between
// the calls: every handler receives the stack with the entries of the earlier handlers, and the entries of the
// caller stay in the stack.
TEST_F(StackMachineRunTest, KeepsTheEvaluationStackOfTheCaller)
{
    m_evalStack.emplace_back().identifiers.emplace_back(callerEntryIdentifier);

    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42");
    RunStub &stub = GetStub();
    stub.program = {identifier, number};
    stub.stackEntriesPerCall = 1U;

    ASSERT_EQ(RunExpression(std::string(expressionText)), S_OK);

    ASSERT_EQ(stub.handlerCalls.size(), 2U);
    ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 1U, "");
    ExpectHandlerCall(stub.handlerCalls.at(1), Handler::NumericLiteralExpression, number, 2U, "");

    ASSERT_EQ(m_evalStack.size(), 3U);
    EXPECT_EQ(m_evalStack.front().identifiers.at(0), number.str);
    EXPECT_EQ(m_evalStack.back().identifiers.at(0), callerEntryIdentifier);
}

// The run passes the output of the caller to every handler, so a handler sees the message that the earlier handlers
// wrote, and the run reports the output of the last handler.
TEST_F(StackMachineRunTest, SharesTheOutputWithTheHandlers)
{
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42");
    RunStub &stub = GetStub();
    stub.program = {identifier, number};
    stub.handlerMessages = {"first message", "second message"};

    ASSERT_EQ(RunExpression(std::string(expressionText)), S_OK);
    EXPECT_EQ(m_output, "second message");

    ASSERT_EQ(stub.handlerCalls.size(), 2U);
    ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
    ExpectHandlerCall(stub.handlerCalls.at(1), Handler::NumericLiteralExpression, number, 0U, "first message");
}

// -----------------------------------------------------------------------------
// The failures of the handlers
// -----------------------------------------------------------------------------

// The run stops at the first handler that reports a failure: the handler of the next opcode is not called, and the
// run keeps the output and the evaluation stack entries of the earlier handlers, since the run maps no message to the
// failure and the failing handler writes none.
TEST_F(StackMachineRunTest, StopsAtTheFirstFailure)
{
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42");
    const Opcode add(SyntaxKind::AddExpression, "a + 42");
    RunStub &stub = GetStub();
    stub.program = {identifier, number, add};
    stub.handlerResults = {S_OK, E_FAIL, S_OK};
    stub.handlerMessages = {std::string(handlerMessage), "", ""};
    stub.stackEntriesPerCall = 1U;

    ASSERT_EQ(RunExpression(std::string(expressionText)), E_FAIL);
    EXPECT_EQ(m_output, handlerMessage);

    ASSERT_EQ(stub.handlerCalls.size(), 2U);
    ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
    ExpectHandlerCall(stub.handlerCalls.at(1), Handler::NumericLiteralExpression, number, 1U, handlerMessage);

    ASSERT_EQ(m_evalStack.size(), 2U);
    EXPECT_EQ(m_evalStack.front().identifiers.at(0), number.str);
    EXPECT_EQ(m_evalStack.back().identifiers.at(0), identifier.str);
}

// A result of a handler that is not a failure does not stop the run: the run executes the remaining opcodes and
// reports the result of the last handler as it is.
TEST_F(StackMachineRunTest, ContinuesWhenHandlerReportsNonFailingResult)
{
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42");

    for (const NonFailingResultCase &resultCase : nonFailingResultCases)
    {
        SCOPED_TRACE(resultCase.lastResult);
        ResetEvaluation();
        RunStub &stub = GetStub();
        stub.program = {identifier, number};
        stub.handlerResults = {resultCase.firstResult, resultCase.lastResult};

        ASSERT_EQ(RunExpression(std::string(expressionText)), resultCase.lastResult);

        ASSERT_EQ(stub.handlerCalls.size(), 2U);
        ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
        ExpectHandlerCall(stub.handlerCalls.at(1), Handler::NumericLiteralExpression, number, 0U, "");
    }
}

// A failure that the evaluation reports for a call that the debuggee cannot make or complete is reported with its
// user-visible message, which replaces the message that the handler wrote into the output, and stops the run.
TEST_F(StackMachineRunTest, MapsFailureToUserMessage)
{
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    const Opcode number(SyntaxKind::NumericLiteralExpression, "42");

    for (const FailureCase &failureCase : mappedFailureCases)
    {
        SCOPED_TRACE(failureCase.status);
        ResetEvaluation();
        RunStub &stub = GetStub();
        stub.program = {identifier, number};
        stub.handlerResults = {failureCase.status, S_OK};
        stub.handlerMessages = {std::string(handlerMessage)};

        ASSERT_EQ(RunExpression(std::string(expressionText)), failureCase.status);
        EXPECT_EQ(m_output, failureCase.message);

        ASSERT_EQ(stub.handlerCalls.size(), 1U);
        ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
    }
}

// A failure without a user-visible message is reported as it is, keeping the message of the handler in the output.
TEST_F(StackMachineRunTest, KeepsHandlerMessageForUnmappedFailure)
{
    const Opcode identifier(SyntaxKind::IdentifierName, "a");

    for (const FailureCase &failureCase : unmappedFailureCases)
    {
        SCOPED_TRACE(failureCase.status);
        ResetEvaluation();
        RunStub &stub = GetStub();
        stub.program = {identifier};
        stub.handlerResults = {failureCase.status};
        stub.handlerMessages = {std::string(handlerMessage)};

        ASSERT_EQ(RunExpression(std::string(expressionText)), failureCase.status);
        EXPECT_EQ(m_output, failureCase.message);

        ASSERT_EQ(stub.handlerCalls.size(), 1U);
        ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
    }
}

// -----------------------------------------------------------------------------
// The failures of the expression parser
// -----------------------------------------------------------------------------

// A failure of the expression parser fails the run before any handler is called, and the message of the parser stays
// in the output, since the run maps no message to a failure of the parser.
TEST_F(StackMachineRunTest, ReportsParseFailure)
{
    for (const FailureCase &failureCase : parseFailureCases)
    {
        SCOPED_TRACE(failureCase.status);
        ResetEvaluation();
        RunStub &stub = GetStub();
        stub.parseResult = failureCase.status;
        stub.parseMessage = std::string(failureCase.message);
        stub.program = {Opcode(SyntaxKind::IdentifierName, "a")};

        ASSERT_EQ(RunExpression(std::string(expressionText)), failureCase.status);
        EXPECT_EQ(m_output, failureCase.message);
        EXPECT_TRUE(stub.handlerCalls.empty());
        ASSERT_EQ(stub.parseRequests.size(), 1U);
        EXPECT_EQ(stub.parseRequests.at(0), expressionText);
    }
}

// A failure of the expression parser is reported with the message of the parser even when the run maps that failure
// for the handlers, since the run returns the failure of the parser before it maps the failures of the evaluation.
TEST_F(StackMachineRunTest, DoesNotMapParseFailure)
{
    RunStub &stub = GetStub();
    stub.parseResult = E_UNEXPECTED;
    stub.parseMessage = std::string(parseMessage);
    stub.program = {Opcode(SyntaxKind::IdentifierName, "a")};

    ASSERT_EQ(RunExpression(std::string(expressionText)), E_UNEXPECTED);
    EXPECT_EQ(m_output, parseMessage);
    EXPECT_TRUE(stub.handlerCalls.empty());
}

// A failure of the expression parser for an expression with internal names is reported the same way, and the parser
// sees the text with the temporary replacements of the internal names, since the run replaces them before the syntax
// analysis even when the analysis fails.
TEST_F(StackMachineRunTest, ReportsParseFailureForInternalNames)
{
    RunStub &stub = GetStub();
    stub.parseResult = E_INVALIDARG;
    stub.parseMessage = std::string(parseMessage);
    stub.program = {Opcode(SyntaxKind::IdentifierName, "a")};

    ASSERT_EQ(RunExpression(std::string(internalNamesExpression)), E_INVALIDARG);
    EXPECT_EQ(m_output, parseMessage);
    EXPECT_TRUE(stub.handlerCalls.empty());
    ASSERT_EQ(stub.parseRequests.size(), 1U);
    EXPECT_EQ(stub.parseRequests.at(0), internalNamesReplacedExpression);
}

// -----------------------------------------------------------------------------
// The internal names of the expression
// -----------------------------------------------------------------------------

// The run replaces the internal names of the expression with their temporary replacements before the syntax analysis,
// since the syntax analysis cannot parse the `$` of an internal name, and leaves the expression of the caller
// unchanged.
TEST_F(StackMachineRunTest, ReplacesInternalNamesBeforeParsing)
{
    const std::string expression(internalNamesExpression);
    const Opcode identifier(SyntaxKind::IdentifierName, "a");
    GetStub().program = {identifier};

    ASSERT_EQ(RunExpression(expression), S_OK);
    EXPECT_EQ(expression, internalNamesExpression);

    const RunStub &stub = GetStub();
    ASSERT_EQ(stub.parseRequests.size(), 1U);
    EXPECT_EQ(stub.parseRequests.at(0), internalNamesReplacedExpression);
    ASSERT_EQ(stub.handlerCalls.size(), 1U);
    ExpectHandlerCall(stub.handlerCalls.at(0), Handler::IdentifierName, identifier, 0U, "");
}

// An expression without an internal name reaches the parser unchanged: the text without the marker of the internal
// names and the text with a `$` that is not an internal name pass as they are.
TEST_F(StackMachineRunTest, ParsesExpressionWithoutInternalNamesAsIs)
{
    constexpr std::array<std::string_view, 2> expressions{expressionText, otherMarkerExpression};

    for (const std::string_view caseExpression : expressions)
    {
        SCOPED_TRACE(std::string(caseExpression));
        ResetEvaluation();
        GetStub().program = {Opcode(SyntaxKind::IdentifierName, "a")};

        ASSERT_EQ(RunExpression(std::string(caseExpression)), S_OK);

        const RunStub &stub = GetStub();
        ASSERT_EQ(stub.parseRequests.size(), 1U);
        EXPECT_EQ(stub.parseRequests.at(0), caseExpression);
        ASSERT_EQ(stub.handlerCalls.size(), 1U);
    }
}

} // unnamed namespace
