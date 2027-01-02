// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/function_ref.h is header-only and uses only the standard library (no OS-specific code),
// so this file is built and run on every platform (Windows, macOS, Linux).
//
// The FunctionRefTypeTraitsTest suite checks the interface of the class at compile time: the special member
// functions, the constructors that are available and the way the signature arguments and the result of a call are
// checked. The FunctionRefTest suite checks the invocation of the callables at run time.

#include "utils/function_ref.h"
#include <functional>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>

namespace
{

using DNCDbg::FunctionRef;

// Offset that makes the double overload of Overloaded() distinguishable from the int overload.
constexpr int overloadedOffset = 1000;

int Add(int a, int b)
{
    return a + b;
}

int Twice(int value)
{
    return value * 2;
}

// The noexcept specifier is part of the function type in C++17, so this is a distinct function pointer type.
int NegateNoexcept(int value) noexcept
{
    return -value;
}

void IncrementThrough(int &value)
{
    ++value;
}

// Free function with a non-void result, used where a void signature is expected.
int IncrementAndReturn(int &value)
{
    return ++value;
}

// Free function whose result is marked [[nodiscard]]: a void signature discards it on purpose.
[[nodiscard]] int NodiscardIncrement(int &value)
{
    return ++value;
}

// Free function that returns a reference to its first parameter, so a test can check the reference result of the
// function pointer path as well.
int &PickFirst(int &first, int &)
{
    return first;
}

// Overloaded free functions: the target must be selected by an explicit cast.
int Overloaded(int value)
{
    return value;
}

int Overloaded(double value)
{
    return static_cast<int>(value) + overloadedOffset;
}

// Callable object with a const operator(): it is stored by address and invoked as const.
struct ConstFunctor
{
    int base;

    int operator()(int value) const
    {
        return base + value;
    }
};

// Callable object whose operator& returns nullptr: FunctionRef must store the address of the object itself, so it
// takes it with std::addressof().
struct AddressOverloadFunctor
{
    int base;

    int operator()(int value) const
    {
        return base + value;
    }

    const AddressOverloadFunctor *operator&() const
    {
        return nullptr;
    }
};

// Callable object that cannot be copied: FunctionRef stores only its address, so it is accepted.
struct MoveOnlyFunctor
{
    std::unique_ptr<int> stored;

    int operator()(int value) const
    {
        return *stored + value;
    }
};

// Callable object with a non-const operator(): it cannot be invoked through a const reference.
struct MutableFunctor
{
    int operator()(int value)
    {
        return value;
    }
};

// Callable object whose operator() is deleted: the object is not invocable at all, so a FunctionRef must never
// refer to it.
struct DeletedCallFunctor
{
    int operator()(int) const = delete;
};

// Callable object with both a non-const and a const operator(): FunctionRef invokes the callable as const, so the
// const overload is the one that runs.
struct ConstOverloadFunctor
{
    int operator()(int value)
    {
        return value + 1;
    }

    int operator()(int value) const
    {
        return value + 2;
    }
};

// Callable object whose operator() is noexcept: the specifier does not change the way FunctionRef invokes the
// callable, so the object is accepted like any other callable object.
struct NoexceptFunctor
{
    int operator()(int value) const noexcept
    {
        return value * 4;
    }
};

// Callable object whose operator() can be invoked only on an rvalue: FunctionRef calls the callable as a const
// lvalue, so this callable is rejected.
struct RvalueOnlyFunctor
{
    int operator()(int value) &&
    {
        return value;
    }
};

// Callable object whose result converts to int only through an explicit operator int(). The result of a call must
// convert to the result type of the signature implicitly, so this callable is rejected.
struct ExplicitResultFunctor
{
    struct Result
    {
        int value;

        explicit operator int() const
        {
            return value;
        }
    };

    Result operator()(int value) const
    {
        return Result{value};
    }
};

// Callable object with two overloads selected by the argument type.
struct OverloadedFunctor
{
    std::string operator()(int value) const
    {
        return "int:" + std::to_string(value);
    }

    std::string operator()(const std::string &value) const
    {
        return "string:" + value;
    }
};

// Callable object whose result is marked [[nodiscard]]: a void signature discards the result on purpose, so the
// reference must make the discard explicit and stay free of the diagnostic.
struct NodiscardFunctor
{
    mutable int calls = 0;

    [[nodiscard]] int operator()(int value) const
    {
        ++calls;
        return value;
    }
};

// Callable object with a mutable member: operator() is const, so FunctionRef accepts the object, while the mutable
// member still lets the callable keep its own state.
struct MutableStateFunctor
{
    mutable int calls = 0;

    int operator()(int value) const
    {
        return value + ++calls;
    }
};

// Callable object that counts its own destructions: FunctionRef does not own the callable and never copies it,
// so creating, copying or destroying the reference must never destroy it.
struct DestructionCountingFunctor
{
    int *pDestructions;

    DestructionCountingFunctor(const DestructionCountingFunctor &) = delete;
    DestructionCountingFunctor &operator=(const DestructionCountingFunctor &) = delete;
    DestructionCountingFunctor(DestructionCountingFunctor &&) = delete;
    DestructionCountingFunctor &operator=(DestructionCountingFunctor &&) = delete;

    ~DestructionCountingFunctor()
    {
        ++(*pDestructions);
    }

    int operator()(int value) const
    {
        return value + 1;
    }
};

// Value type that records the copies and the moves it goes through, so a test can check that the reference does
// not make copies of a value argument on its own.
struct CopyCountingValue
{
    int value;
    int *pCopies;
    int *pMoves;

    CopyCountingValue(int initialValue, int *pCopyCount, int *pMoveCount) noexcept
        : value(initialValue),
          pCopies(pCopyCount),
          pMoves(pMoveCount)
    {
    }

    CopyCountingValue(const CopyCountingValue &other) noexcept
        : value(other.value),
          pCopies(other.pCopies),
          pMoves(other.pMoves)
    {
        ++(*pCopies);
    }

    CopyCountingValue(CopyCountingValue &&other) noexcept
        : value(other.value),
          pCopies(other.pCopies),
          pMoves(other.pMoves)
    {
        ++(*pMoves);
    }

    CopyCountingValue &operator=(const CopyCountingValue &) = delete;
    CopyCountingValue &operator=(CopyCountingValue &&) = delete;

    ~CopyCountingValue() = default;
};

// A static member function is a plain function, unlike a pointer to a member function.
struct StaticCallable
{
    static int Triple(int value)
    {
        return value * 3;
    }
};

// A member function is not a callable object, so it needs std::mem_fn(), which adapts a pointer to a member function
// into a callable object that FunctionRef accepts.
struct MemberCallable
{
    int base;

    [[nodiscard]] int Add(int value) const
    {
        return base + value;
    }
};

// Mimics a function that takes its callback by value, so lambdas, free functions and function pointers reach the
// parameter through the implicit FunctionRef constructors.
int ApplyToValue(FunctionRef<int(int)> callable, int value)
{
    return callable(value);
}

// Mimics a function that takes its callback by const reference, the way the debugger layers declare their callbacks.
int ApplyToReference(const FunctionRef<int(int)> &callable, int value)
{
    return callable(value);
}

TEST(FunctionRefTypeTraitsTest, IsTriviallyCopyable)
{
    // The reference holds only a data pointer and an invoker, so all its special member functions are trivial.
    EXPECT_TRUE(std::is_copy_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_copy_assignable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_move_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_move_assignable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_copy_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_copy_assignable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_move_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_move_assignable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_copyable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_destructible_v<FunctionRef<void()>>);
}

TEST(FunctionRefTypeTraitsTest, CopyMoveAndSwapCannotThrow)
{
    // Copying or moving the reference only copies the two stored members, so neither can throw.
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_nothrow_copy_assignable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_nothrow_move_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_nothrow_move_assignable_v<FunctionRef<void()>>);
    // Swapping exchanges the two stored members with moves, which are copies here, so it cannot throw either.
    EXPECT_TRUE(std::is_swappable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_nothrow_swappable_v<FunctionRef<void()>>);
}

TEST(FunctionRefTypeTraitsTest, IsNotDefaultConstructible)
{
    // FunctionRef always refers to a callable, so it has no empty state.
    EXPECT_FALSE(std::is_default_constructible_v<FunctionRef<void()>>);
}

TEST(FunctionRefTypeTraitsTest, IsNotConstructibleOrAssignableFromNullptr)
{
    // The nullptr literal converts to the function pointer type, but it would create a reference without a
    // callable, so such a reference is rejected at compile time.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, std::nullptr_t>));
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<void()>, std::nullptr_t>));
    EXPECT_FALSE((std::is_convertible_v<std::nullptr_t, FunctionRef<void()>>));
    EXPECT_FALSE((std::is_assignable_v<FunctionRef<void()> &, std::nullptr_t>));
}

TEST(FunctionRefTypeTraitsTest, ExposesFunctionPointerType)
{
    // The alias of the pointer type of the signature is part of the public interface of the class.
    EXPECT_TRUE((std::is_same_v<FunctionRef<int(int, int)>::FunctionPtr, int (*)(int, int)>));
    EXPECT_TRUE((std::is_same_v<FunctionRef<void()>::FunctionPtr, void (*)()>));
}

TEST(FunctionRefTypeTraitsTest, ConstructibleFromInvocableCallables)
{
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(Add) &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(&Add)>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, const ConstFunctor &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<long(int)>, const ConstFunctor &>));
    EXPECT_TRUE((std::is_nothrow_constructible_v<FunctionRef<int(int)>, const ConstFunctor &>));
    // A callable object can be given as an rvalue as well, since the constructor binds it to a const reference.
    // Only the address is stored, so the caller has to keep the object alive for as long as the reference is used.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, ConstFunctor>));
    // A noexcept function pointer is a distinct type, but it is invocable with the parameters of the signature.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, decltype(&NegateNoexcept)>));
    // Callable objects are stored by address, so they do not need to be copyable.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, MoveOnlyFunctor &>));
    // The const and rvalue forms of a move-only callable are accepted as well, because only the address of the
    // object is stored.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, const MoveOnlyFunctor &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, MoveOnlyFunctor &&>));
    // A noexcept operator() does not affect the invocation, so the callable is accepted as well.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, const NoexceptFunctor &>));
    // std::reference_wrapper has a const operator() that calls the wrapped object as non-const, so it lets a
    // callable with a non-const operator() through.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, std::reference_wrapper<MutableFunctor>>));
    // Extra parameters with default arguments are filled in by their defaults, so a callable that declares more
    // parameters than the signature is accepted as well.
    const auto addWithDefault = [](int value, int offset = 1)
    {
        return value + offset;
    };
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, decltype(addWithDefault) &>));
    // Another FunctionRef is a callable object too, so it can be wrapped into a reference with another signature.
    // A reference of the same signature is not wrapped: the trivial copy refers to the same callable.
    EXPECT_TRUE((std::is_trivially_constructible_v<FunctionRef<int(int)>, const FunctionRef<int(int)> &>));
    EXPECT_TRUE((std::is_trivially_constructible_v<FunctionRef<int(int)>, FunctionRef<int(int)> &&>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<void(int)>, FunctionRef<int(int)> &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<long(long)>, FunctionRef<int(int)> &>));
    // Constructing only stores an address or a pointer value, so no constructor can throw.
    EXPECT_TRUE((std::is_nothrow_constructible_v<FunctionRef<long(long)>, int (*)(int)>));
    EXPECT_TRUE((std::is_nothrow_constructible_v<FunctionRef<int(int)>, decltype(&Twice)>));
}

TEST(FunctionRefTypeTraitsTest, NotConstructibleFromIncompatibleCallables)
{
    // Arity mismatch: a function with two parameters does not suit the int(int) signature.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(Add) &>));
    // The same mismatch in the other direction: a function with one parameter does not suit int(int, int).
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(Twice) &>));
    // The arity of a function pointer is checked the same way.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(&Add)>));
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(&Twice)>));
    // Non-invocable arguments.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, int>));
    // A pointer to a callable object is not itself callable, and only function pointers have a dedicated
    // constructor, so object pointers are rejected.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, const ConstFunctor *>));
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, void *>));
    // Return type that cannot be converted to the signature return type.
    const auto stringLambda = [](int)
    {
        return std::string("x");
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(stringLambda) &>));
    // The result of a call must convert to the result type of the signature implicitly, so a result that only
    // converts explicitly is rejected as well.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, const ExplicitResultFunctor &>));
    // Callables with a void result cannot provide a non-void return value.
    const auto voidLambda = [](int)
    {
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(voidLambda) &>));
    // The same holds for a function pointer with a void result.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, void (*)(int)>));
    // A FunctionRef with a void result cannot provide a non-void return value either.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, FunctionRef<void(int)> &>));
    // A callable that returns a value cannot satisfy a non-const reference result: the result of the call is a
    // temporary, and a temporary cannot be bound to the reference.
    const auto returnsValue = [](int value)
    {
        return value;
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int &(int)>, decltype(returnsValue) &>));
    // The signature arguments cannot be converted to the parameters of the callable.
    const auto stringOnly = [](const std::string &)
    {
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<void(int)>, decltype(stringOnly) &>));
    // Signature arguments that are not references are passed as rvalues, so a non-const reference parameter of
    // the callable cannot be bound to them.
    const auto takeMutableRef = [](int &)
    {
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<void(int)>, decltype(takeMutableRef) &>));
    // An rvalue reference parameter of the callable cannot be bound to an lvalue argument of the signature.
    const auto takeRvalueRef = [](std::unique_ptr<int> &&owner)
    {
        return std::move(owner);
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<void(std::unique_ptr<int> &)>, decltype(takeRvalueRef) &>));
    // A const reference argument of the signature is an lvalue as well, so it cannot be bound to the rvalue
    // reference parameter either.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<void(const std::unique_ptr<int> &)>, decltype(takeRvalueRef) &>));
    // A callable with a non-const operator() is not accepted, because FunctionRef invokes it as const.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, MutableFunctor &>));
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, const MutableFunctor &>));
    // A mutable lambda has a non-const operator() as well, so it is rejected for the same reason.
    const auto mutableLambda = [count = 0]() mutable
    {
        return ++count;
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int()>, decltype(mutableLambda) &>));
    // A deleted operator() leaves the object without a call to make, so the trait rejects it instead of failing to
    // compile inside the invocation helper.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, const DeletedCallFunctor &>));
    // A callable whose operator() is rvalue-qualified is rejected as well: FunctionRef invokes the callable
    // through a const lvalue, whether it is passed as an lvalue or as an rvalue.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, RvalueOnlyFunctor &>));
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, RvalueOnlyFunctor &&>));
    // Calling a pointer to a member function requires std::invoke semantics, which FunctionRef does not use,
    // so such pointers are rejected instead of failing to compile inside the invocation helper.
    EXPECT_FALSE(
        (std::is_constructible_v<FunctionRef<int(const ConstFunctor &, int)>, decltype(&ConstFunctor::operator())>));
    // A pointer to a member object is a member pointer as well, so it is rejected by the same rule.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(const ConstFunctor &)>, decltype(&ConstFunctor::base)>));
}

TEST(FunctionRefTypeTraitsTest, InvocableCallablesAreConvertible)
{
    // A function pointer that is invocable with the parameters of the signature and whose result converts to the
    // result type of the signature is implicitly convertible.
    EXPECT_TRUE((std::is_convertible_v<int (*)(int), FunctionRef<long(long)>>));
    EXPECT_TRUE((std::is_convertible_v<int (*)(int), FunctionRef<void(int)>>));
    EXPECT_FALSE((std::is_convertible_v<int (*)(int, int), FunctionRef<int(int)>>));
    // A void result cannot provide the value of a non-void signature.
    EXPECT_FALSE((std::is_convertible_v<void (*)(int), FunctionRef<int(int)>>));
    // A pointer to a callable object is not callable itself, so it is rejected by the same rules as on
    // construction.
    EXPECT_FALSE((std::is_convertible_v<const ConstFunctor *, FunctionRef<int(int)>>));
    // Callable objects and plain functions convert the same way, so they can be passed directly where a
    // FunctionRef is expected.
    EXPECT_TRUE((std::is_convertible_v<const ConstFunctor &, FunctionRef<int(int)>>));
    EXPECT_TRUE((std::is_convertible_v<decltype(Twice) &, FunctionRef<int(int)>>));
    EXPECT_FALSE((std::is_convertible_v<MutableFunctor &, FunctionRef<int(int)>>));
    // A FunctionRef converts to another FunctionRef when the other signature accepts the call of the first one.
    EXPECT_TRUE((std::is_convertible_v<FunctionRef<int(int)>, FunctionRef<long(long)>>));
    EXPECT_TRUE((std::is_convertible_v<FunctionRef<int(int)>, FunctionRef<void(int)>>));
    EXPECT_FALSE((std::is_convertible_v<FunctionRef<void(int)>, FunctionRef<int(int)>>));
    EXPECT_FALSE((std::is_convertible_v<FunctionRef<int(int)>, FunctionRef<int(int, int)>>));
}

TEST(FunctionRefTypeTraitsTest, IsAssignableFromInvocableCallables)
{
    // Rebinding of an existing reference goes through the same conversions as its construction.
    EXPECT_TRUE((std::is_assignable_v<FunctionRef<int(int)> &, const ConstFunctor &>));
    EXPECT_TRUE((std::is_assignable_v<FunctionRef<int(int)> &, decltype(&Twice)>));
    EXPECT_TRUE((std::is_assignable_v<FunctionRef<int(int)> &, decltype(Twice) &>));
    EXPECT_FALSE((std::is_assignable_v<FunctionRef<int(int)> &, MutableFunctor &>));
    EXPECT_FALSE((std::is_assignable_v<FunctionRef<int(int)> &, int>));
    // A reference of another signature is assigned through the same implicit conversion as on construction.
    EXPECT_TRUE((std::is_assignable_v<FunctionRef<long(long)> &, FunctionRef<int(int)> &>));
    EXPECT_FALSE((std::is_assignable_v<FunctionRef<int(int)> &, FunctionRef<void(int)> &>));
}

TEST(FunctionRefTypeTraitsTest, InvocationIsNotNoexcept)
{
    // The callable may throw, so an exception must be able to propagate through the reference. The call operator
    // is not noexcept, which the invocation traits report as well.
    EXPECT_TRUE((std::is_invocable_v<const FunctionRef<void()> &>));
    EXPECT_FALSE((std::is_nothrow_invocable_v<const FunctionRef<void()> &>));
    EXPECT_FALSE(noexcept(std::declval<const FunctionRef<void()> &>()()));
}

TEST(FunctionRefTypeTraitsTest, InvocableWithSignatureArguments)
{
    // The call operator takes exactly the arguments of the signature and returns its result type.
    EXPECT_TRUE((std::is_invocable_v<FunctionRef<int(int)>, int>));
    EXPECT_TRUE((std::is_invocable_v<const FunctionRef<int(int)> &, int>));
    EXPECT_TRUE((std::is_invocable_r_v<long, FunctionRef<int(int)>, int>));
    EXPECT_TRUE((std::is_invocable_r_v<void, FunctionRef<int(int)>, int>));
    // An argument that cannot convert to the type of the signature parameter is rejected.
    EXPECT_FALSE((std::is_invocable_v<FunctionRef<int(int)>, const std::string &>));
    // The number of arguments is fixed by the signature.
    EXPECT_FALSE((std::is_invocable_v<FunctionRef<int(int)>>));
    EXPECT_FALSE((std::is_invocable_v<FunctionRef<int(int)>, int, int>));
    // A void result cannot provide the value of a non-void one.
    EXPECT_FALSE((std::is_invocable_r_v<int, FunctionRef<void(int)>, int>));
    // A reference result is part of the signature: the call of FunctionRef<int &(int &)> returns a reference, so
    // it satisfies an int& result, while the by-value call of FunctionRef<int(int)> does not.
    EXPECT_TRUE((std::is_invocable_r_v<int &, FunctionRef<int &(int &)>, int &>));
    EXPECT_FALSE((std::is_invocable_r_v<int &, FunctionRef<int(int)>, int>));
}

TEST(FunctionRefTest, InvokesLambdaWithCapturedState)
{
    int counter = 0;
    const auto add = [&counter](int step)
    {
        counter += step;
        return counter;
    };
    const FunctionRef<int(int)> ref = add;

    EXPECT_EQ(ref(1), 1);
    EXPECT_EQ(ref(2), 3);
    EXPECT_EQ(counter, 3);
}

TEST(FunctionRefTest, InvokesConstFunctorStoredByAddress)
{
    ConstFunctor functor{1};
    const FunctionRef<int(int)> ref(functor);

    EXPECT_EQ(ref(1), 2);

    // The reference observes the current state of the callable object.
    functor.base = 2;
    EXPECT_EQ(ref(1), 3);
}

TEST(FunctionRefTest, AcceptsConstCallableObject)
{
    const ConstFunctor functor{1};
    const FunctionRef<int(int)> ref(functor);

    EXPECT_EQ(ref(1), 2);
}

TEST(FunctionRefTest, CallableWithOverloadedAddressOperatorIsStoredByAddress)
{
    const AddressOverloadFunctor functor{1};
    const FunctionRef<int(int)> ref = functor;

    // The overloaded operator& of the callable returns nullptr, so the call succeeds only if the reference
    // stores the address of the object itself.
    EXPECT_EQ(ref(1), 2);
}

TEST(FunctionRefTest, ConstOperatorCanChangeMutableMember)
{
    const MutableStateFunctor functor{};
    const FunctionRef<int(int)> ref = functor;

    // FunctionRef invokes the callable as const, so a mutable member is the way for it to keep its own state.
    EXPECT_EQ(ref(1), 2);
    EXPECT_EQ(ref(1), 3);
    EXPECT_EQ(functor.calls, 2);
}

TEST(FunctionRefTest, ReferencesOfDifferentSignaturesShareTheCallable)
{
    const MutableStateFunctor functor{};
    const FunctionRef<int(int)> direct = functor;
    const FunctionRef<long(int)> converted = functor;

    // Both references store the address of the same callable object, so its state is shared.
    EXPECT_EQ(direct(1), 2);
    EXPECT_EQ(converted(1), 3);
    EXPECT_EQ(functor.calls, 2);
}

TEST(FunctionRefTest, ConstOverloadIsSelected)
{
    ConstOverloadFunctor functor{};
    const FunctionRef<int(int)> ref = functor;

    // The callable is invoked as const, so the const overload runs, even though the object itself is not const.
    EXPECT_EQ(ref(1), 3);
    // A direct call of the same object selects the non-const overload, so the two results differ.
    EXPECT_EQ(functor(1), 2);
}

TEST(FunctionRefTest, NonConstCallableIsAcceptedThroughReferenceWrapper)
{
    // std::reference_wrapper has a const operator() that calls the wrapped object as non-const, so a callable
    // with a non-const operator() can be passed through it.
    auto count = [calls = 0]() mutable
    {
        return ++calls;
    };
    const std::reference_wrapper<decltype(count)> wrapper = count;
    const FunctionRef<int()> ref = wrapper;

    EXPECT_EQ(ref(), 1);
    EXPECT_EQ(ref(), 2);
    // The reference and the wrapper call the same lambda object, so they share its state.
    EXPECT_EQ(count(), 3);
}

TEST(FunctionRefTest, StdFunctionIsAcceptedAsCallable)
{
    // std::function owns the callable and has a const operator(), so the reference stores the address of the
    // std::function object and calls the callable through it.
    const std::function<int(int)> function = [](int value)
    {
        return value * 2;
    };
    const FunctionRef<int(int)> ref = function;

    EXPECT_EQ(ref(3), 6);
}

TEST(FunctionRefTest, CapturelessLambdaIsStoredAsCallableObject)
{
    // A lambda without captures also converts to a function pointer, but the callable object constructor is an
    // exact match while the conversion is a user-defined one, so the lambda object itself is referred to, as
    // with any other lambda.
    const auto negate = [](int value)
    {
        return -value;
    };
    const FunctionRef<int(int)> ref = negate;

    EXPECT_EQ(ref(3), -3);
}

TEST(FunctionRefTest, CapturelessMutableLambdaIsConvertedToFunctionPointer)
{
    // A mutable lambda without captures has a non-const operator(), so it cannot be called through a const
    // reference directly. The closure still converts to a function pointer, which is what makes the mutable
    // lambda usable: where the compiler declares that conversion function as const, the closure object itself
    // is stored and the call is made through the conversion (a surrogate call function), and where it does not,
    // the function pointer constructor accepts the converted pointer.
    // The lambda object is deliberately not const: MSVC in its default conformance mode declares the
    // conversion function of a mutable lambda as non-const, so only a non-const closure object can be
    // converted, and a const one is rejected before FunctionRef is involved at all.
    auto bump = [](int value) mutable // NOLINT(misc-const-correctness) - removed const - fix for MSVC error C2440
    {
        return value + 1;
    };
    const FunctionRef<int(int)> ref = bump;

    EXPECT_EQ(ref(1), 2);
}

TEST(FunctionRefTest, MoveOnlyCallableIsStoredByAddress)
{
    const MoveOnlyFunctor functor{std::make_unique<int>(1)};
    const FunctionRef<int(int)> ref = functor;

    EXPECT_EQ(ref(1), 2);
}

// The reference stores the address of the callable, so creating or copying the reference never copies it. The
// callable holds the shared counter, so every copy of the callable would increase its use count.
TEST(FunctionRefTest, DoesNotCopyTheCallable)
{
    const std::shared_ptr<int> calls = std::make_shared<int>(0);
    const auto callable = [calls](int value)
    {
        return value + ++(*calls);
    };
    const FunctionRef<int(int)> first = callable;
    const FunctionRef<int(int)> second = first;

    // The counter is owned only by the local shared pointer and by the copy that the lambda captured.
    ASSERT_EQ(calls.use_count(), 2L);
    // Both references call the same callable object and share its state.
    EXPECT_EQ(first(1), 2);
    EXPECT_EQ(second(1), 3);
    EXPECT_EQ(*calls, 2);
    EXPECT_EQ(calls.use_count(), 2L);
}

// FunctionRef is non-owning, so neither the reference nor its copies may destroy the callable.
TEST(FunctionRefTest, DoesNotOwnTheCallable)
{
    int destructions = 0;
    {
        const DestructionCountingFunctor functor{&destructions};
        const FunctionRef<int(int)> ref = functor;
        {
            const FunctionRef<int(int)> copy = ref;
            EXPECT_EQ(copy(1), 2);
        }
        // The copy is gone, but the callable is still alive, so the reference stays usable.
        EXPECT_EQ(destructions, 0);
        EXPECT_EQ(ref(1), 2);
    }
    // The callable is destroyed by its own scope only.
    EXPECT_EQ(destructions, 1);
}

TEST(FunctionRefTest, GenericLambdaIsAccepted)
{
    const auto echo = [](auto value)
    {
        return value;
    };
    const FunctionRef<int(int)> intRef = echo;
    const FunctionRef<std::string(const std::string &)> stringRef = echo;

    EXPECT_EQ(intRef(7), 7);
    EXPECT_EQ(stringRef("text"), "text");
}

TEST(FunctionRefTest, FreeFunctionByName)
{
    const FunctionRef<int(int, int)> ref(Add);

    EXPECT_EQ(ref(1, 2), 3);
}

TEST(FunctionRefTest, FreeFunctionByPointerVariable)
{
    // The FunctionPtr alias names the pointer type of the signature, so a variable of that type is a function
    // pointer of the reference and is accepted directly.
    const FunctionRef<int(int, int)>::FunctionPtr pFunction = &Add;
    const FunctionRef<int(int, int)> ref = pFunction;

    EXPECT_EQ(ref(3, -1), 2);
}

// Only the nullptr literal is rejected: the value of a function pointer is only known at run time. A reference that
// holds a null function pointer must not be called, but it is still a valid reference that can be rebound to another
// callable.
TEST(FunctionRefTest, NullFunctionPointerCanBeBoundAndRebound)
{
    int (*const pFunction)(int) = nullptr;
    FunctionRef<int(int)> ref = pFunction;
    ref = Twice;

    EXPECT_EQ(ref(4), 8);
}

TEST(FunctionRefTest, NoexceptFunctionPointerIsAccepted)
{
    const FunctionRef<int(int)> ref = NegateNoexcept;

    EXPECT_EQ(ref(2), -2);
}

TEST(FunctionRefTest, NoexceptCallableObjectIsAccepted)
{
    const NoexceptFunctor functor{};
    const FunctionRef<int(int)> ref = functor;

    EXPECT_EQ(ref(2), 8);
}

TEST(FunctionRefTest, OverloadedFunctionSelectedByCast)
{
    // The name of an overloaded function does not determine a function pointer on its own, so a cast selects the
    // overload, and the reference calls the one that the cast names.
    const FunctionRef<int(double)> doubleRef(static_cast<int (*)(double)>(Overloaded));
    const FunctionRef<int(int)> intRef(static_cast<int (*)(int)>(Overloaded));

    EXPECT_EQ(doubleRef(3.7), overloadedOffset + 3);
    EXPECT_EQ(intRef(7), 7);
}

// Pointers to member functions are rejected, but a static member function is a plain function.
TEST(FunctionRefTest, StaticMemberFunctionIsAccepted)
{
    const FunctionRef<int(int)> ref = &StaticCallable::Triple;

    EXPECT_EQ(ref(2), 6);
}

// A pointer to a member function is adapted by std::mem_fn(), whose callable object FunctionRef accepts.
TEST(FunctionRefTest, MemberFunctionPointerIsAdaptedByMemFn)
{
    const MemberCallable functor{1};
    const auto add = std::mem_fn(&MemberCallable::Add);
    const FunctionRef<int(const MemberCallable &, int)> ref = add;

    EXPECT_EQ(ref(functor, 1), 2);
}

TEST(FunctionRefTest, FunctionIsPassedWhereFunctionRefIsExpected)
{
    EXPECT_EQ(ApplyToValue(Twice, 4), 8);
    // The address of the function matches the FunctionPtr constructor directly.
    EXPECT_EQ(ApplyToValue(&Twice, 4), 8);
}

TEST(FunctionRefTest, CallableIsPassedWhereConstReferenceIsExpected)
{
    // The temporary FunctionRef that the implicit constructor creates lives until the end of the full expression,
    // which is enough for the duration of the call, the same way as for a by-value parameter.
    EXPECT_EQ(ApplyToReference(Twice, 4), 8);
    EXPECT_EQ(ApplyToReference([](int value) { return value + 1; }, 3), 4);
}

TEST(FunctionRefTest, TemporaryCallableIsValidForFullExpression)
{
    // A temporary callable passed as an argument is destroyed only at the end of the full expression,
    // so it outlives the FunctionRef that refers to it during the call.
    EXPECT_EQ(ApplyToValue([](int value) { return value + 1; }, 3), 4);
    EXPECT_EQ(ApplyToValue(ConstFunctor{1}, 2), 3);
}

TEST(FunctionRefTest, ReferenceParameterModifiesCallerObjectByFunction)
{
    int value = 1;
    const FunctionRef<void(int &)> ref(IncrementThrough);

    ref(value);
    EXPECT_EQ(value, 2);
}

TEST(FunctionRefTest, ReferenceParameterModifiesCallerObjectByLambda)
{
    int value = 3;
    const auto doubler = [](int &target)
    {
        target *= 2;
    };
    const FunctionRef<void(int &)> ref = doubler;

    ref(value);
    EXPECT_EQ(value, 6);
}

TEST(FunctionRefTest, ReturnedReferenceRefersToOriginalObject)
{
    int target = 1;
    int dummy = 0;
    const auto pick = [&target](int &) -> int &
    {
        return target;
    };
    const FunctionRef<int &(int &)> ref = pick;

    // The call returns a reference that refers to the same object as the callable's result.
    static_assert(std::is_same_v<decltype(ref(dummy)), int &>);
    int &result = ref(dummy);
    EXPECT_EQ(&result, &target);
    result = 2;
    EXPECT_EQ(target, 2);
}

TEST(FunctionRefTest, FunctionPointerReturningReferenceRefersToOriginalObject)
{
    int first = 1;
    int second = 2;
    const FunctionRef<int &(int &, int &)> ref(PickFirst);

    // The function pointer path returns the reference as well, so the result refers to the same object as the
    // result of the function.
    static_assert(std::is_same_v<decltype(ref(first, second)), int &>);
    int &result = ref(first, second);
    EXPECT_EQ(&result, &first);
    result = 3;
    EXPECT_EQ(first, 3);
}

TEST(FunctionRefTest, ReturnedReferenceIsConvertedToValue)
{
    int target = 1;
    const auto pick = [&target](int &) -> int &
    {
        return target;
    };
    const FunctionRef<int(int &)> ref = pick;

    // The callable returns a reference, while the signature takes the referred object by value, so the call
    // returns a copy that is made when it is called.
    static_assert(std::is_same_v<decltype(ref(target)), int>);
    EXPECT_EQ(ref(target), 1);
    target = 2;
    EXPECT_EQ(ref(target), 2);
}

TEST(FunctionRefTest, ValueArgumentIsCopiedFromCaller)
{
    std::string seen;
    const auto store = [&seen](std::string text)
    {
        seen = std::move(text);
    };
    const FunctionRef<void(std::string)> ref = store;

    const std::string original = "abc";
    ref(original);

    EXPECT_EQ(original, "abc");
    EXPECT_EQ(seen, "abc");
}

// A value argument is copied once, by the parameter of the call operator, and is then moved through the invoker to
// the callable, so no layer of the reference makes an additional copy of it.
TEST(FunctionRefTest, ValueArgumentIsNotCopiedByTheReference)
{
    int copies = 0;
    int moves = 0;
    const auto increment = [](CopyCountingValue argument)
    {
        return ++argument.value;
    };
    const FunctionRef<int(CopyCountingValue)> ref = increment;

    const CopyCountingValue argument(7, &copies, &moves);

    EXPECT_EQ(ref(argument), 8);
    EXPECT_EQ(copies, 1);
    // One move passes the argument to the invoker and one more passes it to the callable.
    EXPECT_EQ(moves, 2);
}

// A signature argument that is not a reference is forwarded as an rvalue, so a callable that declares the parameter
// as a const reference accepts the argument as well.
TEST(FunctionRefTest, ValueArgumentIsPassedToConstReferenceParameter)
{
    const auto takeConstRef = [](const long &value)
    {
        return static_cast<int>(value);
    };
    const FunctionRef<int(int)> ref = takeConstRef;

    EXPECT_EQ(ref(41), 41);
}

TEST(FunctionRefTest, ConstReferenceArgumentIsPassedThrough)
{
    std::string seen;
    const auto store = [&seen](const std::string &text)
    {
        seen = text;
    };
    const FunctionRef<void(const std::string &)> ref = store;

    ref(std::string("const-ref"));
    EXPECT_EQ(seen, "const-ref");
}

TEST(FunctionRefTest, ConstReferenceArgumentIsPassedToValueParameter)
{
    // The callable takes its parameter by value, so it receives its own copy and the caller object stays unchanged.
    std::string seen;
    const auto store = [&seen](std::string text)
    {
        seen = std::move(text);
    };
    const FunctionRef<void(const std::string &)> ref = store;

    const std::string original = "abc";
    ref(original);

    EXPECT_EQ(original, "abc");
    EXPECT_EQ(seen, "abc");
}

TEST(FunctionRefTest, ReferenceArgumentIsPassedToValueParameter)
{
    // The signature passes a non-const reference, but the callable takes its parameter by value, so it receives
    // its own copy and the caller object stays unchanged.
    int seen = 0;
    const auto take = [&seen](int value)
    {
        seen = ++value;
    };
    const FunctionRef<void(int &)> ref = take;

    int value = 1;
    ref(value);

    EXPECT_EQ(seen, 2);
    EXPECT_EQ(value, 1);
}

TEST(FunctionRefTest, ConstReferenceArgumentRefersToCallerObject)
{
    // A reference parameter is forwarded as is, so no temporary copy of the argument is made.
    const std::string *pSeen = nullptr;
    const auto take = [&pSeen](const std::string &text)
    {
        pSeen = &text;
    };
    const FunctionRef<void(const std::string &)> ref = take;

    const std::string original = "text";
    ref(original);
    EXPECT_EQ(pSeen, &original);
}

TEST(FunctionRefTest, RvalueReferenceParameterReceivesForwardedValue)
{
    const auto takeRvalue = [](std::unique_ptr<int> &&owner)
    {
        return std::move(owner);
    };
    const FunctionRef<std::unique_ptr<int>(std::unique_ptr<int> &&)> ref = takeRvalue;

    std::unique_ptr<int> source = std::make_unique<int>(2);
    const std::unique_ptr<int> result = ref(std::move(source));

    ASSERT_NE(result, nullptr);
    EXPECT_EQ(*result, 2);
    EXPECT_EQ(source, nullptr);
}

TEST(FunctionRefTest, RvalueReferenceParameterAcceptsValueSignatureArgument)
{
    const auto value = [](std::unique_ptr<int> &&owner)
    {
        const std::unique_ptr<int> taken = std::move(owner);
        return *taken;
    };
    const FunctionRef<int(std::unique_ptr<int>)> ref = value;

    // A signature argument that is not a reference is forwarded as an rvalue, so it binds to the rvalue
    // reference parameter of the callable.
    EXPECT_EQ(ref(std::make_unique<int>(2)), 2);
}

TEST(FunctionRefTest, MoveOnlyArgumentIsForwarded)
{
    std::unique_ptr<int> stored;
    const auto take = [&stored](std::unique_ptr<int> value)
    {
        stored = std::move(value);
    };
    const FunctionRef<void(std::unique_ptr<int>)> ref = take;

    ref(std::make_unique<int>(2));

    ASSERT_NE(stored, nullptr);
    EXPECT_EQ(*stored, 2);
}

TEST(FunctionRefTest, MoveOnlyReturnValueIsPropagated)
{
    const auto make = [](int value)
    {
        return std::make_unique<int>(value);
    };
    const FunctionRef<std::unique_ptr<int>(int)> ref = make;

    const std::unique_ptr<int> result = ref(3);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(*result, 3);
}

TEST(FunctionRefTest, SignatureArgumentIsConvertedToCallableParameter)
{
    const auto addOne = [](int value)
    {
        return value + 1;
    };
    const FunctionRef<int(long)> ref = addOne;

    EXPECT_EQ(ref(41L), 42);
}

TEST(FunctionRefTest, SignatureArgumentIsConvertedToLongCallableParameter)
{
    // The int argument of the signature converts to the long parameter of the callable.
    const auto widen = [](long value)
    {
        return static_cast<int>(value + 1);
    };
    const FunctionRef<int(int)> ref = widen;

    EXPECT_EQ(ref(41), 42);
}

TEST(FunctionRefTest, ReturnValueIsConvertedToSignatureReturnType)
{
    const auto identity = [](int value)
    {
        return value;
    };
    const FunctionRef<long(int)> ref = identity;

    static_assert(std::is_same_v<decltype(ref(0)), long>);
    EXPECT_EQ(ref(9), 9L);
}

TEST(FunctionRefTest, CallableWithDefaultArgumentReceivesTheDefault)
{
    // The callable has more parameters than the signature, so the default argument fills in the missing ones on
    // every call.
    const auto addWithDefault = [](int value, int offset = 1)
    {
        return value + offset;
    };
    const FunctionRef<int(int)> ref = addWithDefault;

    EXPECT_EQ(ref(1), 2);
    EXPECT_EQ(ref(41), 42);
}

TEST(FunctionRefTest, ZeroArgumentSignature)
{
    int calls = 0;
    const auto next = [&calls]
    {
        return ++calls;
    };
    const FunctionRef<int()> ref = next;

    EXPECT_EQ(ref(), 1);
    EXPECT_EQ(ref(), 2);
    EXPECT_EQ(calls, 2);
}

TEST(FunctionRefTest, ManyArgumentsAreForwardedInOrder)
{
    std::string order;
    const auto append = [&order](int a, int b, int c, int d)
    {
        order = std::to_string(a) + std::to_string(b) + std::to_string(c) + std::to_string(d);
    };
    const FunctionRef<void(int, int, int, int)> ref = append;

    ref(1, 2, 3, 4);
    EXPECT_EQ(order, "1234");
}

TEST(FunctionRefTest, MixedValueAndReferenceArgumentsAreForwarded)
{
    std::string trace;
    const auto append = [&trace](std::string prefix, int &counter, const std::string &suffix)
    {
        trace = std::move(prefix) + std::to_string(++counter) + suffix;
    };
    const FunctionRef<void(std::string, int &, const std::string &)> ref = append;

    int counter = 0;
    const std::string suffix = "!";
    ref("call:", counter, suffix);

    // The value argument is copied, while the reference arguments refer to the caller objects.
    EXPECT_EQ(trace, "call:1!");
    EXPECT_EQ(counter, 1);
    EXPECT_EQ(suffix, "!");
}

TEST(FunctionRefTest, ExceptionsPropagateToCaller)
{
    const auto thrower = []()
    {
        throw std::runtime_error("boom");
    };
    const FunctionRef<void()> ref = thrower;

    EXPECT_THROW(ref(), std::runtime_error);
    // The reference stays usable after an exception passed through it.
    EXPECT_THROW(ref(), std::runtime_error);
}

TEST(FunctionRefTest, VoidSignatureAcceptsCallableWithNonVoidResult)
{
    int calls = 0;
    const auto returnsInt = [&calls]()
    {
        ++calls;
        return 1;
    };
    const FunctionRef<void()> ref = returnsInt;

    // The result type is the one of the signature, not the one of the callable.
    static_assert(std::is_same_v<decltype(ref()), void>);
    ref();
    EXPECT_EQ(calls, 1);
}

TEST(FunctionRefTest, VoidSignatureWrapsNonVoidFunctionRef)
{
    int calls = 0;
    const auto returnsInt = [&calls]()
    {
        ++calls;
        return 1;
    };
    const FunctionRef<int()> inner = returnsInt;
    const FunctionRef<void()> outer = inner;

    outer();
    EXPECT_EQ(calls, 1);
}

TEST(FunctionRefTest, VoidSignatureDiscardsFunctorResult)
{
    const MutableStateFunctor functor{};
    const FunctionRef<void(int)> ref = functor;

    // The callable's result is discarded, as with std::function, but the callable still runs.
    ref(1);
    EXPECT_EQ(functor.calls, 1);
}

TEST(FunctionRefTest, VoidSignatureDiscardsMoveOnlyResult)
{
    int calls = 0;
    const auto make = [&calls](int value)
    {
        ++calls;
        return std::make_unique<int>(value);
    };
    const FunctionRef<void(int)> ref = make;

    // A result that cannot be copied is discarded as well, so no copy or move of it is required.
    ref(1);
    EXPECT_EQ(calls, 1);
}

TEST(FunctionRefTest, VoidSignatureDiscardsReferenceResult)
{
    int calls = 0;
    const auto pick = [&calls](int &target) -> int &
    {
        ++calls;
        return target;
    };
    const FunctionRef<void(int &)> ref = pick;

    // A reference result is discarded too, and the object it refers to is left unchanged by the call.
    int value = 1;
    ref(value);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(value, 1);
}

TEST(FunctionRefTest, VoidSignatureDiscardsNodiscardFunctorResult)
{
    const NodiscardFunctor functor{};
    const FunctionRef<void(int)> ref = functor;

    // The result is discarded on purpose, so a callable that marks it [[nodiscard]] is accepted without a
    // diagnostic, and the callable still runs.
    ref(1);
    EXPECT_EQ(functor.calls, 1);
}

TEST(FunctionRefTest, VoidSignatureDiscardsNodiscardFreeFunctionResult)
{
    // The result of a [[nodiscard]] free function is discarded on purpose by a void signature, both when the
    // function is passed by name and when it is passed as a function pointer.
    int value = 1;
    const FunctionRef<void(int &)> byName = NodiscardIncrement;
    byName(value);
    EXPECT_EQ(value, 2);

    int (*const pFunction)(int &) = NodiscardIncrement;
    const FunctionRef<void(int &)> byPointer = pFunction;
    byPointer(value);
    EXPECT_EQ(value, 3);
}

TEST(FunctionRefTest, VoidSignatureAcceptsFreeFunctionWithNonVoidResult)
{
    int value = 1;
    const FunctionRef<void(int &)> ref = IncrementAndReturn;

    ref(value);
    EXPECT_EQ(value, 2);
}

TEST(FunctionRefTest, VoidSignatureAcceptsFunctionPointerWithNonVoidResult)
{
    int value = 1;
    int (*const pFunction)(int &) = IncrementAndReturn;
    const FunctionRef<void(int &)> ref = pFunction;

    ref(value);
    EXPECT_EQ(value, 2);
}

TEST(FunctionRefTest, WrappingFunctionRefConvertsArgumentsAndResult)
{
    const auto multiply = [](int value)
    {
        return value * 2;
    };
    const FunctionRef<int(int)> inner = multiply;
    const FunctionRef<long(long)> outer = inner;

    EXPECT_EQ(outer(21L), 42L);
}

// The debugger callbacks take other callbacks as parameters, so a FunctionRef is part of a signature as well.
TEST(FunctionRefTest, NestedFunctionRefParameterIsInvoked)
{
    const auto twice = [](int value)
    {
        return value * 2;
    };
    const auto sum = [](const FunctionRef<int(int)> &callback)
    {
        return callback(3) + callback(4);
    };
    const FunctionRef<int(const FunctionRef<int(int)> &)> ref = sum;

    // The lambda converts into the nested parameter through the implicit constructor of FunctionRef.
    EXPECT_EQ(ref(twice), 14);

    // A reference of the same signature is passed through without a conversion.
    const FunctionRef<int(int)> doubled = twice;
    EXPECT_EQ(ref(doubled), 14);
}

TEST(FunctionRefTest, AssignmentAcceptsFunctionRefWithAnotherSignature)
{
    const auto doubleIt = [](int value)
    {
        return value * 2;
    };
    const auto tripleIt = [](int value)
    {
        return value * 3;
    };
    const FunctionRef<int(int)> doubling = doubleIt;
    const FunctionRef<int(int)> tripling = tripleIt;
    FunctionRef<long(long)> ref = doubling;
    EXPECT_EQ(ref(21L), 42L);

    // Rebinding from a reference of another signature converts the arguments and the result the same way as
    // constructing the wrapping reference does.
    ref = tripling;
    EXPECT_EQ(ref(21L), 63L);
}

TEST(FunctionRefTest, CopyRefersToSameCallable)
{
    int state = 0;
    const auto increment = [&state]
    {
        return ++state;
    };
    const FunctionRef<int()> first = increment;
    const FunctionRef<int()> second = first;

    EXPECT_EQ(first(), 1);
    EXPECT_EQ(second(), 2);
    EXPECT_EQ(state, 2);
}

// A copy of a reference refers to the callable and not to the reference it was copied from, so it stays usable
// after the original reference is gone.
TEST(FunctionRefTest, CopyStaysUsableAfterTheOriginalIsGone)
{
    int state = 0;
    const auto increment = [&state]
    {
        return ++state;
    };
    FunctionRef<int()> copy = increment;
    {
        const FunctionRef<int()> origin = increment;
        copy = origin;
    }

    EXPECT_EQ(copy(), 1);
    EXPECT_EQ(state, 1);
}

TEST(FunctionRefTest, CopyAssignmentRebindsToAnotherCallable)
{
    const ConstFunctor first{1};
    const ConstFunctor second{2};
    FunctionRef<int(int)> ref(first);
    EXPECT_EQ(ref(1), 2);

    // Rebinding from a callable object.
    ref = second;
    EXPECT_EQ(ref(1), 3);

    // Rebinding from another FunctionRef.
    const FunctionRef<int(int)> other(first);
    ref = other;
    EXPECT_EQ(ref(1), 2);

    // Rebinding from a plain function, which converts to a FunctionRef through its pointer.
    ref = Twice;
    EXPECT_EQ(ref(3), 6);

    // Rebinding from a lambda object, which has to be a named object: a temporary lambda would be destroyed at
    // the end of the assignment, leaving the reference bound to a destroyed callable.
    const auto quadruple = [](int value)
    {
        return value * 4;
    };
    ref = quadruple;
    EXPECT_EQ(ref(3), 12);
}

// Assigning a reference to itself must keep it bound to the same callable.
TEST(FunctionRefTest, SelfAssignmentKeepsTheCallable)
{
    int state = 0;
    const auto increment = [&state]
    {
        return ++state;
    };
    FunctionRef<int()> ref = increment;
    const FunctionRef<int()> &alias = ref;
    ref = alias;

    EXPECT_EQ(ref(), 1);
    EXPECT_EQ(state, 1);
}

TEST(FunctionRefTest, SwapExchangesTheCallable)
{
    const ConstFunctor first{1};
    const ConstFunctor second{2};
    FunctionRef<int(int)> left(first);
    FunctionRef<int(int)> right(second);

    std::swap(left, right);

    // Swapping exchanges the two references, so each of them is bound to the callable of the other one afterwards.
    EXPECT_EQ(left(1), 3);
    EXPECT_EQ(right(1), 2);
}

TEST(FunctionRefTest, OverloadedCallableObjectSelectedByArgumentType)
{
    const OverloadedFunctor functor{};
    const FunctionRef<std::string(int)> intRef = functor;
    const FunctionRef<std::string(const std::string &)> stringRef = functor;

    EXPECT_EQ(intRef(7), "int:7");
    EXPECT_EQ(stringRef(std::string("x")), "string:x");
}

TEST(FunctionRefTest, FunctionPointerOfCompatibleSignatureIsAccepted)
{
    // int(*)(int) is not the exact FunctionPtr type of FunctionRef<long(long)>, but the pointer is invocable
    // with long and its result converts to long.
    int (*const pFunction)(int) = Twice;
    const FunctionRef<long(long)> ref = pFunction;

    EXPECT_EQ(ref(21L), 42L);
}

TEST(FunctionRefTest, FunctionPointerWithDifferentReturnTypeIsAccepted)
{
    // long(*)(int) is not convertible to int(*)(int), but its result converts to int.
    long (*const pFunction)(int) = [](int value) -> long
    {
        return value * 3L;
    };
    const FunctionRef<int(int)> ref(pFunction);

    EXPECT_EQ(ref(4), 12);
}

} // unnamed namespace
