// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Metadata name reading helpers of the metadata layer (src/metadata/metadataname.h).
//
// The helpers read a metadata name through a caller-provided function that wraps a metadata API call. The name is
// read into a stack buffer first, and a name that does not fit is read once more into a heap buffer of the required
// size. ReadName() passes the name to a consumer as `consume(const WCHAR *pName, size_t length)`, where `length`
// does not include the null terminator. ReadUtf8() converts the name to UTF-8, and ReadWString() keeps the native
// UTF-16 representation.
//
// The metadata API is served by FakeNameReader. Like the metadata API, it truncates a name that does not fit the
// buffer, reports the required length (including the null terminator) through `pNeeded` and returns
// CLDB_S_TRUNCATION for a truncated name. The consumer is FakeNameConsumer, which records every name passed to it.

#include "metadata/metadataname.h"
#include <algorithm>
#include <cstddef>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace
{

using DNCDbg::WSTRING;
using DNCDbg::MetadataName::ReadName;
using DNCDbg::MetadataName::ReadUtf8;
using DNCDbg::MetadataName::ReadWString;

// Size of the stack buffer of ReadName(): a name with at most `stackNameChars - 1` characters fits into the stack
// buffer and needs a single metadata call.
constexpr ULONG stackNameChars = 128;

// Length of the names that do not fit the stack buffer.
constexpr size_t longNameLength = 300;

// -----------------------------------------------------------------------------
// Test doubles
// -----------------------------------------------------------------------------

// Double of the metadata name reader that the MetadataName helpers call as `readFn`. It reads the name the same way
// as the metadata API: the name is truncated to fit the buffer and null-terminated, and the required length including
// the null terminator is reported through `pNeeded`. Every call is recorded, so a test checks the buffer sizes that
// the helpers request and the results of the calls.
struct FakeNameReader
{
    explicit FakeNameReader(WSTRING nameToRead)
        : name(std::move(nameToRead))
    {
    }

    // Returns the read function that the MetadataName helpers call.
    auto GetReadFn()
    {
        return [this](WCHAR *pBuffer, ULONG bufferSize, ULONG *pNeeded)
        {
            return Read(pBuffer, bufferSize, pNeeded);
        };
    }

    // Serves the read call: copies the name into `pBuffer` (`bufferSize` characters) and reports the required length
    // through `pNeeded`. A null `pNeeded` is counted in `callsWithNullNeeded` instead of being dereferenced, so a
    // helper that does not follow the read contract fails a test instead of crashing it.
    HRESULT Read(WCHAR *pBuffer, ULONG bufferSize, ULONG *pNeeded)
    {
        const size_t callIndex = requestedSizes.size();
        requestedSizes.push_back(bufferSize);

        const WSTRING &callName = callIndex < callNames.size() ? callNames.at(callIndex) : name;
        const ULONG requiredSize = static_cast<ULONG>(callName.size()) + 1;
        if (pNeeded == nullptr)
        {
            ++callsWithNullNeeded;
        }
        else if (reportsNeededLength)
        {
            *pNeeded = requiredSize;
        }

        const bool truncated = pBuffer != nullptr && requiredSize > bufferSize;
        if (pBuffer != nullptr && bufferSize > 0)
        {
            const size_t copySize = std::min<size_t>(callName.size(), static_cast<size_t>(bufferSize) - 1);
            std::copy_n(callName.data(), copySize, pBuffer);
            pBuffer[copySize] = 0;
        }

        // A call whose result is not set by the test returns what the metadata API returns for the name: S_OK for a
        // name that fits the buffer and CLDB_S_TRUNCATION for a truncated one.
        if (callIndex < callResults.size())
        {
            return callResults.at(callIndex);
        }
        return truncated ? CLDB_S_TRUNCATION : S_OK;
    }

    // Names that the read calls return, in call order. A call past the end of the list reads `name`.
    std::vector<WSTRING> callNames;

    // Results of the read calls, in call order. A call past the end of the list returns S_OK, or CLDB_S_TRUNCATION
    // when the name does not fit the buffer.
    std::vector<HRESULT> callResults;

    // Buffer sizes requested by the helpers, in call order.
    std::vector<ULONG> requestedSizes;

    // Number of calls made with a null `pNeeded`.
    size_t callsWithNullNeeded = 0;

    // When false, the calls leave `pNeeded` untouched, like a metadata API call that returns before it fills the
    // output parameters.
    bool reportsNeededLength = true;

    // Name that the calls read when `callNames` has no entry for the call.
    WSTRING name;
};

// Double of the name consumer that ReadName() passes the read name to. It records every name, so a test checks both
// the names and the number of calls.
struct FakeNameConsumer
{
    // Returns the consume function that ReadName() calls.
    auto GetConsumeFn()
    {
        return [this](const WCHAR *pName, size_t length)
        {
            Consume(pName, length);
        };
    }

    // Records the name `pName` (`length` characters, without the null terminator).
    void Consume(const WCHAR *pName, size_t length)
    {
        names.emplace_back(pName, length);
        lengths.push_back(length);
    }

    // Names passed to the consumer, in call order.
    std::vector<WSTRING> names;

    // Lengths of the names passed to the consumer, in call order.
    std::vector<size_t> lengths;
};

// -----------------------------------------------------------------------------
// ReadName()
// -----------------------------------------------------------------------------

TEST(ReadNameTest, PassesShortNameToConsumer)
{
    FakeNameReader reader(W("Main"));
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{W("Main")});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{4});
}

TEST(ReadNameTest, PassesEmptyNameToConsumer)
{
    FakeNameReader reader(W(""));
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    // The reported length is the null terminator only, so the name is empty.
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{W("")});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{0});
}

TEST(ReadNameTest, PassesNameAtStackBufferLimitToConsumer)
{
    const WSTRING name(stackNameChars - 1, W('a'));
    FakeNameReader reader(name);
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    // The name fills the stack buffer up to the null terminator, so no heap buffer is needed.
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{name});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{stackNameChars - 1});
}

TEST(ReadNameTest, ReadsNameLongerThanStackBufferFromHeapBuffer)
{
    const WSTRING name(stackNameChars, W('a'));
    const std::vector<ULONG> expectedSizes{stackNameChars, static_cast<ULONG>(name.size()) + 1};
    FakeNameReader reader(name);
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    // The stack read is truncated and reports the required length, so the name is read again into a heap buffer of
    // that size.
    EXPECT_EQ(reader.requestedSizes, expectedSizes);
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{name});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{name.size()});
}

TEST(ReadNameTest, ReadsLongNameFromHeapBuffer)
{
    const WSTRING name(longNameLength, W('a'));
    const std::vector<ULONG> expectedSizes{stackNameChars, static_cast<ULONG>(name.size()) + 1};
    FakeNameReader reader(name);
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    EXPECT_EQ(reader.requestedSizes, expectedSizes);
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{name});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{longNameLength});
}

TEST(ReadNameTest, PassesLengthReportedByHeapReadToConsumer)
{
    const WSTRING firstCallName(200, W('a'));
    const WSTRING secondCallName(50, W('b'));
    FakeNameReader reader(firstCallName);
    reader.callNames = {firstCallName, secondCallName};
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    // The heap read reports a shorter name than the first call, so the consumer receives the name that the heap
    // buffer actually holds.
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{secondCallName});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{secondCallName.size()});
}

TEST(ReadNameTest, ClampsHeapNameLengthToHeapBuffer)
{
    const WSTRING firstCallName(200, W('a'));
    const WSTRING secondCallName(400, W('b'));
    FakeNameReader reader(firstCallName);
    reader.callNames = {firstCallName, secondCallName};
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    // The heap read reports a longer name than the heap buffer can hold, so the name is truncated to the buffer.
    const WSTRING expectedName(firstCallName.size(), W('b'));
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{expectedName});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{expectedName.size()});
}

TEST(ReadNameTest, TreatsUnreportedLengthAsEmptyName)
{
    FakeNameReader reader(W("Main"));
    reader.reportsNeededLength = false;
    reader.callResults = {S_FALSE};
    FakeNameConsumer consumer;

    // The metadata API returns S_FALSE without reporting the length for a token that has no name, so the read
    // succeeds with an empty name.
    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), S_OK);
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_EQ(consumer.names, std::vector<WSTRING>{W("")});
    EXPECT_EQ(consumer.lengths, std::vector<size_t>{0});
}

TEST(ReadNameTest, FailsWhenFirstReadFails)
{
    FakeNameReader reader(W("Main"));
    reader.reportsNeededLength = false;
    reader.callResults = {E_INVALIDARG};
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), E_INVALIDARG);
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_TRUE(consumer.names.empty());
    EXPECT_TRUE(consumer.lengths.empty());
}

TEST(ReadNameTest, DoesNotRepeatReadWhenFailedReadReportsLongName)
{
    const WSTRING name(stackNameChars + 1, W('a'));
    FakeNameReader reader(name);
    reader.callResults = {E_INVALIDARG};
    FakeNameConsumer consumer;

    // A failed read must not be repeated, even when the call reported the length of a name that does not fit the
    // stack buffer.
    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), E_INVALIDARG);
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_TRUE(consumer.names.empty());
    EXPECT_TRUE(consumer.lengths.empty());
}

TEST(ReadNameTest, FailsWhenHeapReadFails)
{
    const WSTRING name(longNameLength, W('a'));
    const std::vector<ULONG> expectedSizes{stackNameChars, static_cast<ULONG>(name.size()) + 1};
    FakeNameReader reader(name);
    reader.callResults = {S_OK, E_FAIL};
    FakeNameConsumer consumer;

    EXPECT_EQ(ReadName(reader.GetReadFn(), consumer.GetConsumeFn()), E_FAIL);
    EXPECT_EQ(reader.requestedSizes, expectedSizes);
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
    EXPECT_TRUE(consumer.names.empty());
    EXPECT_TRUE(consumer.lengths.empty());
}

// -----------------------------------------------------------------------------
// ReadUtf8()
// -----------------------------------------------------------------------------

TEST(ReadUtf8Test, ConvertsShortNameToUtf8)
{
    FakeNameReader reader(W("Main"));
    std::string nameUtf8;

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), S_OK);
    EXPECT_EQ(nameUtf8, "Main");
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
}

TEST(ReadUtf8Test, ConvertsEmptyNameToEmptyString)
{
    FakeNameReader reader(W(""));
    std::string nameUtf8 = "Previous";

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), S_OK);
    EXPECT_TRUE(nameUtf8.empty());
}

TEST(ReadUtf8Test, ConvertsNonAsciiNameToUtf8)
{
    // "a\u00E9\u20AC": the code units are converted to a two-byte and a three-byte UTF-8 sequence.
    FakeNameReader reader(W("a\u00E9\u20AC"));
    std::string nameUtf8;

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), S_OK);
    EXPECT_EQ(nameUtf8, "a\xC3\xA9\xE2\x82\xAC");
}

TEST(ReadUtf8Test, ConvertsSurrogatePairNameToUtf8)
{
    // The surrogate pair of U+1F600 (GRINNING FACE) is a single four-byte UTF-8 sequence.
    FakeNameReader reader(W("\xD83D\xDE00"));
    std::string nameUtf8;

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), S_OK);
    EXPECT_EQ(nameUtf8, "\xF0\x9F\x98\x80");
}

TEST(ReadUtf8Test, ConvertsLongNameToUtf8)
{
    const WSTRING name(longNameLength, W('a'));
    const std::vector<ULONG> expectedSizes{stackNameChars, static_cast<ULONG>(name.size()) + 1};
    FakeNameReader reader(name);
    std::string nameUtf8;

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), S_OK);
    EXPECT_EQ(nameUtf8, std::string(longNameLength, 'a'));
    EXPECT_EQ(reader.requestedSizes, expectedSizes);
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
}

TEST(ReadUtf8Test, OverwritesExistingNameOnSuccess)
{
    FakeNameReader reader(W("Main"));
    std::string nameUtf8 = "Previous";

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), S_OK);
    EXPECT_EQ(nameUtf8, "Main");
}

TEST(ReadUtf8Test, FailsWithoutChangingOutput)
{
    FakeNameReader reader(W("Main"));
    reader.reportsNeededLength = false;
    reader.callResults = {E_INVALIDARG};
    std::string nameUtf8 = "Keep";

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), E_INVALIDARG);
    EXPECT_EQ(nameUtf8, "Keep");
}

TEST(ReadUtf8Test, FailsWithoutChangingOutputWhenHeapReadFails)
{
    const WSTRING name(longNameLength, W('a'));
    FakeNameReader reader(name);
    reader.callResults = {S_OK, E_FAIL};
    std::string nameUtf8 = "Keep";

    EXPECT_EQ(ReadUtf8(reader.GetReadFn(), nameUtf8), E_FAIL);
    EXPECT_EQ(nameUtf8, "Keep");
}

// -----------------------------------------------------------------------------
// ReadWString()
// -----------------------------------------------------------------------------

TEST(ReadWStringTest, KeepsNameAsUtf16)
{
    FakeNameReader reader(W("Main"));
    WSTRING name;

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), S_OK);
    EXPECT_EQ(name, W("Main"));
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
}

TEST(ReadWStringTest, KeepsNonAsciiName)
{
    // "Gr\u00F6\u00DFe": the code units above U+007F are kept without conversion.
    const WSTRING source = W("Gr\u00F6\u00DFe");
    FakeNameReader reader(source);
    WSTRING name;

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), S_OK);
    EXPECT_EQ(name, source);
}

TEST(ReadWStringTest, KeepsSurrogatePairName)
{
    // The surrogate pair of U+1F600 (GRINNING FACE) keeps both code units.
    const WSTRING source = W("\xD83D\xDE00");
    FakeNameReader reader(source);
    WSTRING name;

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), S_OK);
    EXPECT_EQ(name, source);
}

TEST(ReadWStringTest, KeepsNameAtStackBufferLimit)
{
    const WSTRING source(stackNameChars - 1, W('a'));
    FakeNameReader reader(source);
    WSTRING name;

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), S_OK);
    EXPECT_EQ(name, source);
    EXPECT_EQ(reader.requestedSizes, std::vector<ULONG>{stackNameChars});
}

TEST(ReadWStringTest, KeepsLongName)
{
    const WSTRING source(longNameLength, W('a'));
    const std::vector<ULONG> expectedSizes{stackNameChars, static_cast<ULONG>(source.size()) + 1};
    FakeNameReader reader(source);
    WSTRING name;

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), S_OK);
    EXPECT_EQ(name, source);
    EXPECT_EQ(reader.requestedSizes, expectedSizes);
    EXPECT_EQ(reader.callsWithNullNeeded, 0U);
}

TEST(ReadWStringTest, OverwritesExistingNameOnSuccess)
{
    FakeNameReader reader(W("Main"));
    WSTRING name = W("Previous");

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), S_OK);
    EXPECT_EQ(name, W("Main"));
}

TEST(ReadWStringTest, FailsWithoutChangingOutput)
{
    FakeNameReader reader(W("Main"));
    reader.reportsNeededLength = false;
    reader.callResults = {E_INVALIDARG};
    WSTRING name = W("Keep");

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), E_INVALIDARG);
    EXPECT_EQ(name, W("Keep"));
}

TEST(ReadWStringTest, FailsWithoutChangingOutputWhenHeapReadFails)
{
    const WSTRING source(longNameLength, W('a'));
    FakeNameReader reader(source);
    reader.callResults = {S_OK, E_FAIL};
    WSTRING name = W("Keep");

    EXPECT_EQ(ReadWString(reader.GetReadFn(), name), E_FAIL);
    EXPECT_EQ(name, W("Keep"));
}

} // unnamed namespace
