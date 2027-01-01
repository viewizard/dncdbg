// Copyright (c) 2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifndef UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_GENERATEDCLASSFIELDS_TEST_UTIL_H
#define UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_GENERATEDCLASSFIELDS_TEST_UTIL_H

// Stub state of the generated class fields walker tests
// (src/debugger/evaluation/walkers/walker_generatedclassfields.cpp).
//
// WalkGeneratedClassFields() offers the fields of the compiler generated display class of a stack frame to the
// callback of the caller: the walker enumerates the fields of the display class in the metadata of the module, reads
// the values of the fields through the managed debugging API, walks the nested display classes and checks the scope
// of the hoisted local fields in the debug info layer. The walker dereferences the values of the display classes
// through the evaluation value helpers.
//
// The helpers that the walker calls are replaced by the doubles of walker_generatedclassfields_test_stub.cpp: they
// record the calls of the walker in WalkerGeneratedClassFieldsStub (see below) and return the results stored there,
// so a test configures the results it needs and checks which helpers the walker called, with which arguments and in
// which order. The metadata and the managed debugging API of the debuggee are served by the doubles of
// unit-tests/metadata/helpers_test_util.h and unit-tests/metadata/metadata_test_util.h, which the other test suites
// share.
//
// The generated class fields walker and the doubles of its tests are compiled with the names of the doubled layers
// renamed (see unit-tests/CMakeLists.txt), so this header is included only by the renamed translation units of the
// generated class fields walker tests.

#include <cor.h>
#include <cordebug.h>
#ifdef FEATURE_PAL
#include <specstrings_undef.h>
#endif

#include <cstdint>
#include <map>
#include <vector>

namespace WalkerGeneratedClassFieldsTestUtil
{

// The state of the test doubles of the generated class fields walker tests. The doubles of the helpers that the
// walker calls record the calls here and return the results stored here, so a test configures the results it needs
// and checks which helpers the walker called, with which arguments and in which order.
struct WalkerGeneratedClassFieldsStub
{
    // The result of EvalValueHelpers::DereferenceAndUnboxValue() for a value: the result code, whether the
    // dereference stopped at a null reference and the value to report, or nullptr to report the input value, which
    // makes the call a pass-through.
    struct DereferenceResult
    {
        HRESULT result{S_OK};
        bool isNull{false};
        ICorDebugValue *pValue{nullptr};
    };

    // The request of DebugInfo::IsHoistedLocalInScope(): the module, the method, the IL offset and the index of the
    // hoisted local variable of the request.
    struct HoistedLocalScopeRequest
    {
        ICorDebugModule *pModule{nullptr};
        mdMethodDef methodDef{mdMethodDefNil};
        uint32_t ilOffset{0};
        uint32_t hoistedLocalIndex{0};
    };

    // -------------------------------------------------------------------------
    // Results returned by the doubles
    // -------------------------------------------------------------------------

    // The result that every call of EvalValueHelpers::DereferenceAndUnboxValue() reports: a failed result fails
    // every call, which lets a test check how the walk handles the failure of the dereference of a display class
    // value.
    HRESULT dereferenceResult{S_OK};

    // The results of EvalValueHelpers::DereferenceAndUnboxValue() for the individual values, keyed by the value of
    // the request: a value without an entry is reported as its own dereferenced and unboxed value.
    std::map<ICorDebugValue *, DereferenceResult> dereferenceResults;

    // Whether DebugInfo::IsHoistedLocalInScope() reports a hoisted local variable of the given index as in scope: an
    // index without an entry is in scope, the same way as the debug info layer reports a hoisted local variable whose
    // scope it cannot read.
    std::map<uint32_t, bool> hoistedLocalScopeResults;

    // -------------------------------------------------------------------------
    // Requests of the doubled helpers, in call order
    // -------------------------------------------------------------------------

    std::vector<ICorDebugValue *> dereferenceRequests;
    std::vector<HoistedLocalScopeRequest> hoistedLocalScopeRequests;
};

// Returns the state of the test doubles. The doubles and the tests share it, because the helpers call the layers
// that the doubles replace through their free functions.
WalkerGeneratedClassFieldsStub &GetStub();

} // namespace WalkerGeneratedClassFieldsTestUtil

#endif // UNIT_TESTS_DEBUGGER_EVALUATION_WALKERS_WALKER_GENERATEDCLASSFIELDS_TEST_UTIL_H
