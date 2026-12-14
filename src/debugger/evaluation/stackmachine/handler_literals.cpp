// Copyright (c) 2021-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/evaluation/stackmachine/handler_literals.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/primitivetypes/types.h"
#include "expressionparser/helpers.h"
#include "utils/hresult.h"
#include "utils/utf.h"
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace dncdbg::EvalStackMachine
{

namespace
{

// Prefix of the temporary replacements created by ReplaceInternalNames(). A string literal that doesn't
// contain it holds no internal names, so it can be used as is, without copying and restoring it.
constexpr std::string_view internalNamePrefix = "__INTERNAL_DNCDBG_";

// A code point up to U+FFFF takes 1 to 3 bytes of UTF-8 and is encoded as a single UTF-16 code unit.
// A code point beyond U+FFFF takes 4 bytes of UTF-8 and is encoded as a surrogate pair (two code units).
// So a character literal longer than 3 bytes can never be a single UTF-16 code unit.
constexpr size_t maxCharacterLiteralUtf8Size = 3;

} // unnamed namespace

HRESULT NumericLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                 std::string &output, const EvalData &ed)
{
    const bool argRealLiteral = (opcode.count == 1);
    CorElementType elemType = ELEMENT_TYPE_MAX;
    std::vector<uint8_t> data;

    HRESULT hr = S_OK;
    IfFailRet(Parser::DetermineNumericTypeAndData(opcode.str, argRealLiteral, elemType, data, output));

    EvalStackEntry &entry = evalStack.emplace_front();
    entry.literal = true;
    if (elemType == ELEMENT_TYPE_VALUETYPE)
    {
        ToRelease<ICorDebugClass> trClass;
        IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::Decimal, &trClass));
        return EvalExec::CreateValueType(ed.pThread, trClass, data.data(), &entry.trValue);
    }
    else
    {
        return PrimitiveTypes::CreateICorValue(ed.pThread, elemType, data.data(), &entry.trValue);
    }
}

HRESULT StringLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                std::string & /*output*/, const EvalData &ed)
{
    const bool hasInternalNames = (opcode.str.find(internalNamePrefix) != std::string::npos);
    std::string restoredString;
    if (hasInternalNames)
    {
        restoredString = opcode.str;
        ReplaceInternalNames(restoredString, true);
    }

    EvalStackEntry &entry = evalStack.emplace_front();
    entry.literal = true;
    return EvalExec::CreateString(ed.pThread, hasInternalNames ? restoredString : opcode.str, &entry.trValue);
}

HRESULT CharacterLiteralExpression(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack,
                                   std::string &output, const EvalData &ed)
{
    // The size is checked before the UTF-16 conversion, so that oversized literals are rejected
    // without the conversion and its buffer allocation.
    if (opcode.str.empty() || opcode.str.size() > maxCharacterLiteralUtf8Size)
    {
        output = "Failed to parse character.";
        return E_INVALIDARG;
    }

    const WSTRING wStr = ToUtf16(opcode.str);
    if (wStr.size() != 1)
    {
        output = "Failed to parse character.";
        return E_INVALIDARG;
    }

    WCHAR value = wStr.at(0);
    EvalStackEntry &entry = evalStack.emplace_front();
    entry.literal = true;
    return PrimitiveTypes::CreateICorValue(ed.pThread, ELEMENT_TYPE_CHAR, &value, &entry.trValue);
}

HRESULT PredefinedType(const Parser::Opcode &opcode, std::list<EvalStackEntry> &evalStack, std::string &output,
                       const EvalData &ed)
{
    HRESULT hr = S_OK;
    CorElementType elemType = ELEMENT_TYPE_MAX;
    IfFailRet(Parser::ParsePredefinedType(opcode.str, elemType, output));

    EvalStackEntry &entry = evalStack.emplace_front();

    switch (elemType)
    {
        case ELEMENT_TYPE_VALUETYPE:
        {
            // The decimal type is the only predefined type that maps to ELEMENT_TYPE_VALUETYPE.
            ToRelease<ICorDebugClass> trClass;
            IfFailRet(SystemTypes::GetClass(SystemTypes::SystemType::Decimal, &trClass));
            return EvalExec::CreateValueType(ed.pThread, trClass, nullptr, &entry.trValue);
        }
        case ELEMENT_TYPE_STRING:
            return EvalExec::CreateString(ed.pThread, std::string(), &entry.trValue);
        case ELEMENT_TYPE_I:
        case ELEMENT_TYPE_U:
        {
            // nint and nuint map to the System.IntPtr and System.UIntPtr value types.
            ToRelease<ICorDebugClass> trClass;
            IfFailRet(SystemTypes::GetClass(elemType, &trClass));
            return EvalExec::CreateValueType(ed.pThread, trClass, nullptr, &entry.trValue);
        }
        default:
            return PrimitiveTypes::CreateICorValue(ed.pThread, elemType, nullptr, &entry.trValue);
    }
}

HRESULT TrueLiteralExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack,
                              std::string & /*output*/, const EvalData &ed)
{
    EvalStackEntry &entry = evalStack.emplace_front();
    entry.literal = true;
    return EvalExec::CreateBooleanValue(ed.pThread, &entry.trValue, true);
}

HRESULT FalseLiteralExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack,
                               std::string & /*output*/, const EvalData &ed)
{
    EvalStackEntry &entry = evalStack.emplace_front();
    entry.literal = true;
    return EvalExec::CreateBooleanValue(ed.pThread, &entry.trValue, false);
}

HRESULT NullLiteralExpression(const Parser::Opcode & /*opcode*/, std::list<EvalStackEntry> &evalStack,
                              std::string & /*output*/, const EvalData &ed)
{
    EvalStackEntry &entry = evalStack.emplace_front();
    entry.literal = true;
    return EvalExec::CreateNullValue(ed.pThread, &entry.trValue);
}

} // namespace dncdbg::EvalStackMachine
