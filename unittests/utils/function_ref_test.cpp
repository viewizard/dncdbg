// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// utils/function_ref.h is header-only and uses only the standard library (no OS-specific code),
// so this file is built and run on every platform (Windows, macOS, Linux).

#include "utils/function_ref.h"
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace
{

using dncdbg::FunctionRef;

int Add(int a, int b)
{
    return a + b;
}

int Twice(int value)
{
    return value * 2;
}

int NegateNoexcept(int value) noexcept
{
    return -value;
}

void IncrementThrough(int &value)
{
    ++value;
}

// Overloaded free functions: the target must be selected by an explicit cast.
int Overloaded(int value)
{
    return value;
}

int Overloaded(double value)
{
    return static_cast<int>(value) + 1000;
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
}

TEST(FunctionRefTypeTraitsTest, ConstructibleFromInvocableCallables)
{
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(Add) &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int, int)>, decltype(&Add)>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<int(int)>, const ConstFunctor &>));
    EXPECT_TRUE((std::is_constructible_v<FunctionRef<long(int)>, const ConstFunctor &>));
    EXPECT_TRUE((std::is_nothrow_constructible_v<FunctionRef<int(int)>, const ConstFunctor &>));
}

TEST(FunctionRefTypeTraitsTest, NotConstructibleFromIncompatibleCallables)
{
    // Arity mismatch: the function pointer types are not convertible.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(Add) &>));
    // Non-invocable arguments.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, int>));
    // A pointer to a function object is not a callable: only function pointers are accepted.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, const ConstFunctor *>));
    // Return type that cannot be converted to the signature return type.
    auto stringLambda = [](int)
    {
        return std::string("x");
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(stringLambda) &>));
    // Callables with a void result cannot provide a non-void return value.
    auto voidLambda = [](int)
    {
    };
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, decltype(voidLambda) &>));
    // A callable with a non-const operator() is not accepted, because FunctionRef invokes it as const.
    EXPECT_FALSE((std::is_constructible_v<FunctionRef<int(int)>, MutableFunctor &>));
}

TEST(FunctionRefTest, InvokesLambdaWithCapturedState)
{
    int counter = 0;
    auto add = [&counter](int step)
    {
        counter += step;
        return counter;
    };
    FunctionRef<int(int)> ref = add;

    EXPECT_EQ(ref(2), 2);
    EXPECT_EQ(ref(3), 5);
    EXPECT_EQ(counter, 5);
}

TEST(FunctionRefTest, InvokesConstFunctorStoredByAddress)
{
    ConstFunctor functor{10};
    FunctionRef<int(int)> ref(functor);

    EXPECT_EQ(ref(5), 15);

    // The reference observes the current state of the callable object.
    functor.base = 20;
    EXPECT_EQ(ref(5), 25);
}

TEST(FunctionRefTest, AcceptsConstCallableObject)
{
    const ConstFunctor functor{1};
    FunctionRef<int(int)> ref(functor);

    EXPECT_EQ(ref(1), 2);
}

TEST(FunctionRefTest, ConstFunctionRefCanBeInvoked)
{
    ConstFunctor functor{3};
    const FunctionRef<int(int)> ref = functor;

    EXPECT_EQ(ref(4), 7);
}

TEST(FunctionRefTest, FreeFunctionByName)
{
    FunctionRef<int(int, int)> ref(Add);

    EXPECT_EQ(ref(2, 3), 5);
}

TEST(FunctionRefTest, FreeFunctionByPointerVariable)
{
    int (*function)(int, int) = &Add;
    FunctionRef<int(int, int)> ref = function;

    EXPECT_EQ(ref(10, -4), 6);
}

TEST(FunctionRefTest, NoexceptFunctionPointerIsAccepted)
{
    FunctionRef<int(int)> ref = NegateNoexcept;

    EXPECT_EQ(ref(9), -9);
}

TEST(FunctionRefTest, OverloadedFunctionSelectedByCast)
{
    FunctionRef<int(double)> ref(static_cast<int (*)(double)>(Overloaded));

    EXPECT_EQ(ref(3.7), 1003);
}

TEST(FunctionRefTest, FunctionIsPassedWhereFunctionRefIsExpected)
{
    EXPECT_EQ(ApplyToValue(Twice, 4), 8);
}

TEST(FunctionRefTest, LambdaTemporaryIsValidForFullExpression)
{
    EXPECT_EQ(ApplyToValue(
                  [](int value)
                  {
                      return value + 100;
                  },
                  1),
              101);
}

TEST(FunctionRefTest, ReferenceParameterModifiesCallerObjectByFunction)
{
    int value = 1;
    FunctionRef<void(int &)> ref(IncrementThrough);

    ref(value);
    EXPECT_EQ(value, 2);
}

TEST(FunctionRefTest, ReferenceParameterModifiesCallerObjectByLambda)
{
    int value = 3;
    auto doubler = [](int &target)
    {
        target *= 2;
    };
    FunctionRef<void(int &)> ref = doubler;

    ref(value);
    EXPECT_EQ(value, 6);
}

TEST(FunctionRefTest, ReturnedReferenceRefersToOriginalObject)
{
    int target = 5;
    int dummy = 0;
    auto pick = [&target](int &) -> int &
    {
        return target;
    };
    FunctionRef<int &(int &)> ref = pick;

    int &result = ref(dummy);
    EXPECT_EQ(&result, &target);
    result = 9;
    EXPECT_EQ(target, 9);
}

TEST(FunctionRefTest, ValueArgumentIsCopiedFromCaller)
{
    std::string seen;
    auto store = [&seen](std::string text)
    {
        seen = std::move(text);
    };
    FunctionRef<void(std::string)> ref = store;

    std::string original = "abc";
    ref(original);

    EXPECT_EQ(original, "abc");
    EXPECT_EQ(seen, "abc");
}

TEST(FunctionRefTest, ConstReferenceArgumentIsPassedThrough)
{
    std::string seen;
    auto store = [&seen](const std::string &text)
    {
        seen = text;
    };
    FunctionRef<void(const std::string &)> ref = store;

    ref(std::string("const-ref"));
    EXPECT_EQ(seen, "const-ref");
}

TEST(FunctionRefTest, RvalueReferenceParameterReceivesForwardedValue)
{
    auto takeRvalue = [](int &&value)
    {
        return value + 1;
    };
    FunctionRef<int(int)> ref = takeRvalue;

    EXPECT_EQ(ref(41), 42);
}

TEST(FunctionRefTest, MoveOnlyArgumentIsForwarded)
{
    std::unique_ptr<int> stored;
    auto take = [&stored](std::unique_ptr<int> value)
    {
        stored = std::move(value);
    };
    FunctionRef<void(std::unique_ptr<int>)> ref = take;

    ref(std::make_unique<int>(42));

    ASSERT_NE(stored, nullptr);
    EXPECT_EQ(*stored, 42);
}

TEST(FunctionRefTest, MoveOnlyReturnValueIsPropagated)
{
    auto make = [](int value)
    {
        return std::make_unique<int>(value);
    };
    FunctionRef<std::unique_ptr<int>(int)> ref = make;

    std::unique_ptr<int> result = ref(7);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(*result, 7);
}

TEST(FunctionRefTest, ArgumentIsConvertedToSignatureParameterType)
{
    FunctionRef<int(long)> ref = [](int value)
    {
        return value + 1;
    };

    EXPECT_EQ(ref(41L), 42);
}

TEST(FunctionRefTest, ReturnValueIsConvertedToSignatureReturnType)
{
    FunctionRef<long(int)> ref = [](int value)
    {
        return value;
    };

    static_assert(std::is_same_v<decltype(ref(0)), long>);
    EXPECT_EQ(ref(9), 9L);
}

TEST(FunctionRefTest, ZeroArgumentSignature)
{
    int calls = 0;
    auto next = [&calls]
    {
        return ++calls;
    };
    FunctionRef<int()> ref = next;

    EXPECT_EQ(ref(), 1);
    EXPECT_EQ(ref(), 2);
    EXPECT_EQ(calls, 2);
}

TEST(FunctionRefTest, ManyArgumentsAreForwardedInOrder)
{
    auto weighted = [](int a, int b, int c, int d)
    {
        return a * 1000 + b * 100 + c * 10 + d;
    };
    FunctionRef<int(int, int, int, int)> ref = weighted;

    EXPECT_EQ(ref(1, 2, 3, 4), 1234);
}

TEST(FunctionRefTest, ExceptionsPropagateToCaller)
{
    auto thrower = []()
    {
        throw std::runtime_error("boom");
    };
    FunctionRef<void()> ref = thrower;

    EXPECT_THROW(ref(), std::runtime_error);
}

TEST(FunctionRefTest, VoidSignatureAcceptsCallableWithNonVoidResult)
{
    int calls = 0;
    auto returnsInt = [&calls]
    {
        ++calls;
        return 5;
    };
    FunctionRef<void()> ref = returnsInt;

    ref();
    EXPECT_EQ(calls, 1);
}

TEST(FunctionRefTest, VoidSignatureWrapsNonVoidFunctionRef)
{
    int calls = 0;
    auto returnsInt = [&calls]
    {
        ++calls;
        return 5;
    };
    FunctionRef<int()> inner = returnsInt;
    FunctionRef<void()> outer = inner;

    outer();
    EXPECT_EQ(calls, 1);
}

TEST(FunctionRefTest, VoidSignatureWithValueResultDiscardsIt)
{
    ConstFunctor functor{1};
    FunctionRef<void(int)> ref = functor;

    // Must compile and not change the state of the callable (the result is discarded).
    ref(2);
    EXPECT_EQ(functor.base, 1);
}

TEST(FunctionRefTest, CopyRefersToSameCallable)
{
    int state = 0;
    auto increment = [&state]
    {
        return ++state;
    };
    FunctionRef<int()> first = increment;
    FunctionRef<int()> second = first;

    EXPECT_EQ(first(), 1);
    EXPECT_EQ(second(), 2);
    EXPECT_EQ(state, 2);
}

TEST(FunctionRefTest, CopyAssignmentRebindsToAnotherCallable)
{
    ConstFunctor first{1};
    ConstFunctor second{100};
    FunctionRef<int(int)> ref(first);
    EXPECT_EQ(ref(1), 2);

    // Rebinding from a callable object.
    ref = second;
    EXPECT_EQ(ref(1), 101);

    // Rebinding from another FunctionRef.
    FunctionRef<int(int)> other(first);
    ref = other;
    EXPECT_EQ(ref(1), 2);
}

TEST(FunctionRefTest, OverloadedCallableObjectSelectedByArgumentType)
{
    OverloadedFunctor functor;
    FunctionRef<std::string(int)> intRef = functor;
    FunctionRef<std::string(const std::string &)> stringRef = functor;

    EXPECT_EQ(intRef(7), "int:7");
    EXPECT_EQ(stringRef(std::string("x")), "string:x");
}

int ReturnsFive()
{
    return 5;
}

TEST(FunctionRefTest, VoidSignatureAcceptsFreeFunctionWithNonVoidResult)
{
    FunctionRef<void()> ref = ReturnsFive;

    ref();
    SUCCEED();
}

TEST(FunctionRefTest, FunctionPointerOfCompatibleSignatureIsAccepted)
{
    // int(*)(int) is not the exact FunctionPtr type of FunctionRef<long(long)>, but it is invocable with long.
    int (*const function)(int) = Twice;
    FunctionRef<long(long)> ref = function;

    EXPECT_EQ(ref(21L), 42L);
}

TEST(FunctionRefTest, FunctionPointerWithDifferentReturnTypeIsAccepted)
{
    long (*const function)(int) = [](int value) -> long
    {
        return value * 3L;
    };
    FunctionRef<long(int)> ref(function);

    EXPECT_EQ(ref(4), 12L);
}

TEST(FunctionRefTypeTraitsTest, FunctionPointersOfCompatibleTypeAreConvertible)
{
    EXPECT_TRUE((std::is_convertible_v<int (*)(int), FunctionRef<long(long)>>));
    EXPECT_TRUE((std::is_convertible_v<int (*)(int), FunctionRef<void(int)>>));
    EXPECT_FALSE((std::is_convertible_v<int (*)(int, int), FunctionRef<int(int)>>));
    EXPECT_FALSE((std::is_convertible_v<const ConstFunctor *, FunctionRef<int(int)>>));
}

} // unnamed namespace
