// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// types/types.h and types/types.cpp use only the standard library and the base Win32/PAL types, so these tests
// are built and run on every platform (Windows, macOS, Linux).

#include "types/types.h"
#include <algorithm>
#include <cstddef>
#include <gtest/gtest.h>
#include <thread>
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
    // The marker is not a real thread ID, but the requests that address every thread pass it in place of a thread
    // ID, so it must not be reported as invalid.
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
    EXPECT_TRUE(static_cast<bool>(threadId));
    EXPECT_EQ(static_cast<int>(threadId), 7);
    EXPECT_EQ(threadId, 7);

    // The largest DWORD value that fits into an int stays a positive thread ID.
    const ThreadId maxIntThreadId{static_cast<DWORD>(INT32_MAX)};
    EXPECT_TRUE(static_cast<bool>(maxIntThreadId));
    EXPECT_EQ(static_cast<int>(maxIntThreadId), INT32_MAX);
    EXPECT_EQ(maxIntThreadId, INT32_MAX);
}

TEST(ThreadIdTest, DwordIdAboveIntMaxIsAccepted)
{
    // Win32 thread IDs are DWORD values, so an ID above INT32_MAX is a valid thread ID even though the conversion
    // to int yields a negative value. Only 0 and -1 are reserved for the special values, so such an ID must be
    // accepted.
    const ThreadId highThreadId{static_cast<DWORD>(UINT32_MAX - 1U)};
    const ThreadId otherHighThreadId{static_cast<DWORD>(UINT32_MAX - 2U)};

    EXPECT_TRUE(static_cast<bool>(highThreadId));
    EXPECT_TRUE(static_cast<bool>(otherHighThreadId));
    // The conversion operator accepts the IDs as well: they are not the invalid value.
    EXPECT_EQ(static_cast<int>(highThreadId), -2);
    EXPECT_EQ(static_cast<int>(otherHighThreadId), -3);
    EXPECT_NE(highThreadId, otherHighThreadId);
    EXPECT_NE(highThreadId, ThreadId::AllThreads);
    EXPECT_NE(highThreadId, ThreadId::Invalid);

    // The first DWORD above INT32_MAX maps to the most negative int value: it is a valid thread ID as well.
    const ThreadId lowestThreadId{static_cast<DWORD>(INT32_MAX) + 1U};
    EXPECT_TRUE(static_cast<bool>(lowestThreadId));
    EXPECT_EQ(static_cast<int>(lowestThreadId), INT_MIN);
    EXPECT_EQ(lowestThreadId, INT_MIN);
    EXPECT_NE(lowestThreadId, ThreadId::AllThreads);
    EXPECT_NE(lowestThreadId, ThreadId::Invalid);
}

TEST(ThreadIdTest, LowestIntValueIsAccepted)
{
    // The most negative int value is a valid thread ID as well: only 0 and -1 are reserved for the special values.
    const ThreadId threadId{INT_MIN};

    EXPECT_TRUE(static_cast<bool>(threadId));
    EXPECT_EQ(threadId, INT_MIN);
    EXPECT_EQ(threadId.GetScalarValue(), INT_MIN);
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
    // A thread ID is trivially copyable, so its move construction and move assignment are the copy ones: the
    // trait checks of StrongTyping cover them, and moving a thread ID has nothing to check at runtime.
    constexpr int sourceThreadId = 11;
    constexpr int otherThreadId = 12;
    const ThreadId source{sourceThreadId};
    const ThreadId copy(source);
    EXPECT_EQ(copy, sourceThreadId);

    ThreadId assigned{otherThreadId};
    assigned = source;
    EXPECT_EQ(assigned, sourceThreadId);
}

TEST(ThreadIdTest, GetScalarValueReturnsUnderlyingValue)
{
    // GetScalarValue() reports the underlying value of both valid and invalid thread IDs: the conversion
    // operator asserts the validity, so the invalid values can only be read through this function.
    EXPECT_EQ(ThreadId::Invalid.GetScalarValue(), 0);
    EXPECT_EQ(ThreadId::AllThreads.GetScalarValue(), -1);
    EXPECT_EQ(ThreadId{42}.GetScalarValue(), 42);
}

TEST(ThreadIdTest, StrongTyping)
{
    EXPECT_TRUE((std::is_same_v<ThreadId::ScalarType, int>));
    EXPECT_TRUE((std::is_constructible_v<ThreadId, int>));
    EXPECT_FALSE((std::is_convertible_v<int, ThreadId>));
    EXPECT_FALSE((std::is_convertible_v<ThreadId, int>));
    EXPECT_TRUE((std::is_constructible_v<ThreadId, DWORD>));
    EXPECT_FALSE((std::is_convertible_v<DWORD, ThreadId>));
    // The validity check is an explicit conversion, so a thread ID is never converted to bool implicitly.
    EXPECT_FALSE((std::is_convertible_v<ThreadId, bool>));
    // The constructors only store the value, so they do not throw.
    EXPECT_TRUE((std::is_nothrow_constructible_v<ThreadId, int>));
    EXPECT_TRUE((std::is_nothrow_constructible_v<ThreadId, DWORD>));
    EXPECT_TRUE(std::is_nothrow_default_constructible_v<ThreadId>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<ThreadId>);
    EXPECT_TRUE(std::is_nothrow_copy_assignable_v<ThreadId>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<ThreadId>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<ThreadId>);
    // The ID is a plain scalar value, so the type stays trivially copyable.
    EXPECT_TRUE(std::is_trivially_copyable_v<ThreadId>);

    // The value operations are noexcept as well, so the type keeps working in a noexcept context.
    constexpr int threadIdValue = 5;
    const ThreadId threadId{threadIdValue};
    static_assert(noexcept(threadId.GetScalarValue()));
    static_assert(noexcept(static_cast<int>(threadId)));
    static_assert(noexcept(static_cast<bool>(threadId)));
    static_assert(noexcept(threadId == threadId));
    static_assert(noexcept(threadId != threadId));
    static_assert(noexcept(threadId < threadId));
    static_assert(noexcept(threadId == threadIdValue));
    static_assert(noexcept(threadId != threadIdValue));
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

    // The zero level given as an unsigned value is valid as well: only the default-constructed level is invalid.
    const FrameLevel zeroUnsigned{0U};
    EXPECT_TRUE(static_cast<bool>(zeroUnsigned));
    EXPECT_EQ(zeroUnsigned.GetScalarValue(), 0);
    EXPECT_EQ(zeroUnsigned, FrameLevel{0});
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
    EXPECT_FALSE(3 != first);
    EXPECT_TRUE(first != 4);
    EXPECT_TRUE(4 != first);
    EXPECT_TRUE(first < other);
    EXPECT_FALSE(other < first);
    EXPECT_FALSE(first < same);
    // The comparison operators read the underlying value, so two invalid levels compare as equal as well.
    EXPECT_EQ(FrameLevel{}, FrameLevel{});
    // The invalid level (-1) is ordered before any valid level.
    EXPECT_TRUE(FrameLevel{} < FrameLevel{0});
}

TEST(FrameLevelTest, CopyAndAssignment)
{
    // A frame level is trivially copyable, so its move construction and move assignment are the copy ones: the
    // trait checks of StrongTyping cover them, and moving a frame level has nothing to check at runtime.
    constexpr int sourceLevel = 11;
    constexpr int otherLevel = 12;
    const FrameLevel source{sourceLevel};
    const FrameLevel copy(source);
    EXPECT_EQ(copy, sourceLevel);

    FrameLevel assigned{otherLevel};
    assigned = source;
    EXPECT_EQ(assigned, sourceLevel);
}

TEST(FrameLevelTest, GetScalarValueReturnsUnderlyingValue)
{
    // GetScalarValue() reports the underlying value of the invalid level as well: the conversion operator
    // asserts the validity, so the invalid level can only be read through this function.
    EXPECT_EQ(FrameLevel{}.GetScalarValue(), -1);
    EXPECT_EQ(FrameLevel{0}.GetScalarValue(), 0);
    EXPECT_EQ(FrameLevel{FrameLevel::maxFrameLevel}.GetScalarValue(), FrameLevel::maxFrameLevel);
}

TEST(FrameLevelTest, StrongTyping)
{
    EXPECT_TRUE((std::is_same_v<FrameLevel::ScalarType, int>));
    EXPECT_TRUE((std::is_constructible_v<FrameLevel, int>));
    EXPECT_TRUE((std::is_constructible_v<FrameLevel, unsigned>));
    EXPECT_FALSE((std::is_convertible_v<int, FrameLevel>));
    EXPECT_FALSE((std::is_convertible_v<unsigned, FrameLevel>));
    EXPECT_FALSE((std::is_convertible_v<FrameLevel, int>));
    EXPECT_FALSE((std::is_convertible_v<FrameLevel, bool>));
    // The constructors only store the value, so they do not throw.
    EXPECT_TRUE((std::is_nothrow_constructible_v<FrameLevel, int>));
    EXPECT_TRUE((std::is_nothrow_constructible_v<FrameLevel, unsigned>));
    EXPECT_TRUE(std::is_nothrow_default_constructible_v<FrameLevel>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<FrameLevel>);
    EXPECT_TRUE(std::is_nothrow_copy_assignable_v<FrameLevel>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<FrameLevel>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<FrameLevel>);
    // The level is a plain scalar value, so the type stays trivially copyable.
    EXPECT_TRUE(std::is_trivially_copyable_v<FrameLevel>);

    // The value operations are noexcept as well, so the type keeps working in a noexcept context.
    constexpr int levelValue = 5;
    const FrameLevel level{levelValue};
    static_assert(noexcept(level.GetScalarValue()));
    static_assert(noexcept(static_cast<int>(level)));
    static_assert(noexcept(static_cast<bool>(level)));
    static_assert(noexcept(level == level));
    static_assert(noexcept(level != level));
    static_assert(noexcept(level < level));
    static_assert(noexcept(level == levelValue));
    static_assert(noexcept(level != levelValue));
}

// -----------------------------------------------------------------------------
// FrameId
// -----------------------------------------------------------------------------

// Frame IDs are backed by the process-wide KnownFrames storage, so every test starts and ends with empty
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
    // The comparison operators read the underlying value, so two invalid frame IDs compare as equal as well.
    EXPECT_EQ(frameId, FrameId{});
    EXPECT_EQ(frameId.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(frameId.GetLevel(), FrameLevel{});
}

TEST_F(FrameIdTest, InvalidIdIsNotResolvedToStoredFrame)
{
    const FrameId stored{ThreadId{1}, FrameLevel{0}};
    EXPECT_EQ(stored.GetThread(), 1);
    EXPECT_EQ(stored.GetLevel(), 0);

    // An invalid frame ID stays unresolved even though the storage holds a frame now.
    const FrameId invalid;
    EXPECT_EQ(invalid.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(invalid.GetLevel(), FrameLevel{});
    EXPECT_NE(invalid, stored);
}

TEST_F(FrameIdTest, ConstructedFromInt)
{
    // The value -1 marks an invalid frame ID: it is the value of a default-constructed frame ID.
    const FrameId invalid{-1};
    EXPECT_FALSE(static_cast<bool>(invalid));
    EXPECT_EQ(invalid, -1);
    EXPECT_EQ(invalid.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(invalid.GetLevel(), FrameLevel{});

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

    // The largest frame ID is a valid value as well: it is just not present in the storage.
    const FrameId maxFrame{FrameId::maxFrameId};
    EXPECT_TRUE(static_cast<bool>(maxFrame));
    EXPECT_EQ(maxFrame, FrameId::maxFrameId);
    EXPECT_EQ(maxFrame.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(maxFrame.GetLevel(), -1);
}

TEST_F(FrameIdTest, NegativeScalarIdIsValidButUnknown)
{
    // Only -1 marks an invalid frame ID, so any other negative value taken from the protocol is a valid ID of a
    // frame that the storage does not hold.
    const FrameId frameId{-2};
    EXPECT_TRUE(static_cast<bool>(frameId));
    EXPECT_EQ(frameId, -2);
    EXPECT_EQ(frameId.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(frameId.GetLevel(), FrameLevel{});

    // The most negative value is a valid frame ID as well: the storage does not hold it either.
    const FrameId lowestFrameId{INT_MIN};
    EXPECT_TRUE(static_cast<bool>(lowestFrameId));
    EXPECT_EQ(lowestFrameId, INT_MIN);
    EXPECT_EQ(lowestFrameId.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(lowestFrameId.GetLevel(), FrameLevel{});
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

    // The deepest level the frame level type accepts is stored as well.
    const FrameId deepest{ThreadId{3}, FrameLevel{FrameLevel::maxFrameLevel}};
    EXPECT_TRUE(static_cast<bool>(deepest));
    EXPECT_EQ(deepest.GetThread(), 3);
    EXPECT_EQ(deepest.GetLevel(), FrameLevel::maxFrameLevel);
}

TEST_F(FrameIdTest, AssignsDistinctIdsToDistinctFrames)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId second{ThreadId{1}, FrameLevel{1}};
    const FrameId third{ThreadId{2}, FrameLevel{0}};

    EXPECT_NE(first, second);
    EXPECT_NE(first, third);
    EXPECT_NE(second, third);
    // New keys are assigned as a consecutive sequence, so the IDs keep the order of creation.
    const int firstId = static_cast<int>(first);
    EXPECT_EQ(static_cast<int>(second), firstId + 1);
    EXPECT_EQ(static_cast<int>(third), firstId + 2);
    EXPECT_TRUE(first < second);
    EXPECT_TRUE(second < third);
    EXPECT_EQ(second.GetThread(), 1);
    EXPECT_EQ(second.GetLevel(), 1);
    EXPECT_EQ(third.GetThread(), 2);
    EXPECT_EQ(third.GetLevel(), 0);
}

TEST_F(FrameIdTest, StoresThreadAndLevelAsGiven)
{
    // The frame ID itself is valid even when the thread or the level is invalid: the storage keeps the values
    // the frame was created with.
    const FrameId frameId{ThreadId::Invalid, FrameLevel{}};
    EXPECT_TRUE(static_cast<bool>(frameId));
    EXPECT_EQ(frameId.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(frameId.GetLevel(), FrameLevel{});

    // The invalid level takes part in the frame identity, so a frame of the same thread with level 0 is a
    // different frame.
    const FrameId zeroLevel{ThreadId::Invalid, FrameLevel{0}};
    EXPECT_NE(frameId, zeroLevel);
    EXPECT_EQ(zeroLevel.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(zeroLevel.GetLevel(), 0);
}

TEST_F(FrameIdTest, StoresAllThreadsMarkerAsThread)
{
    // The AllThreads marker is a valid value of the thread type, so the storage keeps it as the thread of the
    // frame and reports it back instead of reporting an unknown thread.
    const FrameId frameId{ThreadId::AllThreads, FrameLevel{0}};

    EXPECT_TRUE(static_cast<bool>(frameId));
    EXPECT_EQ(frameId.GetThread(), ThreadId::AllThreads);
    // The conversion operator accepts the stored marker: the marker is not the invalid value.
    EXPECT_EQ(static_cast<int>(frameId.GetThread()), -1);
    EXPECT_EQ(frameId.GetLevel(), 0);
}

TEST_F(FrameIdTest, CopyAndAssignment)
{
    // A frame ID is trivially copyable, so its move construction and move assignment are the copy ones: they
    // keep the thread and the level of the frame and consume no key either.
    const FrameId source{ThreadId{1}, FrameLevel{2}};
    const FrameId other{ThreadId{3}, FrameLevel{4}};
    const FrameId copy(source);
    FrameId assigned(other);
    assigned = source;

    EXPECT_EQ(copy, source);
    EXPECT_EQ(copy.GetThread(), 1);
    EXPECT_EQ(copy.GetLevel(), 2);
    EXPECT_EQ(assigned, source);
    EXPECT_EQ(assigned.GetThread(), 1);
    EXPECT_EQ(assigned.GetLevel(), 2);

    // Neither the copy construction nor the copy assignment consumes a key: the storage still holds two
    // frames, so the next frame gets the key that directly follows the second one.
    const FrameId next{ThreadId{5}, FrameLevel{6}};
    EXPECT_EQ(static_cast<int>(next), static_cast<int>(other) + 1);
}

TEST_F(FrameIdTest, GetScalarValueReturnsUnderlyingValue)
{
    // GetScalarValue() reports the underlying value of the invalid frame ID as well: the conversion operator
    // asserts the validity, so the invalid value can only be read through this function.
    EXPECT_EQ(FrameId{}.GetScalarValue(), -1);
    EXPECT_EQ(FrameId{99}.GetScalarValue(), 99);

    const FrameId frameId{ThreadId{5}, FrameLevel{2}};
    EXPECT_EQ(frameId.GetScalarValue(), static_cast<int>(frameId));
}

TEST_F(FrameIdTest, LookupByScalarId)
{
    const FrameId created{ThreadId{7}, FrameLevel{3}};
    const FrameId fromInt{static_cast<int>(created)};

    EXPECT_EQ(fromInt, created);
    EXPECT_EQ(fromInt.GetThread(), 7);
    EXPECT_EQ(fromInt.GetLevel(), 3);
}

TEST_F(FrameIdTest, LookupOfUnknownIdDoesNotConsumeKey)
{
    // A lookup of a frame that the storage does not hold reports the invalid thread and the invalid level, and
    // leaves the storage untouched: the next frame gets the key that directly follows the last created frame.
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId unknown{static_cast<int>(first) + 100};

    EXPECT_EQ(unknown.GetThread(), ThreadId::Invalid);
    EXPECT_EQ(unknown.GetLevel(), FrameLevel{});

    const FrameId second{ThreadId{2}, FrameLevel{0}};
    EXPECT_EQ(static_cast<int>(second), static_cast<int>(first) + 1);
    EXPECT_EQ(second.GetThread(), 2);
    EXPECT_EQ(second.GetLevel(), 0);
}

TEST_F(FrameIdTest, StoredFramesSurviveNewFrames)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId second{ThreadId{2}, FrameLevel{1}};

    // Frames created afterwards are appended to the storage, so the IDs created earlier keep resolving to the
    // thread and the level they were created with.
    constexpr int laterFrameCount = 14;
    for (int levelIndex = 0; levelIndex < laterFrameCount; ++levelIndex)
    {
        const FrameLevel level{levelIndex + 2};
        const FrameId later{ThreadId{3}, level};
        EXPECT_EQ(later.GetThread(), 3);
        EXPECT_EQ(later.GetLevel(), level);
    }

    EXPECT_EQ(first.GetThread(), 1);
    EXPECT_EQ(first.GetLevel(), 0);
    EXPECT_EQ(second.GetThread(), 2);
    EXPECT_EQ(second.GetLevel(), 1);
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

TEST_F(FrameIdTest, DuplicateOfEarlierFrameReturnsItsId)
{
    // The storage looks through all the frames it holds, so a frame created again keeps its ID even when other
    // frames were created after it, and the repeated creation consumes no key.
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const FrameId second{ThreadId{2}, FrameLevel{0}};
    const FrameId firstAgain{ThreadId{1}, FrameLevel{0}};
    const FrameId third{ThreadId{3}, FrameLevel{0}};

    EXPECT_EQ(firstAgain, first);
    EXPECT_EQ(static_cast<int>(firstAgain), static_cast<int>(first));
    EXPECT_EQ(firstAgain.GetThread(), 1);
    EXPECT_EQ(firstAgain.GetLevel(), 0);
    EXPECT_EQ(static_cast<int>(third), static_cast<int>(second) + 1);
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

TEST_F(FrameIdTest, CleanupDoesNotReuseKeyOfDroppedFrame)
{
    const FrameId first{ThreadId{1}, FrameLevel{0}};
    const int firstId = static_cast<int>(first);

    FrameId::Cleanup();

    // A frame created again after the cleanup gets a new ID, so an ID that the client keeps from before the
    // cleanup never resolves to the new frame.
    const FrameId again{ThreadId{1}, FrameLevel{0}};
    EXPECT_EQ(static_cast<int>(again), firstId + 1);
    EXPECT_EQ(again.GetThread(), 1);
    EXPECT_EQ(again.GetLevel(), 0);
    // The ID of the dropped frame stays unknown.
    EXPECT_EQ(FrameId{firstId}.GetThread(), ThreadId::Invalid);

    // The deduplication works after the cleanup as well: creating the same frame once more returns the ID of the
    // frame that is already stored.
    const FrameId againDuplicate{ThreadId{1}, FrameLevel{0}};
    EXPECT_EQ(againDuplicate, again);
    EXPECT_EQ(static_cast<int>(againDuplicate), static_cast<int>(again));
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

TEST_F(FrameIdTest, ConcurrentCreationAssignsDistinctIds)
{
    // The key assignment is guarded by a mutex, so frames created from several threads at once still get their
    // own IDs, and every ID resolves back to the thread and the level it was created with.
    constexpr size_t threadCount = 4;
    static constexpr int framesPerThread = 128; // `static constexpr`, workaround for MSVC error C3493

    std::vector<std::vector<FrameId>> createdFrames(threadCount);
    std::vector<std::thread> threads;
    threads.reserve(threadCount);
    for (size_t threadIndex = 0; threadIndex < threadCount; ++threadIndex)
    {
        threads.emplace_back([threadIndex, &createdFrames]()
        {
            const ThreadId threadId{static_cast<int>(threadIndex) + 1};
            std::vector<FrameId> &frames = createdFrames.at(threadIndex);
            frames.reserve(static_cast<size_t>(framesPerThread));
            for (int levelIndex = 0; levelIndex < framesPerThread; ++levelIndex)
            {
                frames.emplace_back(threadId, FrameLevel{levelIndex});
            }
        });
    }
    for (std::thread &thread : threads)
    {
        thread.join();
    }

    // The frames are resolved after all threads have finished, so every lookup runs against the complete storage.
    std::vector<int> allIds;
    allIds.reserve(createdFrames.size() * static_cast<size_t>(framesPerThread));
    for (size_t threadIndex = 0; threadIndex < createdFrames.size(); ++threadIndex)
    {
        const std::vector<FrameId> &frames = createdFrames.at(threadIndex);
        ASSERT_EQ(frames.size(), static_cast<size_t>(framesPerThread));
        for (int levelIndex = 0; levelIndex < framesPerThread; ++levelIndex)
        {
            const FrameId &frame = frames.at(static_cast<size_t>(levelIndex));
            allIds.push_back(static_cast<int>(frame));
            EXPECT_EQ(frame.GetThread(), static_cast<int>(threadIndex) + 1) << "thread " << threadIndex;
            EXPECT_EQ(frame.GetLevel(), levelIndex) << "thread " << threadIndex;
        }
    }
    std::sort(allIds.begin(), allIds.end());

    // Every frame gets its own key, and the keys are assigned consecutively, so the created IDs form a
    // consecutive range of unique values.
    ASSERT_EQ(allIds.size(), threadCount * static_cast<size_t>(framesPerThread));
    for (size_t i = 1; i < allIds.size(); ++i)
    {
        EXPECT_EQ(allIds.at(i), allIds.at(i - 1) + 1) << "index " << i;
    }
}

TEST_F(FrameIdTest, ConcurrentCreationOfSameFrameReturnsSameId)
{
    // The frames are deduplicated under the same lock that assigns the keys, so frames created from several
    // threads at once resolve to a single ID per frame, and the duplicates consume no key.
    constexpr size_t threadCount = 4;
    static constexpr int framesPerThread = 64; // `static constexpr`, workaround for MSVC error C3493

    std::vector<std::vector<FrameId>> createdFrames(threadCount);
    std::vector<std::thread> threads;
    threads.reserve(threadCount);
    for (size_t threadIndex = 0; threadIndex < threadCount; ++threadIndex)
    {
        threads.emplace_back([threadIndex, &createdFrames]()
        {
            // Every thread creates the same frames, so the storage only sees concurrent duplicates.
            std::vector<FrameId> &frames = createdFrames.at(threadIndex);
            frames.reserve(static_cast<size_t>(framesPerThread));
            for (int levelIndex = 0; levelIndex < framesPerThread; ++levelIndex)
            {
                frames.emplace_back(ThreadId{1}, FrameLevel{levelIndex});
            }
        });
    }
    for (std::thread &thread : threads)
    {
        thread.join();
    }

    // The frames of the first thread must resolve to the thread and the level they were created with, and every
    // other thread must see the same ID for the same frame.
    const std::vector<FrameId> &referenceFrames = createdFrames.at(0);
    ASSERT_EQ(referenceFrames.size(), static_cast<size_t>(framesPerThread));
    for (int levelIndex = 0; levelIndex < framesPerThread; ++levelIndex)
    {
        const FrameId &frame = referenceFrames.at(static_cast<size_t>(levelIndex));
        EXPECT_EQ(frame.GetThread(), 1) << "level " << levelIndex;
        EXPECT_EQ(frame.GetLevel(), levelIndex) << "level " << levelIndex;
    }

    for (size_t threadIndex = 1; threadIndex < createdFrames.size(); ++threadIndex)
    {
        const std::vector<FrameId> &frames = createdFrames.at(threadIndex);
        ASSERT_EQ(frames.size(), static_cast<size_t>(framesPerThread));
        for (int levelIndex = 0; levelIndex < framesPerThread; ++levelIndex)
        {
            EXPECT_EQ(frames.at(static_cast<size_t>(levelIndex)), referenceFrames.at(static_cast<size_t>(levelIndex)))
                << "thread " << threadIndex << ", level " << levelIndex;
        }
    }

    // The duplicates consumed no key: the unique IDs form a consecutive range, and the next frame gets the key
    // that directly follows the last one.
    std::vector<int> uniqueIds;
    uniqueIds.reserve(referenceFrames.size());
    for (const FrameId &frame : referenceFrames)
    {
        uniqueIds.push_back(static_cast<int>(frame));
    }
    std::sort(uniqueIds.begin(), uniqueIds.end());
    ASSERT_EQ(uniqueIds.size(), static_cast<size_t>(framesPerThread));
    for (size_t i = 1; i < uniqueIds.size(); ++i)
    {
        EXPECT_EQ(uniqueIds.at(i), uniqueIds.at(i - 1) + 1) << "index " << i;
    }

    const FrameId next{ThreadId{2}, FrameLevel{0}};
    EXPECT_EQ(static_cast<int>(next), uniqueIds.back() + 1);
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
    EXPECT_TRUE((std::is_same_v<FrameId::ScalarType, int>));
    EXPECT_TRUE((std::is_constructible_v<FrameId, int>));
    EXPECT_TRUE((std::is_constructible_v<FrameId, ThreadId, FrameLevel>));
    EXPECT_FALSE((std::is_convertible_v<int, FrameId>));
    EXPECT_FALSE((std::is_convertible_v<FrameId, int>));
    EXPECT_FALSE((std::is_convertible_v<FrameId, bool>));
    // The int constructor only stores the value, so it does not throw. The thread-and-level constructor inserts the
    // frame into the process-wide storage, which can throw.
    EXPECT_TRUE((std::is_nothrow_constructible_v<FrameId, int>));
    EXPECT_FALSE((std::is_nothrow_constructible_v<FrameId, ThreadId, FrameLevel>));
    EXPECT_TRUE(std::is_nothrow_default_constructible_v<FrameId>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<FrameId>);
    EXPECT_TRUE(std::is_nothrow_copy_assignable_v<FrameId>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<FrameId>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<FrameId>);
    // The ID is a plain scalar value, so the type stays trivially copyable.
    EXPECT_TRUE(std::is_trivially_copyable_v<FrameId>);

    // The value operations are noexcept as well, so the type keeps working in a noexcept context.
    constexpr int frameIdValue = 5;
    const FrameId frameId{frameIdValue};
    static_assert(noexcept(frameId.GetScalarValue()));
    static_assert(noexcept(frameId.GetThread()));
    static_assert(noexcept(frameId.GetLevel()));
    static_assert(noexcept(static_cast<int>(frameId)));
    static_assert(noexcept(static_cast<bool>(frameId)));
    static_assert(noexcept(frameId == frameId));
    static_assert(noexcept(frameId != frameId));
    static_assert(noexcept(frameId < frameId));
    static_assert(noexcept(frameId == frameIdValue));
    static_assert(noexcept(frameId != frameIdValue));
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
    EXPECT_EQ(FormatSpecifier::None | FormatSpecifier::None, FormatSpecifier::None);

    // The operators chain: several flags combine in one expression.
    const FormatSpecifier chained =
        FormatSpecifier::ForceEvaluation | FormatSpecifier::Dynamic | FormatSpecifier::WalkContainerMembers;
    EXPECT_EQ(static_cast<uint16_t>(chained), (1U << 0U) | (1U << 3U) | (1U << 9U));
}

TEST(FormatSpecifierTest, OrCombinesAllFlags)
{
    const FormatSpecifier all = FormatSpecifier::ForceEvaluation |
                                FormatSpecifier::DecimalInteger |
                                FormatSpecifier::HexadecimalInteger |
                                FormatSpecifier::Dynamic |
                                FormatSpecifier::EvaluatesWithNoSideEffects |
                                FormatSpecifier::StringWithNoQuotes |
                                FormatSpecifier::DisplaysHiddenMembers |
                                FormatSpecifier::DisplaysInRawMode |
                                FormatSpecifier::Results |
                                FormatSpecifier::WalkContainerMembers;

    // The combination of every flag holds all of them, and the intersection with the combination extracts each
    // flag again.
    EXPECT_EQ(static_cast<uint16_t>(all), (1U << 10U) - 1U);
    EXPECT_EQ(all & all, all);
    EXPECT_EQ(all & FormatSpecifier::ForceEvaluation, FormatSpecifier::ForceEvaluation);
    EXPECT_EQ(all & FormatSpecifier::WalkContainerMembers, FormatSpecifier::WalkContainerMembers);
    EXPECT_EQ(FormatSpecifier::None & all, FormatSpecifier::None);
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
    EXPECT_EQ(FormatSpecifier::None & FormatSpecifier::None, FormatSpecifier::None);
    EXPECT_EQ(combined & combined, combined);

    // The intersection of two flag combinations keeps the flags present in both of them.
    const FormatSpecifier other =
        FormatSpecifier::Dynamic | FormatSpecifier::StringWithNoQuotes | FormatSpecifier::WalkContainerMembers;
    EXPECT_EQ(combined & other, FormatSpecifier::WalkContainerMembers);
}

TEST(FormatSpecifierTest, BitwiseOperatorsAreConstexpr)
{
    constexpr FormatSpecifier combined = FormatSpecifier::ForceEvaluation | FormatSpecifier::StringWithNoQuotes;
    static_assert((combined & FormatSpecifier::ForceEvaluation) == FormatSpecifier::ForceEvaluation);
    static_assert((combined & FormatSpecifier::Dynamic) == FormatSpecifier::None);
    // The operators are noexcept as well, so a flag combination keeps working in a noexcept context.
    static_assert(noexcept(FormatSpecifier::None | FormatSpecifier::None));
    static_assert(noexcept(FormatSpecifier::None & FormatSpecifier::None));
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
    // The default member initializers match the aggregate that spells the default out.
    const HitCondition explicitDefaults{HitConditionOp::None, 0U};
    EXPECT_EQ(hitCondition, explicitDefaults);
}

TEST(HitConditionTest, AggregateInitialization)
{
    const HitCondition hitCondition{HitConditionOp::GreaterOrEqual, 5U};
    EXPECT_EQ(hitCondition.op, HitConditionOp::GreaterOrEqual);
    EXPECT_EQ(hitCondition.n, 5U);

    // The count is a 32-bit value: the largest count the protocol accepts is stored as is.
    const HitCondition largestCount{HitConditionOp::EveryN, UINT32_MAX};
    EXPECT_EQ(largestCount.op, HitConditionOp::EveryN);
    EXPECT_EQ(largestCount.n, UINT32_MAX);
}

TEST(HitConditionTest, AggregateInitializationUsesDefaultCount)
{
    const HitCondition hitCondition{HitConditionOp::Equal};
    const HitCondition same{HitConditionOp::Equal, 0U};
    EXPECT_EQ(hitCondition.op, HitConditionOp::Equal);
    EXPECT_EQ(hitCondition.n, 0U);
    EXPECT_EQ(hitCondition, same);
}

TEST(HitConditionTest, IsTriviallyCopyableAggregate)
{
    // The hit condition is aggregate-initialized and passed around by value, so the type must stay a
    // trivially copyable aggregate.
    EXPECT_TRUE(std::is_aggregate_v<HitCondition>);
    EXPECT_TRUE(std::is_trivially_copyable_v<HitCondition>);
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
    // The operators are noexcept as well, so a hit condition keeps working in a noexcept context.
    static_assert(noexcept(condition == same));
    static_assert(noexcept(condition != differentOp));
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

// The scoped enumerations convert neither to nor from their underlying type implicitly, so a value of an enumeration
// cannot be mistaken for a plain number (and the other way around).
TEST(EnumerationTest, EnumerationsAreStronglyTyped)
{
    EXPECT_FALSE((std::is_convertible_v<FormatSpecifier, uint16_t>));
    EXPECT_FALSE((std::is_convertible_v<uint16_t, FormatSpecifier>));
    EXPECT_FALSE((std::is_convertible_v<StepType, uint8_t>));
    EXPECT_FALSE((std::is_convertible_v<uint8_t, StepType>));
    EXPECT_FALSE((std::is_convertible_v<ValueKind, uint8_t>));
    EXPECT_FALSE((std::is_convertible_v<uint8_t, ValueKind>));
    EXPECT_FALSE((std::is_convertible_v<HitConditionOp, uint8_t>));
    EXPECT_FALSE((std::is_convertible_v<uint8_t, HitConditionOp>));
}

// Every enumerator of an enumeration must have its own value, so a comparison or a switch statement can rely on
// the enumerator name alone.
template <typename Enum>
void ExpectAllDistinct(const std::vector<Enum> &values)
{
    for (size_t i = 0; i < values.size(); ++i)
    {
        for (size_t j = i + 1; j < values.size(); ++j)
        {
            EXPECT_NE(values.at(i), values.at(j)) << "indices " << i << " and " << j;
        }
    }
}

TEST(EnumerationTest, EnumeratorsAreDistinct)
{
    ExpectAllDistinct<StepType>({StepType::StepIn, StepType::StepOver, StepType::StepOut});
    ExpectAllDistinct<ValueKind>({ValueKind::Scope, ValueKind::Static, ValueKind::Variable});
    ExpectAllDistinct<HitConditionOp>({HitConditionOp::None, HitConditionOp::Less, HitConditionOp::LessOrEqual,
                                       HitConditionOp::Equal, HitConditionOp::Greater, HitConditionOp::GreaterOrEqual,
                                       HitConditionOp::EveryN});
}

// -----------------------------------------------------------------------------
// CustomScalarType
// -----------------------------------------------------------------------------

// Checks whether values of the two types can be compared with the equality operators. The custom scalar types
// compare themselves with integral scalars only, so the check tells whether a comparison is available at all.
// Both the equality and the inequality operator are checked, because the inequality operator is defined as the
// negation of the equality operator and must accept the same operands.
template <typename T, typename U, typename = void>
struct IsEqualityComparable : std::false_type
{
};

template <typename T, typename U>
struct IsEqualityComparable<T, U,
                            std::void_t<decltype(std::declval<const T &>() == std::declval<const U &>()),
                                        decltype(std::declval<const T &>() != std::declval<const U &>())>>
    : std::true_type
{
};

// Checks whether values of the two types can be compared with operator<. The custom scalar types order
// themselves against their own type only, so the check tells whether an ordering is available at all.
template <typename T, typename U, typename = void>
struct IsLessComparable : std::false_type
{
};

template <typename T, typename U>
struct IsLessComparable<T, U, std::void_t<decltype(std::declval<const T &>() < std::declval<const U &>())>>
    : std::true_type
{
};

TEST(CustomScalarTypeTest, DerivedTypesAreNotInterchangeable)
{
    // The scalar types exist to keep a thread ID, a frame level and a frame ID apart: a value of one of them
    // cannot be used to create another one.
    EXPECT_FALSE((std::is_constructible_v<ThreadId, FrameLevel>));
    EXPECT_FALSE((std::is_constructible_v<ThreadId, FrameId>));
    EXPECT_FALSE((std::is_constructible_v<FrameLevel, ThreadId>));
    EXPECT_FALSE((std::is_constructible_v<FrameLevel, FrameId>));
    EXPECT_FALSE((std::is_constructible_v<FrameId, ThreadId>));
    EXPECT_FALSE((std::is_constructible_v<FrameId, FrameLevel>));
}

TEST(CustomScalarTypeTest, DerivedTypesAreNotComparable)
{
    // A value of one scalar type is never compared with a value of another one, just as one of them cannot be
    // created from another one.
    EXPECT_FALSE((IsEqualityComparable<ThreadId, FrameLevel>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<ThreadId, FrameId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, FrameId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, FrameLevel>::value));

    // A bool and a floating-point value are not scalars that the types compare with: the conversion of the scalar
    // types to bool is an explicit validity check, and the underlying values of a thread ID, a frame level and a
    // frame ID are integral.
    EXPECT_FALSE((IsEqualityComparable<ThreadId, bool>::value));
    EXPECT_FALSE((IsEqualityComparable<bool, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, bool>::value));
    EXPECT_FALSE((IsEqualityComparable<bool, FrameLevel>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, bool>::value));
    EXPECT_FALSE((IsEqualityComparable<bool, FrameId>::value));
    EXPECT_FALSE((IsEqualityComparable<ThreadId, double>::value));
    EXPECT_FALSE((IsEqualityComparable<double, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, double>::value));
    EXPECT_FALSE((IsEqualityComparable<double, FrameLevel>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, double>::value));
    EXPECT_FALSE((IsEqualityComparable<double, FrameId>::value));

    // A pointer is not a scalar that the types compare with either: the comparison operators accept integral
    // scalars only.
    EXPECT_FALSE((IsEqualityComparable<ThreadId, const char *>::value));
    EXPECT_FALSE((IsEqualityComparable<const char *, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, const char *>::value));
    EXPECT_FALSE((IsEqualityComparable<const char *, FrameLevel>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, const char *>::value));
    EXPECT_FALSE((IsEqualityComparable<const char *, FrameId>::value));

    // A comparison with a null pointer constant stays unavailable just as well.
    EXPECT_FALSE((IsEqualityComparable<ThreadId, std::nullptr_t>::value));
    EXPECT_FALSE((IsEqualityComparable<std::nullptr_t, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, std::nullptr_t>::value));
    EXPECT_FALSE((IsEqualityComparable<std::nullptr_t, FrameLevel>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, std::nullptr_t>::value));
    EXPECT_FALSE((IsEqualityComparable<std::nullptr_t, FrameId>::value));

    // An enumerator is not a scalar that the types compare with either: a value of another enumeration cannot be
    // mixed with a thread ID, a frame level or a frame ID.
    EXPECT_FALSE((IsEqualityComparable<ThreadId, StepType>::value));
    EXPECT_FALSE((IsEqualityComparable<StepType, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<ThreadId, FormatSpecifier>::value));
    EXPECT_FALSE((IsEqualityComparable<FormatSpecifier, ThreadId>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameLevel, HitConditionOp>::value));
    EXPECT_FALSE((IsEqualityComparable<HitConditionOp, FrameLevel>::value));
    EXPECT_FALSE((IsEqualityComparable<FrameId, ValueKind>::value));
    EXPECT_FALSE((IsEqualityComparable<ValueKind, FrameId>::value));

    // A comparison of two values of the same type and a comparison with an integral scalar stay available.
    EXPECT_TRUE((IsEqualityComparable<ThreadId, ThreadId>::value));
    EXPECT_TRUE((IsEqualityComparable<FrameLevel, FrameLevel>::value));
    EXPECT_TRUE((IsEqualityComparable<FrameId, FrameId>::value));
    EXPECT_TRUE((IsEqualityComparable<ThreadId, int>::value));
    EXPECT_TRUE((IsEqualityComparable<int, ThreadId>::value));
    EXPECT_TRUE((IsEqualityComparable<FrameLevel, int>::value));
    EXPECT_TRUE((IsEqualityComparable<int, FrameLevel>::value));
    EXPECT_TRUE((IsEqualityComparable<FrameId, int>::value));
    EXPECT_TRUE((IsEqualityComparable<int, FrameId>::value));
}

// The comparison operators accept any integral scalar, not only the scalar type of the custom type: a thread ID
// or a frame level is compared against plain scalars of other widths as well.
TEST(CustomScalarTypeTest, ComparesWithAnyIntegralScalar)
{
    const ThreadId threadId{7};
    EXPECT_TRUE(threadId == static_cast<uint8_t>(7));
    EXPECT_TRUE(static_cast<uint8_t>(7) == threadId);
    EXPECT_TRUE(threadId != static_cast<uint8_t>(8));
    EXPECT_TRUE(static_cast<uint8_t>(8) != threadId);
    // A plain char is an integral scalar as well.
    EXPECT_TRUE(threadId == static_cast<char>(7));
    EXPECT_TRUE(static_cast<char>(7) == threadId);
    EXPECT_TRUE(threadId != static_cast<char>(8));
    EXPECT_TRUE(static_cast<char>(8) != threadId);
    EXPECT_TRUE(threadId == static_cast<DWORD>(7));
    EXPECT_TRUE(static_cast<int64_t>(7) == threadId);
    EXPECT_TRUE(threadId != static_cast<int64_t>(8));
    EXPECT_TRUE(static_cast<int64_t>(8) != threadId);

    const FrameLevel level{3};
    EXPECT_TRUE(level == 3U);
    EXPECT_TRUE(3U == level);
    EXPECT_TRUE(level != static_cast<int64_t>(4));
    EXPECT_TRUE(static_cast<int64_t>(4) != level);

    const FrameId frameId{9};
    EXPECT_TRUE(frameId == static_cast<uint16_t>(9));
    EXPECT_TRUE(static_cast<uint16_t>(9) == frameId);
    EXPECT_TRUE(frameId != static_cast<int64_t>(10));
    EXPECT_TRUE(static_cast<int64_t>(10) != frameId);
}

// The custom scalar types define operator< for their own type only: a value of one of them is never ordered
// against a value of another type or against a scalar.
TEST(CustomScalarTypeTest, DerivedTypesAreNotOrdered)
{
    EXPECT_FALSE((IsLessComparable<ThreadId, FrameLevel>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<ThreadId, FrameId>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, FrameId>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, FrameLevel>::value));

    EXPECT_FALSE((IsLessComparable<ThreadId, int>::value));
    EXPECT_FALSE((IsLessComparable<int, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, int>::value));
    EXPECT_FALSE((IsLessComparable<int, FrameLevel>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, int>::value));
    EXPECT_FALSE((IsLessComparable<int, FrameId>::value));

    // A bool and a floating-point value are not scalars that the types order themselves against either.
    EXPECT_FALSE((IsLessComparable<ThreadId, bool>::value));
    EXPECT_FALSE((IsLessComparable<bool, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<ThreadId, double>::value));
    EXPECT_FALSE((IsLessComparable<double, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, double>::value));
    EXPECT_FALSE((IsLessComparable<double, FrameLevel>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, double>::value));
    EXPECT_FALSE((IsLessComparable<double, FrameId>::value));

    // Neither is a pointer.
    EXPECT_FALSE((IsLessComparable<ThreadId, const char *>::value));
    EXPECT_FALSE((IsLessComparable<const char *, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, const char *>::value));
    EXPECT_FALSE((IsLessComparable<const char *, FrameLevel>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, const char *>::value));
    EXPECT_FALSE((IsLessComparable<const char *, FrameId>::value));

    // An ordering against a null pointer constant stays unavailable just as well.
    EXPECT_FALSE((IsLessComparable<ThreadId, std::nullptr_t>::value));
    EXPECT_FALSE((IsLessComparable<std::nullptr_t, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, std::nullptr_t>::value));
    EXPECT_FALSE((IsLessComparable<std::nullptr_t, FrameLevel>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, std::nullptr_t>::value));
    EXPECT_FALSE((IsLessComparable<std::nullptr_t, FrameId>::value));

    // An enumerator is not a value that the types order themselves against either.
    EXPECT_FALSE((IsLessComparable<ThreadId, StepType>::value));
    EXPECT_FALSE((IsLessComparable<StepType, ThreadId>::value));
    EXPECT_FALSE((IsLessComparable<FrameLevel, HitConditionOp>::value));
    EXPECT_FALSE((IsLessComparable<HitConditionOp, FrameLevel>::value));
    EXPECT_FALSE((IsLessComparable<FrameId, ValueKind>::value));
    EXPECT_FALSE((IsLessComparable<ValueKind, FrameId>::value));

    // An ordering of two values of the same type stays available.
    EXPECT_TRUE((IsLessComparable<ThreadId, ThreadId>::value));
    EXPECT_TRUE((IsLessComparable<FrameLevel, FrameLevel>::value));
    EXPECT_TRUE((IsLessComparable<FrameId, FrameId>::value));
}

// -----------------------------------------------------------------------------
// Assertion checks
// -----------------------------------------------------------------------------

#if !defined(NDEBUG) && !defined(_WIN32)
// The assertion checks are compiled only in the builds with assertions. They are not tested on Windows: the MSVC
// debug CRT shows a modal dialog on assertion failure instead of terminating the process, which would block the
// test.

TEST(ThreadIdDeathTest, ZeroIdAsserts)
{
    EXPECT_DEATH(ThreadId{0}, "");
}

TEST(ThreadIdDeathTest, AllThreadsValueAsserts)
{
    EXPECT_DEATH(ThreadId{-1}, "");
}

TEST(ThreadIdDeathTest, ZeroDwordIdAsserts)
{
    // The DWORD constructor checks the value through the int constructor.
    EXPECT_DEATH(ThreadId{static_cast<DWORD>(0)}, "");
}

TEST(ThreadIdDeathTest, DwordAllThreadsValueAsserts)
{
    // A DWORD value of UINT32_MAX converts to -1, which is the AllThreads marker, so the int constructor
    // rejects it. Other DWORD values above INT32_MAX are accepted, see DwordIdAboveIntMaxIsAccepted.
    EXPECT_DEATH(ThreadId{static_cast<DWORD>(UINT32_MAX)}, "");
}

TEST(ThreadIdDeathTest, InvalidValueConversionAsserts)
{
    EXPECT_DEATH(static_cast<int>(ThreadId::Invalid), "");
}

TEST(FrameLevelDeathTest, LevelAboveMaxAsserts)
{
    EXPECT_DEATH(FrameLevel{static_cast<unsigned>(FrameLevel::maxFrameLevel) + 1U}, "");
}

TEST(FrameLevelDeathTest, PositiveLevelAboveMaxAsserts)
{
    // The int constructor delegates to the unsigned constructor, so a positive value above the maximum
    // asserts as well.
    EXPECT_DEATH(FrameLevel{static_cast<int>(FrameLevel::maxFrameLevel) + 1}, "");
}

TEST(FrameLevelDeathTest, ValueAboveIntMaxAsserts)
{
    // The level is compared as an unsigned value: converted to int first, a level above INT_MAX would become a
    // negative value that the check accepts.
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

TEST(FrameLevelDeathTest, LowestIntValueAsserts)
{
    // The most negative int value converts to an unsigned value above INT_MAX, which is above the maximum level.
    EXPECT_DEATH(FrameLevel{INT_MIN}, "");
}

TEST(FrameLevelDeathTest, InvalidValueConversionAsserts)
{
    EXPECT_DEATH(static_cast<int>(FrameLevel{}), "");
}

TEST(FrameIdDeathTest, InvalidValueConversionAsserts)
{
    EXPECT_DEATH(static_cast<int>(FrameId{}), "");
}

#endif // !defined(NDEBUG) && !defined(_WIN32)

} // unnamed namespace
