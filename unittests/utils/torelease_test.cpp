// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/torelease.h is header-only and uses only the standard library (no OS-specific code),
// so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/torelease.h"
#include <gtest/gtest.h>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace
{

using dncdbg::ToRelease;

// COM-like object. Release() only counts the calls and never deletes the object,
// so every test controls the lifetime of the object and can check the exact number of releases.
class FakeObject
{
  public:

    std::uint32_t Release()
    {
        ++m_releaseCount;
        return m_releaseCount;
    }

    [[nodiscard]] std::uint32_t ReleaseCount() const
    {
        return m_releaseCount;
    }

    [[nodiscard]] int Value() const
    {
        return m_value;
    }

    void SetValue(int value)
    {
        m_value = value;
    }

  private:

    std::uint32_t m_releaseCount = 0;
    int m_value = 42;
};

TEST(ToReleaseTypeTraitsTest, IsMoveOnlyAndNothrowMovable)
{
    EXPECT_FALSE(std::is_copy_constructible_v<ToRelease<FakeObject>>);
    EXPECT_FALSE(std::is_copy_assignable_v<ToRelease<FakeObject>>);
    EXPECT_TRUE(std::is_move_constructible_v<ToRelease<FakeObject>>);
    EXPECT_TRUE(std::is_move_assignable_v<ToRelease<FakeObject>>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<ToRelease<FakeObject>>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<ToRelease<FakeObject>>);
}

TEST(ToReleaseTest, DefaultConstructedHoldsNull)
{
    ToRelease<FakeObject> holder;
    EXPECT_EQ(holder.GetPtr(), nullptr);
    EXPECT_EQ(static_cast<FakeObject *>(holder), nullptr);
}

TEST(ToReleaseTest, ExplicitConstructorStoresPointerWithoutRelease)
{
    FakeObject object;
    {
        ToRelease<FakeObject> holder(&object);
        EXPECT_EQ(holder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, DestructorOfEmptyHolderDoesNothing)
{
    FakeObject object;
    {
        ToRelease<FakeObject> holder;
    }
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

TEST(ToReleaseTest, ConversionToPointerReturnsHeldPointer)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    FakeObject *const ptr = holder;
    EXPECT_EQ(ptr, &object);
}

TEST(ToReleaseTest, ArrowOperatorAccessesHeldObject)
{
    FakeObject object;
    object.SetValue(7);
    ToRelease<FakeObject> holder(&object);
    EXPECT_EQ(holder->Value(), 7);
}

TEST(ToReleaseTest, AssignPointerReleasesPreviousObject)
{
    FakeObject first;
    FakeObject second;
    {
        ToRelease<FakeObject> holder(&first);
        holder = &second;
        EXPECT_EQ(holder.GetPtr(), &second);
        EXPECT_EQ(first.ReleaseCount(), 1U);
        EXPECT_EQ(second.ReleaseCount(), 0U);
    }
    EXPECT_EQ(first.ReleaseCount(), 1U);
    EXPECT_EQ(second.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, AssignPointerToEmptyHolderDoesNotRelease)
{
    FakeObject object;
    {
        ToRelease<FakeObject> holder;
        holder = &object;
        EXPECT_EQ(holder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, AssignNullReleasesPreviousObject)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    holder = nullptr;
    EXPECT_EQ(holder.GetPtr(), nullptr);
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

// Assigning the pointer that is already held (for example, "holder = holder.GetPtr()") must keep the
// reference: the holder still owns the object, so it must not be released.
TEST(ToReleaseTest, AssignSamePointerKeepsObjectAlive)
{
    FakeObject object;
    {
        ToRelease<FakeObject> holder(&object);
        holder = holder.GetPtr();
        EXPECT_EQ(holder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
        EXPECT_EQ(holder->Value(), 42);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveConstructorTransfersOwnership)
{
    FakeObject object;
    {
        ToRelease<FakeObject> source(&object);
        ToRelease<FakeObject> target(std::move(source));
        EXPECT_EQ(target.GetPtr(), &object);
        // The moved-from state is the contract under test, so the source is intentionally read here.
        EXPECT_EQ(source.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveConstructorFromEmptyCreatesEmpty)
{
    ToRelease<FakeObject> source;
    ToRelease<FakeObject> target(std::move(source));
    EXPECT_EQ(target.GetPtr(), nullptr);
    EXPECT_EQ(source.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST(ToReleaseTest, MoveAssignmentReleasesPreviousAndTakesNew)
{
    FakeObject first;
    FakeObject second;
    {
        ToRelease<FakeObject> target(&first);
        ToRelease<FakeObject> source(&second);
        target = std::move(source);
        EXPECT_EQ(target.GetPtr(), &second);
        EXPECT_EQ(source.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
        EXPECT_EQ(first.ReleaseCount(), 1U);
        EXPECT_EQ(second.ReleaseCount(), 0U);
    }
    EXPECT_EQ(first.ReleaseCount(), 1U);
    EXPECT_EQ(second.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveAssignmentFromEmptyReleasesTarget)
{
    FakeObject object;
    ToRelease<FakeObject> target(&object);
    ToRelease<FakeObject> source;
    target = std::move(source);
    EXPECT_EQ(target.GetPtr(), nullptr);
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveAssignmentToEmptyTargetDoesNotRelease)
{
    FakeObject object;
    ToRelease<FakeObject> target;
    {
        ToRelease<FakeObject> source(&object);
        target = std::move(source);
        EXPECT_EQ(target.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

// Self-move must not release the object that the holder still owns.
TEST(ToReleaseTest, SelfMoveAssignmentKeepsObjectAlive)
{
    FakeObject object;
    {
        ToRelease<FakeObject> holder(&object);
        // A reference is used so that the self-move is not reported as a compile-time error.
        ToRelease<FakeObject> &alias = holder;
        holder = std::move(alias);
        EXPECT_EQ(holder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
        EXPECT_EQ(holder->Value(), 42);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, SelfMoveAssignmentOfEmptyStaysEmpty)
{
    ToRelease<FakeObject> holder;
    ToRelease<FakeObject> &alias = holder;
    holder = std::move(alias);
    EXPECT_EQ(holder.GetPtr(), nullptr);
}

TEST(ToReleaseTest, GetPtrReturnsHeldPointer)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    EXPECT_EQ(holder.GetPtr(), &object);
}

TEST(ToReleaseTest, DetachReturnsPointerWithoutRelease)
{
    FakeObject object;
    FakeObject *detached = nullptr;
    {
        ToRelease<FakeObject> holder(&object);
        detached = holder.Detach();
        EXPECT_EQ(holder.GetPtr(), nullptr);
    }
    EXPECT_EQ(detached, &object);
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

TEST(ToReleaseTest, DetachOnEmptyReturnsNull)
{
    ToRelease<FakeObject> holder;
    EXPECT_EQ(holder.Detach(), nullptr);
}

TEST(ToReleaseTest, FreeReleasesObjectAndClearsHolder)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    holder.Free();
    EXPECT_EQ(holder.GetPtr(), nullptr);
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, FreeTwiceReleasesOnlyOnce)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    holder.Free();
    holder.Free();
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, FreeOnEmptyDoesNothing)
{
    ToRelease<FakeObject> holder;
    holder.Free();
    EXPECT_EQ(holder.GetPtr(), nullptr);
}

TEST(ToReleaseTest, GetRefWritesIntoEmptyHolder)
{
    FakeObject object;
    ToRelease<FakeObject> holder;
    *holder.GetRef() = &object;
    EXPECT_EQ(holder.GetPtr(), &object);
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

TEST(ToReleaseTest, GetRefReturnsAddressOfHeldStorage)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    // GetRef() has no assertion, so it is valid on a holder that already contains an object.
    EXPECT_EQ(*holder.GetRef(), &object);
}

TEST(ToReleaseTest, AddressOfOnEmptyHolderWritesIntoHolder)
{
    FakeObject object;
    ToRelease<FakeObject> holder;
    FakeObject **storage = &holder;
    EXPECT_EQ(*storage, nullptr);
    *storage = &object;
    EXPECT_EQ(holder.GetPtr(), &object);
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

#if !defined(NDEBUG) && !defined(_WIN32)
// The assertion checks are compiled only in Debug builds. They are not tested on Windows: the MSVC debug
// CRT shows a modal dialog on assertion failure instead of terminating the process, which would block the test.

TEST(ToReleaseDeathTest, ArrowOperatorOnEmptyHolderAsserts)
{
    ToRelease<FakeObject> holder;
    EXPECT_DEATH(static_cast<void>(holder->Value()), "");
}

TEST(ToReleaseDeathTest, AddressOfOnHoldingObjectAsserts)
{
    FakeObject object;
    ToRelease<FakeObject> holder(&object);
    EXPECT_DEATH(static_cast<void>(&holder), "");
}

#endif // !defined(NDEBUG) && !defined(_WIN32)

} // unnamed namespace
