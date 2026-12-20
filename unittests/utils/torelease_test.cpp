// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/torelease.h is header-only and uses only the standard library (no OS-specific code),
// so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/torelease.h"
#include <cstdint>
#include <gtest/gtest.h>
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

    uint32_t Release()
    {
        ++m_releaseCount;
        return m_releaseCount;
    }

    [[nodiscard]] uint32_t ReleaseCount() const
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

    uint32_t m_releaseCount = 0;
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
    ToRelease<FakeObject> trHolder;
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
    EXPECT_EQ(static_cast<FakeObject *>(trHolder), nullptr);
}

TEST(ToReleaseTest, ExplicitConstructorStoresPointerWithoutRelease)
{
    FakeObject object;
    {
        ToRelease<FakeObject> trHolder(&object);
        EXPECT_EQ(trHolder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, DestructorOfEmptyHolderDoesNothing)
{
    FakeObject object;
    {
        ToRelease<FakeObject> trHolder;
    }
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

TEST(ToReleaseTest, ConversionToPointerReturnsHeldPointer)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    FakeObject *const pObject = trHolder;
    EXPECT_EQ(pObject, &object);
}

TEST(ToReleaseTest, ArrowOperatorAccessesHeldObject)
{
    FakeObject object;
    object.SetValue(7);
    ToRelease<FakeObject> trHolder(&object);
    EXPECT_EQ(trHolder->Value(), 7);
}

TEST(ToReleaseTest, AssignPointerReleasesPreviousObject)
{
    FakeObject first;
    FakeObject second;
    {
        ToRelease<FakeObject> trHolder(&first);
        trHolder = &second;
        EXPECT_EQ(trHolder.GetPtr(), &second);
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
        ToRelease<FakeObject> trHolder;
        trHolder = &object;
        EXPECT_EQ(trHolder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, AssignNullReleasesPreviousObject)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    trHolder = nullptr;
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

// Assigning the pointer that is already held (for example, "trHolder = trHolder.GetPtr()") must keep the
// object alive: the holder still owns it, so it must not be released.
TEST(ToReleaseTest, AssignSamePointerKeepsObjectAlive)
{
    FakeObject object;
    {
        ToRelease<FakeObject> trHolder(&object);
        trHolder = trHolder.GetPtr();
        EXPECT_EQ(trHolder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
        EXPECT_EQ(trHolder->Value(), 42);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveConstructorTransfersOwnership)
{
    FakeObject object;
    {
        ToRelease<FakeObject> trSource(&object);
        ToRelease<FakeObject> trTarget(std::move(trSource));
        EXPECT_EQ(trTarget.GetPtr(), &object);
        // The moved-from state is the contract under test, so trSource is intentionally read here.
        EXPECT_EQ(trSource.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveConstructorFromEmptyCreatesEmpty)
{
    ToRelease<FakeObject> trSource;
    ToRelease<FakeObject> trTarget(std::move(trSource));
    EXPECT_EQ(trTarget.GetPtr(), nullptr);
    EXPECT_EQ(trSource.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
}

TEST(ToReleaseTest, MoveAssignmentReleasesPreviousAndTakesNew)
{
    FakeObject first;
    FakeObject second;
    {
        ToRelease<FakeObject> trTarget(&first);
        ToRelease<FakeObject> trSource(&second);
        trTarget = std::move(trSource);
        EXPECT_EQ(trTarget.GetPtr(), &second);
        EXPECT_EQ(trSource.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
        EXPECT_EQ(first.ReleaseCount(), 1U);
        EXPECT_EQ(second.ReleaseCount(), 0U);
    }
    EXPECT_EQ(first.ReleaseCount(), 1U);
    EXPECT_EQ(second.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveAssignmentFromEmptyReleasesTarget)
{
    FakeObject object;
    ToRelease<FakeObject> trTarget(&object);
    ToRelease<FakeObject> trSource;
    trTarget = std::move(trSource);
    EXPECT_EQ(trTarget.GetPtr(), nullptr);
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveAssignmentToEmptyTargetDoesNotRelease)
{
    FakeObject object;
    ToRelease<FakeObject> trTarget;
    {
        ToRelease<FakeObject> trSource(&object);
        trTarget = std::move(trSource);
        EXPECT_EQ(trTarget.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

// Self-move must not release the object that the holder still owns.
TEST(ToReleaseTest, SelfMoveAssignmentKeepsObjectAlive)
{
    FakeObject object;
    {
        ToRelease<FakeObject> trHolder(&object);
        // A reference is used so that the self-move is not reported as a compiler warning.
        ToRelease<FakeObject> &alias = trHolder;
        trHolder = std::move(alias);
        EXPECT_EQ(trHolder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
        EXPECT_EQ(trHolder->Value(), 42);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, SelfMoveAssignmentOfEmptyStaysEmpty)
{
    ToRelease<FakeObject> trHolder;
    ToRelease<FakeObject> &alias = trHolder;
    trHolder = std::move(alias);
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
}

TEST(ToReleaseTest, GetPtrReturnsHeldPointer)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    EXPECT_EQ(trHolder.GetPtr(), &object);
}

TEST(ToReleaseTest, DetachReturnsPointerWithoutRelease)
{
    FakeObject object;
    FakeObject *pDetached = nullptr;
    {
        ToRelease<FakeObject> trHolder(&object);
        pDetached = trHolder.Detach();
        EXPECT_EQ(trHolder.GetPtr(), nullptr);
    }
    EXPECT_EQ(pDetached, &object);
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

TEST(ToReleaseTest, DetachOnEmptyReturnsNull)
{
    ToRelease<FakeObject> trHolder;
    EXPECT_EQ(trHolder.Detach(), nullptr);
}

TEST(ToReleaseTest, FreeReleasesObjectAndClearsHolder)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    trHolder.Free();
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, FreeTwiceReleasesOnlyOnce)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    trHolder.Free();
    trHolder.Free();
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, FreeOnEmptyDoesNothing)
{
    ToRelease<FakeObject> trHolder;
    trHolder.Free();
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
}

TEST(ToReleaseTest, GetRefWritesIntoEmptyHolder)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder;
    *trHolder.GetRef() = &object;
    EXPECT_EQ(trHolder.GetPtr(), &object);
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

TEST(ToReleaseTest, GetRefReturnsAddressOfHeldStorage)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    // GetRef() has no assertion, so it is valid on a holder that already contains an object.
    EXPECT_EQ(*trHolder.GetRef(), &object);
}

TEST(ToReleaseTest, AddressOfOnEmptyHolderWritesIntoHolder)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder;
    FakeObject **ppStorage = &trHolder;
    EXPECT_EQ(*ppStorage, nullptr);
    *ppStorage = &object;
    EXPECT_EQ(trHolder.GetPtr(), &object);
    EXPECT_EQ(object.ReleaseCount(), 0U);
}

#if !defined(NDEBUG) && !defined(_WIN32)
// The assertion checks are compiled only in Debug builds. They are not tested on Windows: the MSVC debug
// CRT shows a modal dialog on assertion failure instead of terminating the process, which would block the test.

TEST(ToReleaseDeathTest, ArrowOperatorOnEmptyHolderAsserts)
{
    ToRelease<FakeObject> trHolder;
    EXPECT_DEATH(static_cast<void>(trHolder->Value()), "");
}

TEST(ToReleaseDeathTest, AddressOfOnHoldingObjectAsserts)
{
    FakeObject object;
    ToRelease<FakeObject> trHolder(&object);
    EXPECT_DEATH(static_cast<void>(&trHolder), "");
}

#endif // !defined(NDEBUG) && !defined(_WIN32)

} // unnamed namespace
