// Copyright (c) 2017-2025 Samsung Electronics Co., Ltd.
// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debugger/valueprint.h"
#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/textwitheval.h"
#include "debugger/evaluation/evalhelpers/value.h"
#include "metadata/attributes.h"
#include "metadata/enumerations.h"
#include "metadata/helpers.h"
#include "metadata/metadataname.h"
#include "metadata/sigparse.h"
#include "utils/hresult.h"
#include "utils/int_to_string.h"
#include "utils/print.h"
#include "utils/torelease.h"
#include "utils/utf.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace DNCDbg
{

namespace
{

// Reads a value of type T from a raw data buffer. The buffer may be unaligned (metadata constant blobs
// and ICorDebugValue data), so std::memcpy() is used instead of reinterpret_cast. Compilers turn it
// into a plain load for the native size.
template <typename T>
[[nodiscard]] T ReadValue(const void *pData)
{
    static_assert(std::is_trivially_copyable_v<T>, "ReadValue() requires a trivially copyable type");
    T value{};
    std::memcpy(&value, pData, sizeof(value));
    return value;
}

HRESULT PrintDebuggerDisplayAttribute(ICorDebugThread *pThread, ICorDebugValue *pInputValue, std::string &output)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pInputValue, &trValue, nullptr));

    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));
    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trType->GetClass(&trClass));
    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trClass->GetModule(&trModule));
    mdTypeDef currentTypeDef = mdTypeDefNil;
    IfFailRet(trClass->GetToken(&currentTypeDef));

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    std::string textWithEval;
    if (!HasDebuggerAttribute(trMDImport, currentTypeDef, DebuggerAttribute::Display, textWithEval))
    {
        // Fall back to assembly-level DebuggerDisplayAttribute (Target / TargetTypeName).
        bool found = false;
        ToRelease<IMetaDataAssemblyImport> trAssemblyImport;
        mdAssembly assemblyToken = mdAssemblyNil;
        if (SUCCEEDED(trModule->GetMetaDataInterface(IID_IMetaDataAssemblyImport,
                                                     reinterpret_cast<IUnknown **>(&trAssemblyImport))) &&
            SUCCEEDED(trAssemblyImport->GetAssemblyFromScope(&assemblyToken)))
        {
            std::string detectTypeName;
            if (SUCCEEDED(MetadataHelpers::GetFQMDTypeNameByToken(currentTypeDef, trMDImport, detectTypeName)) &&
                HasAssemblyDebuggerAttribute(trMDImport, assemblyToken, DebuggerAttribute::Display, detectTypeName,
                                             textWithEval))
            {
                found = true;
            }
        }

        if (!found)
        {
            return E_INVALIDARG;
        }
    }

    std::vector<std::pair<std::string, bool>> textWithEvalParts;
    EvalTextHelpers::CreateTextWithEvalParts(textWithEval, textWithEvalParts);
    EvalTextHelpers::BuildTextWithEval(pThread, pInputValue, textWithEvalParts, output);
    return S_OK;
}

HRESULT PrintEnumValue(ICorDebugValue *pInputValue, const void *pEnumValue, std::string &output)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugValue> trValue;
    IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(pInputValue, &trValue, nullptr));

    ToRelease<ICorDebugValue2> trValue2;
    IfFailRet(trValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2)));
    ToRelease<ICorDebugType> trType;
    IfFailRet(trValue2->GetExactType(&trType));
    ToRelease<ICorDebugClass> trClass;
    IfFailRet(trType->GetClass(&trClass));
    ToRelease<ICorDebugModule> trModule;
    IfFailRet(trClass->GetModule(&trModule));
    mdTypeDef currentTypeDef = mdTypeDefNil;
    IfFailRet(trClass->GetToken(&currentTypeDef));

    ToRelease<IMetaDataImport> trMDImport;
    IfFailRet(trModule->GetMetaDataInterface(IID_IMetaDataImport, reinterpret_cast<IUnknown **>(&trMDImport)));

    // First, we need to figure out the underlying enum type so that we can correctly type cast the raw values of each
    // enum constant. We get that from the non-static field of the enum variable (I think the field is called "value__"
    // or something similar).
    CorElementType enumUnderlyingType = ELEMENT_TYPE_MAX;
    IfFailRet(MetadataEnumerations::ForEachField(trMDImport, currentTypeDef, [&](mdFieldDef fieldDef) -> HRESULT
    {
        DWORD fieldAttr = 0;
        PCCOR_SIGNATURE pSig = nullptr;
        ULONG cbSig = 0;
        if (FAILED(trMDImport->GetFieldProps(fieldDef, nullptr, nullptr, 0, nullptr, &fieldAttr, &pSig, &cbSig, nullptr,
                                             nullptr, nullptr)) ||
            (fieldAttr & fdStatic) != 0)
        {
            return S_OK; // Return success to continue walking.
        }

        SigElementType sigElementType;
        IfFailRet(ParseFieldSig(trMDImport, pSig, pSig + cbSig, sigElementType));
        enumUnderlyingType = sigElementType.elemType;
        return S_CAN_EXIT; // Fast exit from the loop.
    }));

    const auto getValue = [&enumUnderlyingType](const void *pData) -> uint64_t
    {
        switch (enumUnderlyingType)
        {
            case ELEMENT_TYPE_CHAR:
            case ELEMENT_TYPE_I1:
                return static_cast<uint64_t>(ReadValue<int8_t>(pData));
            case ELEMENT_TYPE_U1:
                return static_cast<uint64_t>(ReadValue<uint8_t>(pData));
            case ELEMENT_TYPE_I2:
                return static_cast<uint64_t>(ReadValue<int16_t>(pData));
            case ELEMENT_TYPE_U2:
                return static_cast<uint64_t>(ReadValue<uint16_t>(pData));
            case ELEMENT_TYPE_I4:
                return static_cast<uint64_t>(ReadValue<int32_t>(pData));
            case ELEMENT_TYPE_U4:
                return static_cast<uint64_t>(ReadValue<uint32_t>(pData));
            case ELEMENT_TYPE_I8:
                return static_cast<uint64_t>(ReadValue<int64_t>(pData));
            case ELEMENT_TYPE_U8:
                return static_cast<uint64_t>(ReadValue<uint64_t>(pData));
            case ELEMENT_TYPE_I:
                return static_cast<uint64_t>(ReadValue<intptr_t>(pData));
            case ELEMENT_TYPE_U:
                return static_cast<uint64_t>(ReadValue<uintptr_t>(pData));
            case ELEMENT_TYPE_R4:
            case ELEMENT_TYPE_R8:
            // Technically the floating-point ones are optional in the CLI, but not in the CLS or C#, so these are NYI
            default:
                return 0;
        }
    };

    // An enum can have any integral numeric type explicitly specified. The type of the value pointed to by
    // pEnumValue is the same as enumUnderlyingType.
    const uint64_t curValue = getValue(pEnumValue);

    // Check the Flags attribute (https://docs.microsoft.com/en-us/dotnet/api/system.flagsattribute),
    // which "Indicates that an enumeration can be treated as a bit field; that is, a set of flags".
    const bool foundFlagsAttr = HasAttribute(trMDImport, currentTypeDef, W("System.FlagsAttribute"));

    uint64_t remainingValue = curValue;
    std::vector<std::pair<uint64_t, std::string>> orderedFlags;
    bool exactMatchFound = false;
    IfFailRet(MetadataEnumerations::ForEachField(trMDImport, currentTypeDef, [&](mdFieldDef fieldDef) -> HRESULT
    {
        DWORD fieldAttr = 0;
        UVCP_CONSTANT pRawValue = nullptr;
        ULONG rawValueLength = 0;
        const auto readFieldName = [&](WCHAR *pBuffer, ULONG size, ULONG *pNeeded) -> HRESULT
        {
            return trMDImport->GetFieldProps(fieldDef, nullptr, pBuffer, size, pNeeded, &fieldAttr, nullptr, nullptr,
                                             nullptr, &pRawValue, &rawValueLength);
        };
        std::string fieldName;
        if (FAILED(MetadataName::ReadUtf8(readFieldName, fieldName)))
        {
            return S_OK; // Return success to continue walking.
        }

        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        constexpr DWORD enumValueRequiredAttributes = fdPublic | fdStatic | fdLiteral | fdHasDefault;
        if ((fieldAttr & enumValueRequiredAttributes) != enumValueRequiredAttributes || pRawValue == nullptr)
        {
            return S_OK; // Return success to continue walking.
        }

        const uint64_t currentConstValue = getValue(pRawValue);
        if (currentConstValue == curValue)
        {
            exactMatchFound = true;
            output = std::move(fieldName);
            return S_CAN_EXIT; // Fast exit from the loop.
        }
        if (foundFlagsAttr)
        {
            // A flag enumerated constant whose value is zero must be excluded from the OR-ed expression.
            if (currentConstValue == 0)
            {
                return S_OK; // Return success to continue walking.
            }

            if ((currentConstValue & remainingValue) == currentConstValue)
            {
                orderedFlags.emplace_back(currentConstValue, std::move(fieldName));
                remainingValue &= ~currentConstValue;
            }
        }

        return S_OK; // Return success to continue walking.
    }));
    if (exactMatchFound)
    {
        return S_OK;
    }

    // Don't lose data; provide the number as-is instead.
    if (!orderedFlags.empty() && (remainingValue == 0U))
    {
        std::sort(orderedFlags.begin(), orderedFlags.end(),
                  [](const auto &lhs, const auto &rhs) { return lhs.first < rhs.first; });

        output.clear();
        const char *pSeparator = "";
        for (const auto &flag : orderedFlags)
        {
            output += pSeparator;
            pSeparator = " | ";
            output += flag.second;
        }
    }
    else
    {
        output.clear();
        AppendInteger(output, curValue);
    }

    return S_OK;
}

constexpr uint64_t Make64(uint32_t high, uint32_t low)
{
    constexpr uint32_t fourBytesShift = 32;
    return (static_cast<uint64_t>(high) << fourBytesShift) | low;
}

constexpr uint32_t Lo32(uint64_t value)
{
    return static_cast<uint32_t>(value);
}

// Divides the 96-bit value in place by `divisor` and stores the remainder in `remainder`.
// Returns true if the quotient is zero.
bool UDivRem96(std::array<uint32_t, 3> &dividend, uint32_t divisor, uint32_t &remainder)
{
    remainder = 0;
    bool quotientIsZero = true;
    for (size_t i = dividend.size(); i != 0;)
    {
        --i;
        const uint64_t partialDividend = Make64(remainder, dividend.at(i));
        const uint64_t quotient = partialDividend / divisor;
        dividend.at(i) = Lo32(quotient);
        remainder = Lo32(partialDividend - quotient * divisor);
        quotientIsZero = quotientIsZero && (quotient == 0);
    }
    return quotientIsZero;
}

// Number of decimal digits in the largest 96-bit unsigned value (2^96 - 1).
constexpr size_t maxDecimalDigits = 29;

// Writes the decimal digits of the value right-aligned into `digits`. Returns the index of the first digit.
size_t Uint96ToDigits(std::array<uint32_t, 3> &magnitude, std::array<char, maxDecimalDigits> &digits)
{
    constexpr uint32_t divisor = 10;
    constexpr std::array digitChars{'0', '1', '2', '3', '4', '5', '6', '7', '8', '9'};

    size_t pos = digits.size();
    while (true)
    {
        uint32_t digit = 0;
        const bool quotientIsZero = UDivRem96(magnitude, divisor, digit);
        assert(pos > 0);
        digits.at(--pos) = digitChars.at(digit);
        if (quotientIsZero)
        {
            break;
        }
    }
    return pos;
}

// Layout of System.Decimal as it is returned by ICorDebugGenericValue::GetValue().
struct DecimalParts
{
    uint32_t flags = 0;
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint32_t mid = 0;
};

// Formats the System.Decimal value from the raw data buffer that has already been read by PrintValue().
void PrintDecimalValue(const void *pData, std::string &output)
{
    const auto decimal = ReadValue<DecimalParts>(pData);

    std::array<uint32_t, 3> magnitude{decimal.lo, decimal.mid, decimal.hi};

    // Maximum length of a decimal string representation.
    // Calculated as: 1 (minus sign) + 1 (leading zero) + 1 (decimal separator) + 28 (max fractional digits).
    // Example of worst-case scenario: "-0.0000000000000000000000000001" (exactly 31 characters).
    constexpr size_t decimalMaxLength = 31;

    // The digits are generated from the least significant one, so they are right-aligned in the buffer.
    std::array<char, maxDecimalDigits> digits{};
    const size_t digitsBegin = Uint96ToDigits(magnitude, digits);
    const size_t digitsCount = digits.size() - digitsBegin;

    constexpr uint32_t scaleMask = 0x00FF0000U;
    constexpr uint32_t scaleShift = 16;
    constexpr uint32_t signMask = 1U << 31U;

    const auto scale = static_cast<size_t>((decimal.flags & scaleMask) >> scaleShift);
    const bool isNegative = ((decimal.flags & signMask) != 0U);

    output.clear();
    output.reserve(decimalMaxLength);
    if (isNegative)
    {
        output.push_back('-');
    }

    if (scale < digitsCount)
    {
        const size_t integerDigitsCount = digitsCount - scale;
        output.append(digits.data() + digitsBegin, integerDigitsCount);
        if (scale != 0)
        {
            output.push_back('.');
            output.append(digits.data() + digitsBegin + integerDigitsCount, scale);
        }
    }
    else
    {
        output.append("0.");
        output.append(scale - digitsCount, '0');
        output.append(digits.data() + digitsBegin, digitsCount);
    }
}

HRESULT PrintArrayValue(ICorDebugValue *pValue, std::string &output)
{
    HRESULT hr = S_OK;

    std::string displayElemType;
    std::string displayArrayType;
    ToRelease<ICorDebugValue2> trValue2;
    ToRelease<ICorDebugType> trType;
    ToRelease<ICorDebugType> trFirstParameter;
    if (FAILED(pValue->QueryInterface(IID_ICorDebugValue2, reinterpret_cast<void **>(&trValue2))) ||
        FAILED(trValue2->GetExactType(&trType)) ||
        FAILED(trType->GetFirstTypeParameter(&trFirstParameter)) ||
        FAILED(MetadataHelpers::GetFQDisplayTypeName(trFirstParameter, displayElemType, displayArrayType)))
    {
        displayElemType = "<error>";
    }

    ToRelease<ICorDebugArrayValue> trArrayValue;
    IfFailRet(pValue->QueryInterface(IID_ICorDebugArrayValue, reinterpret_cast<void **>(&trArrayValue)));

    uint32_t nRank = 0;
    IfFailRet(trArrayValue->GetRank(&nRank));
    if (nRank < 1)
    {
        return E_UNEXPECTED;
    }

    const auto rank = static_cast<size_t>(nRank);
    std::vector<uint32_t> dims(rank, 0U);
    IfFailRet(trArrayValue->GetDimensions(nRank, dims.data()));

    std::vector<uint32_t> base;
    BOOL hasBaseIndices = FALSE;
    if (SUCCEEDED(trArrayValue->HasBaseIndicies(&hasBaseIndices)) && (hasBaseIndices == TRUE))
    {
        base.resize(rank, 0U);
        IfFailRet(trArrayValue->GetBaseIndicies(nRank, base.data()));
    }

    output.clear();
    output.push_back('{');
    output += displayElemType;
    output.push_back('[');

    const char *pSeparator = "";
    for (size_t i = 0; i < rank; ++i)
    {
        output += pSeparator;
        pSeparator = ", ";

        const uint32_t baseIndex = base.empty() ? 0U : base.at(i);
        if (baseIndex != 0U)
        {
            AppendInteger(output, baseIndex);
            output += "..";
            AppendInteger(output, baseIndex + dims.at(i) - 1);
        }
        else
        {
            AppendInteger(output, dims.at(i));
        }
    }

    output.push_back(']');
    output += displayArrayType;
    output.push_back('}');
    return S_OK;
}

// Returns the character that follows the backslash of the escape sequence for `c`, or '\0' if `c` is output as is.
// The quote character is escaped only when it is the quote of the surrounding literal.
constexpr char GetEscapeChar(char c, char quote)
{
    switch (c)
    {
        case '\\':
            return '\\';
        case '\0':
            return '0';
        case '\a':
            return 'a';
        case '\b':
            return 'b';
        case '\f':
            return 'f';
        case '\n':
            return 'n';
        case '\r':
            return 'r';
        case '\t':
            return 't';
        case '\v':
            return 'v';
        case '\'':
        case '"':
            return (c == quote) ? c : '\0';
        default:
            return '\0';
    }
}

void AppendEscapedString(std::string &output, std::string_view text, char quote)
{
    // Runs of characters that need no escaping are appended in bulk; only the escaped characters split a run.
    size_t plainBegin = 0;
    for (size_t i = 0; i < text.size(); ++i)
    {
        const char escapeChar = GetEscapeChar(text.at(i), quote);
        if (escapeChar == '\0')
        {
            continue;
        }

        output.append(text.data() + plainBegin, i - plainBegin);
        output.push_back('\\');
        output.push_back(escapeChar);
        plainBegin = i + 1;
    }
    output.append(text.data() + plainBegin, text.size() - plainBegin);
}

void AppendHexInteger(std::string &output, uint64_t value, size_t minDigits)
{
    constexpr int hexBase = 16;
    constexpr size_t maxHexDigits = sizeof(uint64_t) * 2;

    assert(minDigits <= maxHexDigits);

    // std::to_chars() writes the lowercase hexadecimal representation (at least one digit) into a stack buffer.
    std::array<char, maxHexDigits> digits{};
    const auto conv = std::to_chars(digits.data(), digits.data() + digits.size(), value, hexBase);
    const auto count = static_cast<size_t>(conv.ptr - digits.data());

    if (count < minDigits)
    {
        output.append(minDigits - count, '0');
    }
    output.append(digits.data(), count);
}

// Formats an integer into `output`, replacing its previous content: as a zero-padded hexadecimal number
// with the "0x" prefix when `displayNumCount` is not zero, otherwise as a decimal number.
// The hexadecimal representation is the unsigned bit pattern of the value.
template <typename T>
void FormatIntegerValue(std::string &output, T value, size_t displayNumCount)
{
    output.clear();
    if (displayNumCount != 0)
    {
        output.append("0x");
        AppendHexInteger(output, static_cast<uint64_t>(static_cast<std::make_unsigned_t<T>>(value)), displayNumCount);
    }
    else
    {
        AppendInteger(output, value);
    }
}

} // unnamed namespace

HRESULT PrintStringValue(ICorDebugValue *pValue, std::string &output)
{
    HRESULT hr = S_OK;

    ToRelease<ICorDebugStringValue> trStringValue;
    IfFailRet(pValue->QueryInterface(IID_ICorDebugStringValue, reinterpret_cast<void **>(&trStringValue)));

    uint32_t cchValue = 0;
    IfFailRet(trStringValue->GetLength(&cchValue));
    cchValue++; // Allocate one more for null terminator

    WSTRING str(cchValue, '\0');

    uint32_t cchValueReturned = 0;
    IfFailRet(trStringValue->GetString(cchValue, &cchValueReturned, str.data()));

    // The text is converted using its length, because a managed string can hold null characters.
    AssignUtf8Name(WSTRING_VIEW(str.data(), cchValueReturned), output);

    return S_OK;
}

HRESULT PrintValue(ICorDebugThread *pThread, ICorDebugValue *pInputValue, FormatSpecifier specifier,
                   std::string &output)
{
    HRESULT hr = S_OK;

    pInputValue->AddRef();
    ToRelease<ICorDebugValue> trCurrentValue(pInputValue);

    while (true)
    {
        BOOL isNull = TRUE;
        ToRelease<ICorDebugValue> trValue;
        IfFailRet(EvalValueHelpers::DereferenceAndUnboxValue(trCurrentValue, &trValue, &isNull));

        if (isNull == TRUE)
        {
            output = "null";
            return S_OK;
        }

        CorElementType corElemType = ELEMENT_TYPE_MAX;
        IfFailRet(trValue->GetType(&corElemType));

        if (corElemType == ELEMENT_TYPE_STRING)
        {
            std::string rawStr;
            IfFailRet(PrintStringValue(trValue, rawStr));

            // Same behavior as MS vsdbg and the MSVS C# debugger - add character escaping in strings.
            output.clear();
            const bool withQuotes =
                (specifier & FormatSpecifier::StringWithNoQuotes) != FormatSpecifier::StringWithNoQuotes;
            if (withQuotes)
            {
                output.push_back('"');
            }
            AppendEscapedString(output, rawStr, '"');
            if (withQuotes)
            {
                output.push_back('"');
            }
            return S_OK;
        }

        if (corElemType == ELEMENT_TYPE_SZARRAY || corElemType == ELEMENT_TYPE_ARRAY)
        {
            return PrintArrayValue(trValue, output);
        }

        uint32_t cbSize = 0;
        IfFailRet(trValue->GetSize(&cbSize));
        if (cbSize == 0)
        {
            return E_INVALIDARG;
        }

        // Values of primitive types, System.Decimal and System.Guid fit into the stack buffer, so the common case needs
        // no heap allocation. Bigger values (structs) are read into a heap buffer of the exact size.
        constexpr uint32_t inlineValueSize = 16;
        std::array<uint8_t, inlineValueSize> inlineValue{};
        std::vector<uint8_t> heapValue;
        uint8_t *pValueData = inlineValue.data();
        if (cbSize > inlineValueSize)
        {
            heapValue.resize(cbSize);
            pValueData = heapValue.data();
        }

        ToRelease<ICorDebugGenericValue> trGenericValue;
        IfFailRet(trValue->QueryInterface(IID_ICorDebugGenericValue, reinterpret_cast<void **>(&trGenericValue)));
        IfFailRet(trGenericValue->GetValue(static_cast<void *>(pValueData)));

        // The number of hexadecimal digits an integer value is zero-padded to. Zero means the value
        // is printed in decimal, so the hexadecimal format specifier does not apply to it.
        size_t displayNumCount = 0;
        if ((specifier & FormatSpecifier::HexadecimalInteger) == FormatSpecifier::HexadecimalInteger)
        {
            switch (corElemType)
            {
                case ELEMENT_TYPE_I1:
                case ELEMENT_TYPE_U1:
                    displayNumCount = sizeof(uint8_t) * 2;
                    break;

                case ELEMENT_TYPE_I2:
                case ELEMENT_TYPE_U2:
                    displayNumCount = sizeof(uint16_t) * 2;
                    break;

                case ELEMENT_TYPE_I4:
                case ELEMENT_TYPE_U4:
                    displayNumCount = sizeof(uint32_t) * 2;
                    break;

                case ELEMENT_TYPE_I:
                case ELEMENT_TYPE_U:
                    displayNumCount = sizeof(uintptr_t) * 2;
                    break;

                case ELEMENT_TYPE_I8:
                case ELEMENT_TYPE_U8:
                    displayNumCount = sizeof(uint64_t) * 2;
                    break;

                default:
                    break;
            }
        }

        switch (corElemType)
        {
            default:
                output = "(Unhandled CorElementType: 0x";
                AppendHexInteger(output, static_cast<uint64_t>(corElemType), 0);
                output.push_back(')');
                break;

            case ELEMENT_TYPE_PTR:
                output = "<pointer>";
                break;

            case ELEMENT_TYPE_FNPTR:
            {
                CORDB_ADDRESS addr = 0;
                ToRelease<ICorDebugReferenceValue> trReferenceValue;
                if (SUCCEEDED(trValue->QueryInterface(IID_ICorDebugReferenceValue,
                                                      reinterpret_cast<void **>(&trReferenceValue))))
                {
                    trReferenceValue->GetValue(&addr);
                }
                output = "<function pointer 0x";
                AppendHexInteger(output, static_cast<uint64_t>(addr), 0);
                output.push_back('>');
                break;
            }

            case ELEMENT_TYPE_VALUETYPE:
            case ELEMENT_TYPE_CLASS:
            {
                std::string metadataTypeName;
                MetadataHelpers::GetFQMDTypeNameByICorValue(trValue, metadataTypeName);
                if (metadataTypeName == "System.Decimal")
                {
                    assert(cbSize == sizeof(DecimalParts));
                    PrintDecimalValue(pValueData, output);
                }
                else if (metadataTypeName == "System.Void")
                {
                    output = "Expression has been evaluated and has no value";
                }
                else if (metadataTypeName == "System.Nullable`1") // System.Nullable<T>
                {
                    ToRelease<ICorDebugValue> trValueValue;
                    bool hasValue = false;
                    IfFailRet(EvalValueHelpers::GetNullableValue(trValue, &trValueValue, hasValue));

                    if (hasValue)
                    {
                        // Iterative handling: set trCurrentValue to the inner value and continue the loop
                        trCurrentValue = std::move(trValueValue);
                        continue;
                    }
                    else
                    {
                        output = "null";
                    }
                }
                else if (metadataTypeName == "System.Guid")
                {
                    if (cbSize == sizeof(GUID))
                    {
                        // The value has already been read into the buffer above, so there is no need to request it
                        // again.
                        const auto guid = ReadValue<GUID>(pValueData);
                        output = '{';
                        output += PrintGUID(guid);
                        output.push_back('}');
                    }
                    else
                    {
                        std::string valueToString;
                        if (SUCCEEDED(
                                EvalExec::CallOverriddenToString(pThread, trCurrentValue, specifier, valueToString)))
                        {
                            output = '{';
                            output += valueToString;
                            output.push_back('}');
                        }
                        else
                        {
                            output = "{System.Guid}";
                        }
                    }
                }
                else if (metadataTypeName == "System.Collections.Generic.DebugViewDictionaryItem`2")
                {
                    ToRelease<ICorDebugValue> trItemValue;
                    IfFailRet(EvalValueHelpers::GetDictionaryItemValue(pThread, trValue, specifier, &trItemValue));
                    // Iterative handling: set trCurrentValue to the inner value and continue the loop
                    trCurrentValue = std::move(trItemValue);
                    continue;
                }
                else
                {
                    if (SUCCEEDED(PrintDebuggerDisplayAttribute(pThread, trCurrentValue, output)))
                    {
                        return S_OK;
                    }

                    if (EvalValueHelpers::IsEnumeration(trValue))
                    {
                        return PrintEnumValue(trValue, pValueData, output);
                    }

                    output = '{';
                    std::string valueToString;
                    if (metadataTypeName != "System.Exception" &&
                        metadataTypeName != "System.Object" &&
                        metadataTypeName != "System.ValueType" &&
                        SUCCEEDED(EvalExec::CallOverriddenToString(pThread, trCurrentValue, specifier, valueToString)))
                    {
                        // Escape the ToString() result the same way as string values.
                        AppendEscapedString(output, valueToString, '"');
                    }
                    else
                    {
                        std::string displayTypeName;
                        MetadataHelpers::GetFQDisplayTypeName(trValue, displayTypeName);

                        output += displayTypeName;
                    }
                    output.push_back('}');
                }
                break;
            }

            case ELEMENT_TYPE_BOOLEAN:
                assert(cbSize == sizeof(uint8_t));
                output = (ReadValue<uint8_t>(pValueData) == 0 ? "false" : "true");
                break;

            case ELEMENT_TYPE_CHAR:
            {
                assert(cbSize == sizeof(WCHAR));
                const auto wcharValue = ReadValue<WCHAR>(pValueData);
                const std::array<WCHAR, 2> wstr{wcharValue, '\0'};
                const std::string printableVal = ToUtf8(wstr.data());

                // Same behavior as MS vsdbg and the MSVS C# debugger - add character escaping for chars.
                if ((specifier & FormatSpecifier::HexadecimalInteger) == FormatSpecifier::HexadecimalInteger)
                {
                    constexpr size_t displayWcharCount = sizeof(WCHAR) * 2;
                    output = "0x";
                    AppendHexInteger(output, static_cast<uint64_t>(wcharValue), displayWcharCount);
                }
                else
                {
                    output.clear();
                    AppendInteger(output, static_cast<uint32_t>(wcharValue));
                }
                output += " '";
                AppendEscapedString(output, printableVal, '\'');
                output.push_back('\'');
                break;
            }

            case ELEMENT_TYPE_I1:
                assert(cbSize == sizeof(int8_t));
                FormatIntegerValue(output, ReadValue<int8_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_U1:
                assert(cbSize == sizeof(uint8_t));
                FormatIntegerValue(output, ReadValue<uint8_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_I2:
                assert(cbSize == sizeof(int16_t));
                FormatIntegerValue(output, ReadValue<int16_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_U2:
                assert(cbSize == sizeof(uint16_t));
                FormatIntegerValue(output, ReadValue<uint16_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_I4:
                assert(cbSize == sizeof(int32_t));
                FormatIntegerValue(output, ReadValue<int32_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_U4:
                assert(cbSize == sizeof(uint32_t));
                FormatIntegerValue(output, ReadValue<uint32_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_I:
                assert(cbSize == sizeof(intptr_t));
                FormatIntegerValue(output, ReadValue<intptr_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_U:
                assert(cbSize == sizeof(uintptr_t));
                FormatIntegerValue(output, ReadValue<uintptr_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_I8:
                assert(cbSize == sizeof(int64_t));
                FormatIntegerValue(output, ReadValue<int64_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_U8:
                assert(cbSize == sizeof(uint64_t));
                FormatIntegerValue(output, ReadValue<uint64_t>(pValueData), displayNumCount);
                break;

            case ELEMENT_TYPE_R4:
                assert(cbSize == sizeof(float));
                output = PrintFloat(ReadValue<float>(pValueData));
                break;

            case ELEMENT_TYPE_R8:
                assert(cbSize == sizeof(double));
                output = PrintDouble(ReadValue<double>(pValueData));
                break;

            case ELEMENT_TYPE_OBJECT:
                output = "object";
                break;
        }

        return S_OK;
    }
}

} // namespace DNCDbg
