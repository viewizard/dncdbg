// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// types/types.* uses only the standard library and the base Win32/PAL types, so these tests are built and run
// on every platform (Windows, macOS, Linux).

#include "types/types.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <vector>

namespace
{

using DNCDbg::FormatSpecifier;
using DNCDbg::FrameId;
using DNCDbg::FrameLevel;
using DNCDbg::HitCondition;
using DNCDbg::HitConditionOp;
using DNCDbg::StepType;
using DNCDbg::ThreadId;
using DNCDbg::ValueKind;

// -----------------------------------------------------------------------------
// ThreadId
// -----------------------------------------------------------------------------

TEST(ThreadIdTest, DefaultConstructedIsInvalid)
{
    const ThreadId threadId;
    EXPECT_FALSE(static_cast<bool>(threadId));
    EXPECT_EQ(threadId, ThreadId::Invalid);
    EXPECT_EQ(threadId, 0);
    EXPECT_EQ(0, threadId);
}

TEST(ThreadIdTest, InvalidMarkerIsNotValid)
{
    EXPECT_FALSE(static_cast<bool>(ThreadId::Invalid));
    EXPECT_EQ(ThreadId::Invalid, 0);
    EXPECT_EQ(0, ThreadId::Invalid);
}

TEST(ThreadIdTest, AllThreadsMarker)
{
    // The marker is not a real thread ID, but it must be usable where a valid thread ID is expected.
    EXPECT_TRUE(static_cast<bool>(ThreadId::AllThreads));
    EXPECT_EQ(ThreadId::AllThreads, -1);
    EXPECT_EQ(-1, ThreadId::AllThreads);
    EXPECT_EQ(static_cast<int>(ThreadId::AllThreads), -1);
    EXPECT_NE(ThreadId::AllThreads, ThreadId::Invalid);
    EXPECT_NE(ThreadId::AllThreads, 0);
}

TEST(ThreadIdTest, ValidIdRoundTripsThroughScalarType)
{
    const ThreadId threadId{42};
    EXPECT_TRUE(static_cast<bool>(threadId));
    EXPECT_EQ(static_cast<int>(threadId), 42);
    EXPECT_EQ(threadId, 42);
    EXPECT_EQ(42, threadId);
    EXPECT_NE(threadId, 0);
}

TEST(ThreadIdTest, ConstructedFromDword)
{
    const ThreadId threadId{static_cast<DWORD>(7)};
    EXPECT_EQ(static_cast<int>(threadId), 7);
    EXPECT_EQ(threadId, 7);
}

TEST(ThreadIdTest, EqualityAndInequality)
{
    const ThreadId first{5};
    const ThreadId same{5};
    const ThreadId other{6};

    EXPECT_TRUE(first == same);
    EXPECT_FALSE(first != same);
    EXPECT_FALSE(first == other);
    EXPECT_TRUE(first != other);
    EXPECT_FALSE(first != 5);
    EXPECT_FALSE(5 != first);
    EXPECT_TRUE(first != 6);
    EXPECT_TRUE(6 != first);
}

TEST(ThreadIdTest, Ordering)
{
    EXPECT_TRUE(ThreadId{1} < ThreadId{2});
    EXPECT_FALSE(ThreadId{2} < ThreadId{1});
    EXPECT_FALSE(ThreadId{2} < ThreadId{2});
    // The underlying values are ordered: AllThreads (-1) < Invalid (0) < a regular thread ID.
    EXPECT_TRUE(ThreadId::AllThreads < ThreadId::Invalid);
    EXPECT_TRUE(ThreadId::Invalid < ThreadId{1});

    std::vector<ThreadId> ids{ThreadId{2}, ThreadId::Invalid, ThreadId::AllThreads, ThreadId{1}};
    std::sort(ids.begin(), ids.end());
    ASSERT_EQ(ids.size(), 4U);
    EXPECT_EQ(ids.at(0), ThreadId::AllThreads);
    EXPECT_EQ(ids.at(1), ThreadId::Invalid);
    EXPECT_EQ(ids.at(2), 1);
    EXPECT_EQ(ids.at(3), 2);
}

TEST(ThreadIdTest, CopyAndAssignment)
{
    constexpr int sourceThreadId = 11;
    constexpr int otherThreadId = 12;
    const ThreadId source{sourceThreadId};
    const ThreadId copy(source);
    EXPECT_EQ(copy, sourceThreadId);

    ThreadId assigned{otherThreadId};
    assigned = source;
    EXPECT_EQ(assigned, sourceThreadId);
}

TEST(ThreadIdTest, StrongTyping)
{
    EXPECT_TRUE((std::is_constructible_v<ThreadId, int>));
    EXPECT_FALSE((std::is_convertible_v<int, ThreadId>));
    EXPECT_FALSE((std::is_convertible_v<ThreadId, int>));
    EXPECT_TRUE((std::is_constructible_v<ThreadId, DWORD>));
    EXPECT_FALSE((std::is_convertible_v<DWORD, ThreadId>));
    EXPECT_FALSE((std::is_convertible_v<ThreadId, bool>));
    EXPECT_TRUE(std::is_nothrow_default_constructible_v<ThreadId>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<ThreadId>);
}

// -----------------------------------------------------------------------------
// FrameLevel
// -----------------------------------------------------------------------------

TEST(FrameLevelTest, DefaultConstructedIsInvalid)
{
    const FrameLevel level;
    EXPECT_FALSE(static_cast<bool>(level));
    EXPECT_EQ(level, -1);
    EXPECT_EQ(-1, level);
}

TEST(FrameLevelTest, ValidLevelsRoundTripThroughScalarType)
{
    const FrameLevel level{0};
    EXPECT_TRUE(static_cast<bool>(level));
    EXPECT_EQ(static_cast<int>(level), 0);
    EXPECT_EQ(level, 0);
    EXPECT_EQ(0, level);

    const FrameLevel unsignedLevel{7U};
    EXPECT_TRUE(static_cast<bool>(unsignedLevel));
    EXPECT_EQ(static_cast<int>(unsignedLevel), 7);
    EXPECT_EQ(unsignedLevel, FrameLevel{7});
}

TEST(FrameLevelTest, MaxFrameLevelIsAccepted)
{
    EXPECT_EQ(FrameLevel::maxFrameLevel, SHRT_MAX);

    const FrameLevel level{FrameLevel::maxFrameLevel};
    EXPECT_TRUE(static_cast<bool>(level));
    EXPECT_EQ(static_cast<int>(level), FrameLevel::maxFrameLevel);
    EXPECT_EQ(level, FrameLevel::maxFrameLevel);

    // The unsigned constructor must accept the maximum value as well.
    const FrameLevel unsignedLevel{static_cast<unsigned>(FrameLevel::maxFrameLevel)};
    EXPECT_EQ(unsignedLevel, level);
}

TEST(FrameLevelTest, EqualityAndOrdering)
{
    const FrameLevel first{3};
    const FrameLevel same{3};
    const FrameLevel other{4};

    EXPECT_TRUE(first == same);
    EXPECT_FALSE(first != same);
    EXPECT_FALSE(first == other);
    EXPECT_TRUE(first != other);
    EXPECT_FALSE(first != 3);
    EXPECT_TRUE(first != 4);
    EXPECT_TRUE(4 != first);
    EXPECT_TRUE(first < other);
    EXPECT_FALSE(other < first);
    EXPECT_FALSE(first < same);
    // The invalid level (-1) is ordered before any valid level.
    EXPECT_TRUE(FrameLevel{} < FrameLevel{0});
}

TEST(FrameLevelTest, StrongTyping)
{
    EXPECT_TRUE((std::is_constructible_v<FrameLevel, int>));
    EXPECT_TRUE((std::is_constructible_v<FrameLevel, unsigned>));
    EXPECT_FALSE((std::is_convertible_v<int, FrameLevel>));
    EXPECT_FALSE((std::is_convertible_v<unsigned, FrameLevel>));
    EXPECT_FALSE((std::is_convertible_v<FrameLevel, int>));
    EXPECT_FALSE((std::is_convertible_v<FrameLevel, bool>));
    EXPECT_TRUE(std::is_nothrow_default_constructible_v<FrameLevel>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<FrameLevel>);
}

// -----------------------------------------------------------------------------
// FrameId
// -----------------------------------------------------------------------------

// Frame IDs are backed by the process-wide KnownFrames storage, so every test starts and ends with an empty
// storage. Cleanup() advances the key base instead of resetting it (to avoid reusing keys), so the tests only
// check relative key values, never absolute ones.
class FrameIdTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        FrameId::Cleanup();
    }

    void TearDown() override
    {
        FrameId::Cleanup();
    }
};

TEST_F(FrameIdTest, DefaultConstructedIsInvalid)
{
    const FrameId frameId;
    EXPECT_FALSE(static_cast<bool>(frameId));
    EXPECT_EQ(frameId, -1);
    EXPECT_EQ(-1, frameId);
    EXPECT_EQ(frameId.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(frameId.GetLevel(), FrameLevel{});
}

TEST_F(FrameIdTest, ConstructedFromInt)
{
    const FrameId frameId{0};
    EXPECT_TRUE(static_cast<bool>(frameId));
    EXPECT_EQ(static_cast<int>(frameId), 0);
    EXPECT_EQ(frameId, 0);
    EXPECT_EQ(0, frameId);

    const FrameId unknown{99};
    EXPECT_TRUE(static_cast<bool>(unknown));
    // No frame with this ID is known, so the thread and level are reported as invalid.
    EXPECT_EQ(unknown.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(unknown.GetLevel(), -1);
}

TEST_F(FrameIdTest, CreatesStableIdForThreadAndLevel)
{
    const FrameId first{ThreadId{1}, FrameLevel{2}};
    const FrameId second{ThreadId{1}, FrameLevel{2}};

    EXPECT_TRUE(static_cast<bool>(first));
    EXPECT_EQ(first, second);
    EXPECT_EQ(static_cast<int>(first), static_cast<int>(second));
    EXPECT_EQ(first.GetThread(), 1);
    EXPECT_EQ(first.GetLevel(), 2);
    EXPECT_EQ(second.GetThread(), 1);
    EXPECT_EQ(second.GetLevel(), 2);
}

TEST_F(FrameIdTest, AssignsDistinctIdsToDistinctFrames)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId second{ThreadId{1}, FrameLevel{1}};
    const FrameId third{ThreadId{2}, FrameLevel{0}};

    EXPECT_NE(first, second);
    EXPECT_NE(first, third);
    EXPECT_NE(second, third);
    // New keys are assigned as a consecutive sequence.
    const int firstId = static_cast<int>(first);
    EXPECT_EQ(static_cast<int>(second), firstId + 1);
    EXPECT_EQ(static_cast<int>(third), firstId + 2);
    EXPECT_EQ(second.GetThread(), 1);
    EXPECT_EQ(second.GetLevel(), 1);
    EXPECT_EQ(third.GetThread(), 2);
    EXPECT_EQ(third.GetLevel(), 0);
}

TEST_F(FrameIdTest, LookupByScalarId)
{
    const FrameId created{ThreadId{7}, FrameLevel{3}};
    const FrameId fromInt{static_cast<int>(created)};

    EXPECT_EQ(fromInt, created);
    EXPECT_EQ(fromInt.GetThread(), 7);
    EXPECT_EQ(fromInt.GetLevel(), 3);
}

TEST_F(FrameIdTest, DuplicateFrameDoesNotConsumeKey)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId duplicate{ThreadId{1}, FrameLevel{0}};
    const FrameId next{ThreadId{2}, FrameLevel{0}};

    const int firstId = static_cast<int>(first);
    EXPECT_EQ(first, duplicate);
    EXPECT_EQ(static_cast<int>(duplicate), firstId);
    EXPECT_EQ(static_cast<int>(next), firstId + 1);
}

TEST_F(FrameIdTest, CleanupDropsKnownFrames)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId second{ThreadId{2}, FrameLevel{0}};
    const int firstId = static_cast<int>(first);
    const int secondId = static_cast<int>(second);

    FrameId::Cleanup();

    EXPECT_EQ(FrameId{firstId}.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(FrameId{firstId}.GetLevel(), FrameLevel{});
    EXPECT_EQ(FrameId{secondId}.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(FrameId{secondId}.GetLevel(), FrameLevel{});

    // Keys are not reused after cleanup: the next frame gets a new ID.
    const FrameId third{ThreadId{3}, FrameLevel{0}};
    EXPECT_EQ(static_cast<int>(third), secondId + 1);
    EXPECT_EQ(third.GetThread(), 3);
    EXPECT_EQ(third.GetLevel(), 0);
}

TEST_F(FrameIdTest, CleanupAdvancesKeyByStoredEntries)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId duplicate{ThreadId{1}, FrameLevel{0}};
    const int firstId = static_cast<int>(first);
    EXPECT_EQ(first, duplicate);

    FrameId::Cleanup();

    // The storage held one unique frame, so the next key directly follows it.
    const FrameId next{ThreadId{2}, FrameLevel{0}};
    EXPECT_EQ(static_cast<int>(next), firstId + 1);
}

TEST_F(FrameIdTest, CleanupOnEmptyStorageKeepsNextKey)
{
    const FrameId first{ThreadId{4}, FrameLevel{1}};
    const int firstId = static_cast<int>(first);

    FrameId::Cleanup();
    // A cleanup of an empty storage must not advance the key base.
    FrameId::Cleanup();

    const FrameId second{ThreadId{4}, FrameLevel{2}};
    EXPECT_EQ(static_cast<int>(second), firstId + 1);
}

TEST_F(FrameIdTest, Ordering)
{
    EXPECT_TRUE(FrameId{1} < FrameId{2});
    EXPECT_FALSE(FrameId{2} < FrameId{1});
    EXPECT_FALSE(FrameId{2} < FrameId{2});
    // The invalid frame ID (-1) is ordered before any valid frame ID.
    EXPECT_TRUE(FrameId{} < FrameId{0});

    std::vector<FrameId> ids{FrameId{2}, FrameId{}, FrameId{1}};
    std::sort(ids.begin(), ids.end());
    ASSERT_EQ(ids.size(), 3U);
    EXPECT_EQ(ids.at(0), FrameId{});
    EXPECT_EQ(ids.at(1), 1);
    EXPECT_EQ(ids.at(2), 2);
}

TEST(FrameIdTraitsTest, ConstantsAndStrongTyping)
{
    EXPECT_EQ(FrameId::maxFrameId, INT32_MAX);
    EXPECT_TRUE((std::is_constructible_v<FrameId, int>));
    EXPECT_TRUE((std::is_constructible_v<FrameId, ThreadId, FrameLevel>));
    EXPECT_FALSE((std::is_convertible_v<int, FrameId>));
    EXPECT_FALSE((std::is_convertible_v<FrameId, int>));
    EXPECT_FALSE((std::is_convertible_v<FrameId, bool>));
    EXPECT_TRUE(std::is_nothrow_default_constructible_v<FrameId>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<FrameId>);
}

// -----------------------------------------------------------------------------
// FormatSpecifier
// -----------------------------------------------------------------------------

TEST(FormatSpecifierTest, NoneIsZero)
{
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::None), 0U);
}

TEST(FormatSpecifierTest, EnumeratorsAreDistinctSingleBits)
{
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::ForceEvaluation), 1U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::DecimalInteger), 1U << 1U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::HexadecimalInteger), 1U << 2U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::Dynamic), 1U << 3U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::EvaluatesWithNoSideEffects), 1U << 4U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::StringWithNoQuotes), 1U << 5U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::DisplaysHiddenMembers), 1U << 6U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::DisplaysInRawMode), 1U << 7U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::Results), 1U << 8U);
    EXPECT_EQ(static_cast<uint16_t>(FormatSpecifier::WalkContainerMembers), 1U << 9U);
}

TEST(FormatSpecifierTest, OrCombinesFlags)
{
    const FormatSpecifier combined = FormatSpecifier::DecimalInteger | FormatSpecifier::HexadecimalInteger;
    EXPECT_EQ(static_cast<uint16_t>(combined), (1U << 1U) | (1U << 2U));
    EXPECT_EQ(combined, FormatSpecifier::HexadecimalInteger | FormatSpecifier::DecimalInteger);
    EXPECT_EQ(FormatSpecifier::Dynamic | FormatSpecifier::None, FormatSpecifier::Dynamic);
    EXPECT_EQ(FormatSpecifier::Dynamic | FormatSpecifier::Dynamic, FormatSpecifier::Dynamic);
}

TEST(FormatSpecifierTest, AndExtractsFlags)
{
    const FormatSpecifier combined =
        FormatSpecifier::Results | FormatSpecifier::DisplaysInRawMode | FormatSpecifier::WalkContainerMembers;

    EXPECT_EQ(combined & FormatSpecifier::Results, FormatSpecifier::Results);
    EXPECT_EQ(combined & FormatSpecifier::DisplaysInRawMode, FormatSpecifier::DisplaysInRawMode);
    EXPECT_EQ(combined & FormatSpecifier::WalkContainerMembers, FormatSpecifier::WalkContainerMembers);
    EXPECT_EQ(combined & FormatSpecifier::Dynamic, FormatSpecifier::None);
    EXPECT_EQ(combined & FormatSpecifier::None, FormatSpecifier::None);
    EXPECT_EQ(FormatSpecifier::Dynamic & FormatSpecifier::None, FormatSpecifier::None);
}

TEST(FormatSpecifierTest, BitwiseOperatorsAreConstexpr)
{
    constexpr FormatSpecifier combined = FormatSpecifier::ForceEvaluation | FormatSpecifier::StringWithNoQuotes;
    static_assert((combined & FormatSpecifier::ForceEvaluation) == FormatSpecifier::ForceEvaluation);
    static_assert((combined & FormatSpecifier::Dynamic) == FormatSpecifier::None);
    EXPECT_EQ(static_cast<uint16_t>(combined), (1U << 0U) | (1U << 5U));
}

// -----------------------------------------------------------------------------
// HitCondition
// -----------------------------------------------------------------------------

TEST(HitConditionTest, DefaultIsNoneWithZeroCount)
{
    const HitCondition hitCondition;
    EXPECT_EQ(hitCondition.op, HitConditionOp::None);
    EXPECT_EQ(hitCondition.n, 0U);
}

TEST(HitConditionTest, AggregateInitialization)
{
    const HitCondition hitCondition{HitConditionOp::GreaterOrEqual, 5U};
    EXPECT_EQ(hitCondition.op, HitConditionOp::GreaterOrEqual);
    EXPECT_EQ(hitCondition.n, 5U);
}

TEST(HitConditionTest, EqualityAndInequality)
{
    const HitCondition condition{HitConditionOp::EveryN, 3U};
    const HitCondition same{HitConditionOp::EveryN, 3U};
    const HitCondition differentCount{HitConditionOp::EveryN, 4U};
    const HitCondition differentOp{HitConditionOp::Equal, 3U};

    EXPECT_TRUE(condition == same);
    EXPECT_FALSE(condition != same);
    EXPECT_FALSE(condition == differentCount);
    EXPECT_TRUE(condition != differentCount);
    EXPECT_FALSE(condition == differentOp);
    EXPECT_TRUE(condition != differentOp);
}

TEST(HitConditionTest, EqualityIsConstexpr)
{
    constexpr HitCondition condition{HitConditionOp::Less, 2U};
    constexpr HitCondition same{HitConditionOp::Less, 2U};
    constexpr HitCondition differentOp{HitConditionOp::LessOrEqual, 2U};
    constexpr HitCondition differentCount{HitConditionOp::Less, 3U};
    static_assert(condition == same);
    static_assert(!(condition != same));
    static_assert(condition != differentOp);
    static_assert(condition != differentCount);
    EXPECT_TRUE(condition == same);
}

// -----------------------------------------------------------------------------
// Enumerations
// -----------------------------------------------------------------------------

TEST(EnumerationTest, UnderlyingTypesAreFixedWidth)
{
    EXPECT_TRUE((std::is_same_v<std::underlying_type_t<FormatSpecifier>, uint16_t>));
    EXPECT_TRUE((std::is_same_v<std::underlying_type_t<HitConditionOp>, uint8_t>));
    EXPECT_TRUE((std::is_same_v<std::underlying_type_t<StepType>, uint8_t>));
    EXPECT_TRUE((std::is_same_v<std::underlying_type_t<ValueKind>, uint8_t>));
}

TEST(EnumerationTest, EnumeratorsAreDistinct)
{
    EXPECT_NE(StepType::StepIn, StepType::StepOver);
    EXPECT_NE(StepType::StepIn, StepType::StepOut);
    EXPECT_NE(StepType::StepOver, StepType::StepOut);
    EXPECT_NE(ValueKind::Scope, ValueKind::Static);
    EXPECT_NE(ValueKind::Scope, ValueKind::Variable);
    EXPECT_NE(ValueKind::Static, ValueKind::Variable);
    EXPECT_NE(HitConditionOp::None, HitConditionOp::Less);
    EXPECT_NE(HitConditionOp::None, HitConditionOp::LessOrEqual);
    EXPECT_NE(HitConditionOp::None, HitConditionOp::Equal);
    EXPECT_NE(HitConditionOp::None, HitConditionOp::Greater);
    EXPECT_NE(HitConditionOp::None, HitConditionOp::GreaterOrEqual);
    EXPECT_NE(HitConditionOp::None, HitConditionOp::EveryN);
}

// -----------------------------------------------------------------------------
// Assertion checks
// -----------------------------------------------------------------------------

#if !defined(NDEBUG) && !defined(_WIN32)
// The assertion checks are compiled only in Debug builds. They are not tested on Windows: the MSVC debug
// CRT shows a modal dialog on assertion failure instead of terminating the process, which would block the test.

TEST(ThreadIdDeathTest, ZeroIdAsserts)
{
    EXPECT_DEATH(ThreadId{0}, "");
}

TEST(ThreadIdDeathTest, AllThreadsValueAsserts)
{
    EXPECT_DEATH(ThreadId{-1}, "");
}

TEST(ThreadIdDeathTest, InvalidValueConversionAsserts)
{
    EXPECT_DEATH(static_cast<void>(static_cast<int>(ThreadId::Invalid)), "");
}

TEST(FrameLevelDeathTest, LevelAboveMaxAsserts)
{
    EXPECT_DEATH(FrameLevel{static_cast<unsigned>(FrameLevel::maxFrameLevel) + 1U}, "");
}

TEST(FrameLevelDeathTest, WrappedNegativeLevelAsserts)
{
    // Casting this value to int yields a negative number, so a signed comparison would miss the overflow.
    EXPECT_DEATH(FrameLevel{static_cast<unsigned>(INT_MAX) + 1U}, "");
}

TEST(FrameLevelDeathTest, MinusOneAsserts)
{
    EXPECT_DEATH(FrameLevel{-1}, "");
}

TEST(FrameLevelDeathTest, MinusTwoAsserts)
{
    EXPECT_DEATH(FrameLevel{-2}, "");
}

TEST(FrameLevelDeathTest, InvalidValueConversionAsserts)
{
    EXPECT_DEATH(static_cast<void>(static_cast<int>(FrameLevel{})), "");
}

TEST(FrameIdDeathTest, InvalidValueConversionAsserts)
{
    EXPECT_DEATH(static_cast<void>(static_cast<int>(FrameId{})), "");
}

#endif // !defined(NDEBUG) && !defined(_WIN32)

} // unnamed namespace
