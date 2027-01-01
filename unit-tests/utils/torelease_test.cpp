// Copyright (c) 2026-2027 Mikhail Kurinnoi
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

using DNCDbg::ToRelease;

// Values stored in FakeObject. Tests read them through a holder to check that the holder refers to the original
// object, not a copy.
constexpr int defaultValue = 42;
constexpr int updatedValue = 7;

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
    int m_value = defaultValue;
};

// COM-like interface and an interface that derives from it. The debugger interfaces convert to each other by
// QueryInterface() only, so holders of different interfaces must never take over each other's pointer.
class FakeInterface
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

  private:

    uint32_t m_releaseCount = 0;
};

// An interface that derives from FakeInterface, so its pointer converts to the base interface implicitly.
class FakeDerivedInterface : public FakeInterface
{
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

TEST(ToReleaseTypeTraitsTest, PointerConstructorIsExplicit)
{
    // Taking ownership must be explicit, so a raw pointer never turns into a holder implicitly.
    EXPECT_TRUE((std::is_constructible_v<ToRelease<FakeObject>, FakeObject *>));
    EXPECT_FALSE((std::is_convertible_v<FakeObject *, ToRelease<FakeObject>>));
}

// A holder of one interface never takes over the pointer of a holder of another interface, not even of the interface
// that it converts to: the interfaces of the debugger API are converted by QueryInterface() only, which takes a
// reference of its own. A holder would otherwise assign the pointer through the conversion operator without
// detaching the source, so both holders would keep the object and release it twice.
TEST(ToReleaseTypeTraitsTest, HoldersOfDifferentTypesDoNotConvert)
{
    EXPECT_FALSE((std::is_constructible_v<ToRelease<FakeInterface>, ToRelease<FakeDerivedInterface> &&>));
    EXPECT_FALSE((std::is_assignable_v<ToRelease<FakeInterface> &, ToRelease<FakeDerivedInterface> &&>));
    EXPECT_FALSE((std::is_constructible_v<ToRelease<FakeInterface>, ToRelease<FakeDerivedInterface> &>));
    EXPECT_FALSE((std::is_assignable_v<ToRelease<FakeInterface> &, ToRelease<FakeDerivedInterface> &>));
    EXPECT_FALSE((std::is_constructible_v<ToRelease<FakeDerivedInterface>, ToRelease<FakeInterface> &&>));
    EXPECT_FALSE((std::is_assignable_v<ToRelease<FakeDerivedInterface> &, ToRelease<FakeInterface> &&>));
    EXPECT_FALSE((std::is_constructible_v<ToRelease<FakeObject>, ToRelease<FakeInterface> &&>));
    EXPECT_FALSE((std::is_assignable_v<ToRelease<FakeObject> &, ToRelease<FakeInterface> &&>));
}

TEST(ToReleaseTest, DefaultConstructedHoldsNull)
{
    const ToRelease<FakeObject> trHolder;
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
    EXPECT_EQ(static_cast<FakeObject *>(trHolder), nullptr);
}

// The header documents that the holder can be used in boolean contexts the same way as a raw COM pointer.
TEST(ToReleaseTest, BooleanConversionReflectsHeldPointer)
{
    FakeObject object;
    const ToRelease<FakeObject> trEmpty;
    const ToRelease<FakeObject> trHolder(&object);
    EXPECT_FALSE(trEmpty);
    EXPECT_TRUE(trHolder);
    EXPECT_FALSE(!trHolder);
    EXPECT_TRUE(trEmpty == nullptr);
    EXPECT_TRUE(trHolder != nullptr);
}

TEST(ToReleaseTest, ExplicitConstructorStoresPointerWithoutRelease)
{
    FakeObject object;
    {
        const ToRelease<FakeObject> trHolder(&object);
        EXPECT_EQ(trHolder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, DestructorOfEmptyHolderIsNoOp)
{
    // An empty holder owns nothing: its destructor must not dereference the null pointer.
    const ToRelease<FakeObject> trHolder;
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
}

TEST(ToReleaseTest, ConversionToPointerReturnsHeldPointer)
{
    FakeObject object;
    const ToRelease<FakeObject> trHolder(&object);
    FakeObject *const pObject = trHolder;
    EXPECT_EQ(pObject, &object);
}

TEST(ToReleaseTest, ArrowOperatorAccessesHeldObject)
{
    FakeObject object;
    object.SetValue(updatedValue);
    const ToRelease<FakeObject> trHolder(&object);
    EXPECT_EQ(trHolder->Value(), updatedValue);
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
        EXPECT_EQ(trHolder->Value(), defaultValue);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveConstructorTransfersOwnership)
{
    FakeObject object;
    {
        ToRelease<FakeObject> trSource(&object);
        const ToRelease<FakeObject> trTarget(std::move(trSource));
        EXPECT_EQ(trTarget.GetPtr(), &object);
        // The moved-from state is the contract under test, so trSource is intentionally read here.
        EXPECT_EQ(trSource.GetPtr(), nullptr); // NOLINT(clang-analyzer-cplusplus.Move)
        EXPECT_EQ(object.ReleaseCount(), 0U);
    }
    // The single release comes from the target, so the moved-from source was left empty.
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

// The moved-from holder must not keep the pointer: assigning a new pointer to it must not release the moved object.
TEST(ToReleaseTest, MoveConstructorLeavesSourceEmpty)
{
    FakeObject first;
    FakeObject second;
    {
        ToRelease<FakeObject> trSource(&first);
        const ToRelease<FakeObject> trTarget(std::move(trSource));
        // Reassigning the source is a check that it is empty: a pointer that is still held would be released here.
        trSource = &second;
        EXPECT_EQ(trSource.GetPtr(), &second);
        EXPECT_EQ(first.ReleaseCount(), 0U);
        EXPECT_EQ(second.ReleaseCount(), 0U);
    }
    EXPECT_EQ(first.ReleaseCount(), 1U);
    EXPECT_EQ(second.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, MoveConstructorFromEmptyCreatesEmpty)
{
    ToRelease<FakeObject> trSource;
    const ToRelease<FakeObject> trTarget(std::move(trSource));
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
    // The second object is released by the target only, so the moved-from source was left empty.
    EXPECT_EQ(first.ReleaseCount(), 1U);
    EXPECT_EQ(second.ReleaseCount(), 1U);
}

// The moved-from holder must not keep the pointer: assigning a new pointer to it must not release the moved object.
TEST(ToReleaseTest, MoveAssignmentLeavesSourceEmpty)
{
    FakeObject first;
    FakeObject second;
    {
        ToRelease<FakeObject> trTarget;
        ToRelease<FakeObject> trSource(&second);
        trTarget = std::move(trSource);
        // Reassigning the source is a check that it is empty: a pointer that is still held would be released here.
        trSource = &first;
        EXPECT_EQ(trSource.GetPtr(), &first);
        EXPECT_EQ(first.ReleaseCount(), 0U);
        EXPECT_EQ(second.ReleaseCount(), 0U);
    }
    EXPECT_EQ(first.ReleaseCount(), 1U);
    EXPECT_EQ(second.ReleaseCount(), 1U);
}

// Both assignment operators return a reference to the holder, so the calls can be chained.
TEST(ToReleaseTest, AssignmentOperatorsReturnReferenceToHolder)
{
    FakeObject first;
    FakeObject second;
    ToRelease<FakeObject> trTarget;
    EXPECT_EQ((trTarget = &first).GetPtr(), &first);
    ToRelease<FakeObject> trSource(&second);
    EXPECT_EQ((trTarget = std::move(trSource)).GetPtr(), &second);
    EXPECT_EQ(first.ReleaseCount(), 1U);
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
        ToRelease<FakeObject> &trAlias = trHolder;
        trHolder = std::move(trAlias);
        EXPECT_EQ(trHolder.GetPtr(), &object);
        EXPECT_EQ(object.ReleaseCount(), 0U);
        EXPECT_EQ(trHolder->Value(), defaultValue);
    }
    EXPECT_EQ(object.ReleaseCount(), 1U);
}

TEST(ToReleaseTest, SelfMoveAssignmentOfEmptyStaysEmpty)
{
    ToRelease<FakeObject> trHolder;
    ToRelease<FakeObject> &trAlias = trHolder;
    trHolder = std::move(trAlias);
    EXPECT_EQ(trHolder.GetPtr(), nullptr);
}

TEST(ToReleaseTest, GetPtrReturnsHeldPointer)
{
    FakeObject object;
    const ToRelease<FakeObject> trHolder(&object);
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
    FakeObject other;
    ToRelease<FakeObject> trHolder(&object);
    // GetRef() has no assertion, so it is valid on a holder that already contains an object.
    EXPECT_EQ(*trHolder.GetRef(), &object);
    // Writing through GetRef() replaces the stored pointer directly and loses the previous object:
    // this is the reason operator&() asserts that the holder is empty.
    *trHolder.GetRef() = &other;
    EXPECT_EQ(trHolder.GetPtr(), &other);
    EXPECT_EQ(object.ReleaseCount(), 0U);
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
    EXPECT_DEATH(&trHolder, "");
}

#endif // !defined(NDEBUG) && !defined(_WIN32)

} // unnamed namespace
