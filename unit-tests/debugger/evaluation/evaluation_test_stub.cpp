// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// State and test doubles of the evaluation tests (src/debugger/evaluation/evaluation.cpp).
//
// The evaluation layer keeps no state of its own: the cleanup of the debug session releases the state that the layers
// below it keep. That state is the cached suppress finalize function of the eval exec helpers, the cached system type
// classes, the eval state and the cross thread dependency notification class of the eval waiter, the type proxy
// caches, and the caches of the extension method walker and of the member walker. The doubles below replace those
// layers: they record the calls of the cleanup in EvaluationStub (see evaluation_test_util.h) and count them per
// layer, so a test checks which layers the cleanup released, in which order and how many times.
//
// The layers that are doubled below are doubled by the other test suites as well, so the evaluation layer, its tests
// and the doubles below are compiled with the names renamed for the evaluation tests (see unit-tests/CMakeLists.txt),
// which lets the real evaluation layer and the doubles below be linked into the test executable together with the
// doubles of the other test suites.

#include "debugger/evaluation/evalhelpers/evalexec.h"
#include "debugger/evaluation/evalhelpers/evalwaiter.h"
#include "debugger/evaluation/evalhelpers/systemtypes.h"
#include "debugger/evaluation/evalhelpers/typeproxy.h"
#include "debugger/evaluation/walkers/walkers.h"
#include "unit-tests/debugger/evaluation/evaluation_test_util.h"

namespace EvaluationTestUtil
{

EvaluationStub &GetStub()
{
    static EvaluationStub stub;
    return stub;
}

} // namespace EvaluationTestUtil

// -----------------------------------------------------------------------------
// Test doubles of the eval exec helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalExec
{

using EvaluationTestUtil::GetStub;
using EvaluationTestUtil::LogCall;

// The eval exec helpers release the cached suppress finalize function without a request to the managed debugging API,
// so the double only records the call.
void Cleanup()
{
    LogCall("eval_exec.cleanup");
    ++GetStub().evalExecCleanupCalls;
}

} // namespace DNCDbg::EvalExec

// -----------------------------------------------------------------------------
// Test doubles of the system types layer
// -----------------------------------------------------------------------------

namespace DNCDbg::SystemTypes
{

using EvaluationTestUtil::GetStub;
using EvaluationTestUtil::LogCall;

// The system types layer releases the cached system type classes without a request to the managed debugging API, so the
// double only records the call.
void Cleanup()
{
    LogCall("system_types.cleanup");
    ++GetStub().systemTypesCleanupCalls;
}

} // namespace DNCDbg::SystemTypes

// -----------------------------------------------------------------------------
// Test doubles of the eval waiter
// -----------------------------------------------------------------------------

namespace DNCDbg::EvalWaiter
{

using EvaluationTestUtil::GetStub;
using EvaluationTestUtil::LogCall;

// The eval waiter releases the eval state and the cross thread dependency notification class without a request to the
// managed debugging API, so the double only records the call.
void Cleanup()
{
    LogCall("eval_waiter.cleanup");
    ++GetStub().evalWaiterCleanupCalls;
}

} // namespace DNCDbg::EvalWaiter

// -----------------------------------------------------------------------------
// Test doubles of the type proxy helpers
// -----------------------------------------------------------------------------

namespace DNCDbg::TypeProxy
{

using EvaluationTestUtil::GetStub;
using EvaluationTestUtil::LogCall;

// The type proxy helpers drop the cached type proxy entries without a request to the managed debugging API, so the
// double only records the call.
void Cleanup()
{
    LogCall("type_proxy.cleanup");
    ++GetStub().typeProxyCleanupCalls;
}

} // namespace DNCDbg::TypeProxy

// -----------------------------------------------------------------------------
// Test doubles of the walkers
// -----------------------------------------------------------------------------

namespace DNCDbg::Walkers
{

using EvaluationTestUtil::GetStub;
using EvaluationTestUtil::LogCall;

// The extension method walker drops the cached extension methods without a request to the managed debugging API, so the
// double only records the call.
void WalkExtensionMethodsCleanup()
{
    LogCall("walkers.walk_extension_methods_cleanup");
    ++GetStub().walkExtensionMethodsCleanupCalls;
}

// The member walker drops the cached initialization states and the cached module image kinds without a request to the
// managed debugging API, so the double only records the call.
void WalkMembersCleanup()
{
    LogCall("walkers.walk_members_cleanup");
    ++GetStub().walkMembersCleanupCalls;
}

} // namespace DNCDbg::Walkers
