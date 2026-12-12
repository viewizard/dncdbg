// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/run.h"
#include "debugger/evaluation/stackmachine/handler_elementaccess.h"
#include "debugger/evaluation/stackmachine/handler_invocation.h"
#include "debugger/evaluation/stackmachine/handler_literals.h"
#include "debugger/evaluation/stackmachine/handler_names.h"
#include "debugger/evaluation/stackmachine/handler_operators.h"
#include "expressionparser/parser.h"
#include "utils/hresult.h"
#include "utils/logger.h"
#include "utils/print.h"
#include <array>
#include <cstddef>
#include <string_view>

namespace dncdbg::EvalStackMachine
{

namespace
{

// The user-visible evaluation error messages.
constexpr std::string_view invalidSyntaxMessage = "Invalid syntax kind.";
constexpr std::string_view sideEffectsMessage = "This expression causes side effects and will not be evaluated.";
constexpr std::string_view timeoutMessage = "Evaluation timed out.";
constexpr std::string_view canceledMessage = "Evaluation canceled by user.";
constexpr std::string_view allThreadsMessage = "The function evaluation requires all threads to run.";
constexpr std::string_view inconsistentStateMessage =
    "Evaluation timed out, but function evaluation can't be completed or aborted. Debuggee has inconsistent state now.";
constexpr std::string_view threadStateMessage = "Thread is in an invalid state for this operation.";
constexpr std::string_view disabledMessage = "Implicit function evaluation is turned off by the user.";

// Generates the stack program for the expression.
HRESULT GenerateStackProgram(std::string_view expression, std::list<Parser::Opcode> &stackProgram, std::string &output)
{
    // Most expressions contain no internal names, so the copy and the replacement are skipped for them.
    if (expression.find(internalNameMarker) == std::string_view::npos)
    {
        return Parser::GenerateProgram(expression, stackProgram, output);
    }

    // Note, internal names start with "$" and must be replaced before the C# syntax analysis.
    // The original names will be restored after the C# syntax analysis in IdentifierName and StringLiteralExpression.
    // The opcodes keep their own copies of the strings, so the fixed expression is released on return.
    std::string fixedExpression(expression);
    ReplaceInternalNames(fixedExpression);
    return Parser::GenerateProgram(fixedExpression, stackProgram, output);
}

// Maps the evaluation error to the user-visible message.
void SetOutputByError(HRESULT status, std::string &output)
{
    switch (status)
    {
        case CORDBG_E_ILLEGAL_IN_PROLOG:
        case CORDBG_E_ILLEGAL_IN_NATIVE_CODE:
        case CORDBG_E_ILLEGAL_IN_STACK_OVERFLOW:
        case CORDBG_E_ILLEGAL_IN_OPTIMIZED_CODE:
        case CORDBG_E_ILLEGAL_AT_GC_UNSAFE_POINT:
            output.assign(sideEffectsMessage);
            LOGE(log << "Eval error: " << FormatHexErrorCode(status));
            break;
        case COR_E_TIMEOUT:
            output.assign(timeoutMessage);
            break;
        case COR_E_OPERATIONCANCELED:
            output.assign(canceledMessage);
            break;
        case CORDBG_E_CANT_CALL_ON_THIS_THREAD:
            output.assign(allThreadsMessage);
            break;
        case E_UNEXPECTED:
            output.assign(inconsistentStateMessage);
            break;
        case COR_E_THREADSTATE:
            output.assign(threadStateMessage);
            break;
        case CORDBG_E_DEBUGGING_DISABLED:
            output.assign(disabledMessage);
            break;
        default:
            break;
    }
}

// The signature shared by all stack machine commands.
using CommandHandler = HRESULT (*)(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                   std::string &output, const EvalData &ed);

// The commands are indexed by the `Parser::SyntaxKind` value, which is contiguous and starts from zero. Keeping the
// table compile-time constant turns the dispatch into a single load, without hashing, heap allocations or the
// dynamic initialization of a lookup container.
constexpr std::size_t commandImplementationCount = static_cast<std::size_t>(Parser::SyntaxKind::ThisExpression) + 1;

constexpr std::size_t GetCommandIndex(Parser::SyntaxKind kind) noexcept
{
    return static_cast<std::size_t>(kind);
}

struct CommandEntry
{
    Parser::SyntaxKind kind;
    CommandHandler handler;
};

constexpr std::array commandEntries{
    CommandEntry{Parser::SyntaxKind::IdentifierName, IdentifierName},
    CommandEntry{Parser::SyntaxKind::GenericName, GenericName},
    CommandEntry{Parser::SyntaxKind::InvocationExpression, InvocationExpression},
    CommandEntry{Parser::SyntaxKind::ObjectCreationExpression, ObjectCreationExpression},
    CommandEntry{Parser::SyntaxKind::ElementAccessExpression, ElementAccessExpression},
    CommandEntry{Parser::SyntaxKind::ElementBindingExpression, ElementBindingExpression},
    CommandEntry{Parser::SyntaxKind::NumericLiteralExpression, NumericLiteralExpression},
    CommandEntry{Parser::SyntaxKind::StringLiteralExpression, StringLiteralExpression},
    CommandEntry{Parser::SyntaxKind::CharacterLiteralExpression, CharacterLiteralExpression},
    CommandEntry{Parser::SyntaxKind::PredefinedType, PredefinedType},
    CommandEntry{Parser::SyntaxKind::QualifiedName, QualifiedName},
    CommandEntry{Parser::SyntaxKind::MemberBindingExpression, MemberBindingExpression},
    CommandEntry{Parser::SyntaxKind::SimpleMemberAccessExpression, SimpleMemberAccessExpression},
    CommandEntry{Parser::SyntaxKind::AddExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::MultiplyExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::SubtractExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::DivideExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::ModuloExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::LeftShiftExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::RightShiftExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::UnsignedRightShiftExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::BitwiseAndExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::BitwiseOrExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::ExclusiveOrExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::LogicalAndExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::LogicalOrExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::EqualsExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::NotEqualsExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::GreaterThanExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::LessThanExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::GreaterThanOrEqualExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::LessThanOrEqualExpression, BinaryOperator},
    CommandEntry{Parser::SyntaxKind::UnaryPlusExpression, UnaryOperator},
    CommandEntry{Parser::SyntaxKind::UnaryMinusExpression, UnaryOperator},
    CommandEntry{Parser::SyntaxKind::LogicalNotExpression, UnaryOperator},
    CommandEntry{Parser::SyntaxKind::BitwiseNotExpression, UnaryOperator},
    CommandEntry{Parser::SyntaxKind::TrueLiteralExpression, TrueLiteralExpression},
    CommandEntry{Parser::SyntaxKind::FalseLiteralExpression, FalseLiteralExpression},
    CommandEntry{Parser::SyntaxKind::NullLiteralExpression, NullLiteralExpression},
    CommandEntry{Parser::SyntaxKind::SizeOfExpression, SizeOfExpression},
    CommandEntry{Parser::SyntaxKind::CoalesceExpression, CoalesceExpression},
    CommandEntry{Parser::SyntaxKind::ThisExpression, ThisExpression}
};

constexpr std::array<CommandHandler, commandImplementationCount> MakeCommandImplementations()
{
    std::array<CommandHandler, commandImplementationCount> implementations{};

    for (const CommandEntry &entry : commandEntries)
    {
        implementations.at(GetCommandIndex(entry.kind)) = entry.handler;
    }

    return implementations;
}

constexpr std::array<CommandHandler, commandImplementationCount> commandImplementations = MakeCommandImplementations();

// Returns the command for the syntax kind, or null if the syntax kind isn't supported.
constexpr CommandHandler GetCommandImplementation(Parser::SyntaxKind kind)
{
    const std::size_t index = GetCommandIndex(kind);
    return index < commandImplementations.size() ? commandImplementations.at(index) : nullptr;
}

} // unnamed namespace

HRESULT Run(const EvalData &ed, const std::string &expression, std::list<EvalStackEntry> &evalStack, std::string &output)
{
    HRESULT hr = S_OK;
    std::list<Parser::Opcode> stackProgram;
    IfFailRet(GenerateStackProgram(expression, stackProgram, output));

    while (!stackProgram.empty())
    {
        const Parser::Opcode &executionStep = stackProgram.front();
        const CommandHandler command = GetCommandImplementation(executionStep.kind);
        if (command == nullptr)
        {
            output.assign(invalidSyntaxMessage);
            hr = E_INVALIDARG;
            break;
        }

        hr = command(executionStep, evalStack, output, ed);
        // The executed opcode is no longer needed, so it is released right away to keep the peak memory
        // of a long expression low.
        stackProgram.pop_front();
        if (FAILED(hr))
        {
            break;
        }
    }

    if (FAILED(hr))
    {
        SetOutputByError(hr, output);
    }

    return hr;
}

} // namespace dncdbg::EvalStackMachine
