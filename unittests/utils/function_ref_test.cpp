// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/function_ref.h is header-only and uses only the standard library (no OS-specific code),
// so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/function_ref.h"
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

// Callable object that cannot be copied: FunctionRef stores only its address, so it is accepted.
struct MoveOnlyFunctor
{
    std::unique_ptr<int> base;

    int operator()(int value) const
    {
        return *base + value;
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

// Helper that takes the reference by value, so it accepts lambdas, functions and function pointers.
int ApplyToValue(FunctionRef<int(int)> callable, int value)
{
    return callable(value);
}

TEST(FunctionRefTypeTraitsTest, IsCopyableTriviallyCopyableAndNothrow)
{
    EXPECT_TRUE(std::is_copy_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_copy_assignable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_trivially_copyable_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_nothrow_copy_constructible_v<FunctionRef<void()>>);
    EXPECT_TRUE(std::is_nothrow_copy_assignable_v<FunctionRef<void()>>);
}

TEST(FunctionRefTypeTraitsTest, IsNotDefaultConstructible)
{
    // FunctionRef always refers to a callable, so it has no empty state.
    EXPECT_FALSE(std::is_default_constructible_v<FunctionRef<void()>>);
}

TEST(FunctionRefTypeTraitsTest, ConstructibleFromInvocableCallables)
{
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(Add) &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(&Add)>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, const ConstFunctor &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<long(int)>, const ConstFunctor &>));
    EXPECT_TRUE((std::is_nothrow_constructible_v<FunctionRef<int(int)>, const ConstFunctor &>));
    // Callable objects are stored by address, so they do not need to be copyable.
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, MoveOnlyFunctor &>));
}

TEST(FunctionRefTypeTraitsTest, NotConstructibleFromIncompatibleCallables)
{
    // Arity mismatch: a function with two parameters does not suit the int(int) signature.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(Add) &>));
    // Non-invocable arguments.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, int>));
    // A pointer to a callable object is not callable itself, and only function pointers have a dedicated
    // constructor, so object pointers are rejected.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, const ConstFunctor *>));
    // Return type that cannot be converted to the signature return type.
    const auto stringLambda = [](int)
    {
        return std::string("x");
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(stringLambda) &>));
    // Callables with a void result cannot provide a non-void return value.
    const auto voidLambda = [](int)
    {
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(voidLambda) &>));
    // A callable with a non-const operator() is not accepted, because FunctionRef invokes it as const.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, MutableFunctor &>));
    // Calling a pointer to a member function requires std::invoke semantics, which FunctionRef does not use,
    // so such pointers are rejected instead of failing to compile inside the invocation helper.
    EXPECT_FALSE(
        (std::is_constructible_v<FunctionRef<int(const ConstFunctor &, int)>, decltype(&ConstFunctor::operator())>));
}

TEST(FunctionRefTypeTraitsTest, FunctionPointersOfCompatibleTypeAreConvertible)
{
    EXPECT_TRUE((std::is_convertible_v<int (*)(int), FunctionRef<long(long)>>));
    EXPECT_TRUE((std::is_convertible_v<int (*)(int), FunctionRef<void(int)>>));
    EXPECT_FALSE((std::is_convertible_v<int (*)(int, int), FunctionRef<int(int)>>));
    EXPECT_FALSE((std::is_convertible_v<const ConstFunctor *, FunctionRef<int(int)>>));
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

TEST(FunctionRefTest, ConstFunctionRefCanBeInvoked)
{
    const auto negate = [](int value)
    {
        return -value;
    };
    const FunctionRef<int(int)> ref = negate;

    EXPECT_EQ(ref(3), -3);
}

TEST(FunctionRefTest, MoveOnlyCallableIsStoredByAddress)
{
    const MoveOnlyFunctor functor{std::make_unique<int>(1)};
    const FunctionRef<int(int)> ref = functor;

    EXPECT_EQ(ref(1), 2);
}

TEST(FunctionRefTest, FreeFunctionByName)
{
    const FunctionRef<int(int, int)> ref(Add);

    EXPECT_EQ(ref(1, 2), 3);
}

TEST(FunctionRefTest, FreeFunctionByPointerVariable)
{
    int (*const pFunction)(int, int) = &Add;
    const FunctionRef<int(int, int)> ref = pFunction;

    EXPECT_EQ(ref(3, -1), 2);
}

TEST(FunctionRefTest, NoexceptFunctionPointerIsAccepted)
{
    const FunctionRef<int(int)> ref = NegateNoexcept;

    EXPECT_EQ(ref(2), -2);
}

TEST(FunctionRefTest, OverloadedFunctionSelectedByCast)
{
    const FunctionRef<int(double)> ref(static_cast<int (*)(double)>(Overloaded));

    EXPECT_EQ(ref(3.7), 1003);
}

TEST(FunctionRefTest, FunctionIsPassedWhereFunctionRefIsExpected)
{
    EXPECT_EQ(ApplyToValue(Twice, 4), 8);
}

TEST(FunctionRefTest, LambdaTemporaryIsValidForFullExpression)
{
    // The temporary lambda passed as an argument is destroyed only at the end of the full expression,
    // so it outlives the FunctionRef that refers to it during the call.
    const int result = ApplyToValue([](int value)
    {
        return value + 1;
    }, 3);
    EXPECT_EQ(result, 4);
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

    int &result = ref(dummy);
    EXPECT_EQ(&result, &target);
    result = 2;
    EXPECT_EQ(target, 2);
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

TEST(FunctionRefTest, ExceptionsPropagateToCaller)
{
    const auto thrower = []()
    {
        throw std::runtime_error("boom");
    };
    const FunctionRef<void()> ref = thrower;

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

TEST(FunctionRefTest, VoidSignatureWithValueResultDiscardsIt)
{
    const ConstFunctor functor{1};
    const FunctionRef<void(int)> ref = functor;

    // The callable's result is discarded, as with std::function; the callable itself is not modified.
    ref(2);
    EXPECT_EQ(functor.base, 1);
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
}

TEST(FunctionRefTest, OverloadedCallableObjectSelectedByArgumentType)
{
    const OverloadedFunctor functor{};
    const FunctionRef<std::string(int)> intRef = functor;
    const FunctionRef<std::string(const std::string &)> stringRef = functor;

    EXPECT_EQ(intRef(7), "int:7");
    EXPECT_EQ(stringRef(std::string("x")), "string:x");
}

TEST(FunctionRefTest, VoidSignatureAcceptsFreeFunctionWithNonVoidResult)
{
    int value = 0;
    const FunctionRef<void(int &)> ref = IncrementAndReturn;

    ref(value);
    EXPECT_EQ(value, 1);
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
