// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Evaluation layer (src/debugger/evaluation/evaluation.cpp): the cleanup of the state that the expression evaluation
// keeps for the debug session.
//
// The evaluation layer keeps no state of its own: the state of the expression evaluation belongs to the layers below
// it, so the cleanup of the debug session releases that state through them. Cleanup() releases the eval exec helpers
// (the cached suppress finalize function), the system types layer (the cached system type classes), the eval waiter
// (the eval state and the cross thread dependency notification class), the type proxy helpers (the type proxy caches)
// and the walkers (the cached extension methods and the cached member walker state). The managed debugger calls
// Cleanup() both when the debug session ends and when a new one is initialized, so a repeated cleanup releases the
// state of the layers again.
//
// The evaluation layer hides the layers below it, so the tests replace them with the doubles of
// evaluation_test_stub.cpp and check which layers the cleanup released, in which order and how many times.

#include "debugger/evaluation/evaluation.h"
#include "unit-tests/debugger/evaluation/evaluation_test_util.h"
#include <array>
#include <cstddef>
#include <gtest/gtest.h>
#include <string_view>
#include <vector>

namespace
{

namespace Evaluation = DNCDbg::Evaluation;

using EvaluationTestUtil::EvaluationStub;
using EvaluationTestUtil::GetStub;

// The layers that the evaluation cleanup releases, in the order the evaluation layer releases them.
constexpr std::array<std::string_view, 6> evaluationCleanupCalls{"eval_exec.cleanup",
                                                                 "system_types.cleanup",
                                                                 "eval_waiter.cleanup",
                                                                 "type_proxy.cleanup",
                                                                 "walkers.walk_extension_methods_cleanup",
                                                                 "walkers.walk_members_cleanup"};

// Checks that the doubles of the evaluation layers recorded exactly the given calls, in the given order.
template <size_t Size>
void ExpectCallLog(const std::array<std::string_view, Size> &expected)
{
    EXPECT_EQ(GetStub().callLog, std::vector<std::string_view>(expected.cbegin(), expected.cend()));
}

// Clears the calls that the doubles of the evaluation layers recorded so far, so a test checks the calls of the next
// cleanup only.
void ClearCallLog()
{
    GetStub().callLog.clear();
}

// The fixture of the evaluation tests. The evaluation layer keeps no state of its own, so the fixture only resets the
// stub, which discards the calls that the doubles recorded, before and after every test.
class EvaluationCleanupTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = EvaluationStub{};
    }

    void TearDown() override
    {
        GetStub() = EvaluationStub{};
    }
};

// -----------------------------------------------------------------------------
// Cleanup()
// -----------------------------------------------------------------------------

// The cleanup releases every evaluation layer exactly once, from the evaluation helpers to the walkers, so the next
// debug session starts without the state of the ended one.
TEST_F(EvaluationCleanupTest, ReleasesEveryLayerOnce)
{
    Evaluation::Cleanup();

    ExpectCallLog(evaluationCleanupCalls);
    EXPECT_EQ(GetStub().evalExecCleanupCalls, 1U);
    EXPECT_EQ(GetStub().systemTypesCleanupCalls, 1U);
    EXPECT_EQ(GetStub().evalWaiterCleanupCalls, 1U);
    EXPECT_EQ(GetStub().typeProxyCleanupCalls, 1U);
    EXPECT_EQ(GetStub().walkExtensionMethodsCleanupCalls, 1U);
    EXPECT_EQ(GetStub().walkMembersCleanupCalls, 1U);
}

// The initialization of a new debug session releases the state of the previous session, so the cleanup releases every
// layer again after the cleanup of the ended session has already released them.
TEST_F(EvaluationCleanupTest, RepeatedCleanupReleasesEveryLayerAgain)
{
    Evaluation::Cleanup();
    ClearCallLog();

    Evaluation::Cleanup();

    ExpectCallLog(evaluationCleanupCalls);
    EXPECT_EQ(GetStub().evalExecCleanupCalls, 2U);
    EXPECT_EQ(GetStub().systemTypesCleanupCalls, 2U);
    EXPECT_EQ(GetStub().evalWaiterCleanupCalls, 2U);
    EXPECT_EQ(GetStub().typeProxyCleanupCalls, 2U);
    EXPECT_EQ(GetStub().walkExtensionMethodsCleanupCalls, 2U);
    EXPECT_EQ(GetStub().walkMembersCleanupCalls, 2U);
}

} // unnamed namespace
