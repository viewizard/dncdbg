// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_EVALUATION_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_EVALUATION_TEST_UTIL_H

// Stub state of the evaluation tests (src/debugger/evaluation/evaluation.cpp).
//
// The evaluation layer keeps no state of its own: the state of the expression evaluation belongs to the layers below
// it, so the cleanup of the debug session releases that state through them. Cleanup() releases the cached suppress
// finalize function of the eval exec helpers, the cached system type classes, the eval state and the cross thread
// dependency notification class of the eval waiter, the type proxy caches, and the caches of the extension method
// walker and of the member walker.
//
// The layers that Cleanup() calls are replaced by the doubles of evaluation_test_stub.cpp: they record the calls of
// the cleanup in EvaluationStub and count them per layer, so a test checks which layers the cleanup released, in
// which order and how many times.
//
// The evaluation layer and the doubles of its tests are compiled with the names of the doubled layers renamed (see
// unit-tests/CMakeLists.txt), which lets the real evaluation layer and the doubles of its tests be linked into the
// test executable together with the doubles of the other test suites.

#include <cstddef>
#include <string_view>
#include <vector>

namespace EvaluationTestUtil
{

// The state of the test doubles of the evaluation tests. The doubles of the evaluation layers record the calls of the
// cleanup here, so a test checks which layers the cleanup of the evaluation layer released and in which order.
struct EvaluationStub
{
    // The names of the calls, in call order.
    std::vector<std::string_view> callLog;

    // The numbers of the cleanup calls of the eval exec helpers, the system types layer, the eval waiter, the type
    // proxy helpers, the extension method walker and the member walker.
    size_t evalExecCleanupCalls{0};
    size_t systemTypesCleanupCalls{0};
    size_t evalWaiterCleanupCalls{0};
    size_t typeProxyCleanupCalls{0};
    size_t walkExtensionMethodsCleanupCalls{0};
    size_t walkMembersCleanupCalls{0};
};

// Returns the state of the test doubles. The doubles and the tests share it, because the evaluation layer calls the
// layers below it through their free functions.
EvaluationStub &GetStub();

// Adds the name of a call to the call log of the stub.
inline void LogCall(std::string_view name)
{
    GetStub().callLog.push_back(name);
}

} // namespace EvaluationTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_EVALUATION_TEST_UTIL_H
