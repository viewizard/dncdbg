// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Async method stepping information (src/debuginfo/asyncinfo.cpp).
// The AsyncInfo namespace reads the await blocks and the last user code IL offset of an async method from the
// Portable PDB of the module, and keeps the result for the last requested method. The debug info layer of the
// tests is the real one (see debuginfo_test_stub.h), and the PDB reader is replaced by the doubles of the stub,
// so the tests control the PDB content of every module and method and can check how often the PDB was
// requested. The cached data and the stub state are global, so every test starts and ends with an empty state.

#include "debuginfo/asyncinfo.h"
#include "debuginfo/debuginfo.h"
#include "unit-tests/debuginfo/debuginfo_test_stub.h"
#include <array>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace
{

using DebugInfoTestUtil::AddLoadedModule;
using DebugInfoTestUtil::DebugInfoStub;
using DebugInfoTestUtil::firstModAddress;
using DebugInfoTestUtil::GetStub;
using DebugInfoTestUtil::secondModAddress;

using DNCDbg::PDB::AsyncAwaitInfoBlock;

namespace AsyncInfo = DNCDbg::AsyncInfo;

// Method tokens used by the tests. The module addresses are declared in debuginfo_test_stub.h.
constexpr mdMethodDef asyncMethodToken = 0x06000001U;
constexpr mdMethodDef otherMethodToken = 0x06000002U;

// IL offsets of the await blocks of the method under test: execution yields at the first offset and resumes at
// the second one.
constexpr uint32_t firstYieldOffset = 10;
constexpr uint32_t firstResumeOffset = 20;
constexpr uint32_t secondYieldOffset = 30;
constexpr uint32_t secondResumeOffset = 40;
constexpr uint32_t thirdYieldOffset = 50;
constexpr uint32_t thirdResumeOffset = 60;

// The last user code IL offset reported for the method under test.
constexpr uint32_t lastUserIlOffset = 70;

// Values that a failing query must not overwrite in the output parameters. The tests detect a write to them.
constexpr uint32_t sentinelYieldOffset = 100;
constexpr uint32_t sentinelResumeOffset = 200;
constexpr uint32_t sentinelIlOffset = 300;

// Returns the await blocks of the async method under test, in the order stored in the PDB.
std::vector<AsyncAwaitInfoBlock> MakeAwaitBlocks()
{
    return {AsyncAwaitInfoBlock{firstYieldOffset, firstResumeOffset},
            AsyncAwaitInfoBlock{secondYieldOffset, secondResumeOffset},
            AsyncAwaitInfoBlock{thirdYieldOffset, thirdResumeOffset}};
}

// Prepares the PDB reader doubles for a method of a module with a PDB: they return the given await blocks and
// last user code IL offset. An empty list of await blocks describes a normal method, which the PDB reader
// reports as an error.
void SetMethod(const std::vector<AsyncAwaitInfoBlock> &awaits, uint32_t lastIlOffset)
{
    DebugInfoStub &stub = GetStub();
    stub.getAsyncMethodSteppingInfoResult = awaits.empty() ? E_FAIL : S_OK;
    stub.getLastIlOffsetResult = S_OK;
    stub.awaits = awaits;
    stub.lastIlOffset = lastIlOffset;
}

// Checks that `awaitInfo` holds the await block with the given yield and resume offsets.
void ExpectAwaitInfo(const AsyncAwaitInfoBlock &awaitInfo, uint32_t yieldOffset, uint32_t resumeOffset)
{
    EXPECT_EQ(awaitInfo.yieldOffset, yieldOffset);
    EXPECT_EQ(awaitInfo.resumeOffset, resumeOffset);
}

// One FindNextAwaitInfo() call: the IL offset to search from and the await block that the call must return. An
// expected yield offset of 0 means that the call must report that there is no await block.
struct NextAwaitCase
{
    uint32_t ipOffset{0};
    uint32_t expectedYieldOffset{0};
    uint32_t expectedResumeOffset{0};
};

// The IL offsets around the await blocks of MakeAwaitBlocks(): the offsets before the first await block, the
// yield and resume offsets, the offsets inside the await routines and the offsets after the last await block.
constexpr std::array nextAwaitCases{
    NextAwaitCase{0, firstYieldOffset, firstResumeOffset},
    NextAwaitCase{firstYieldOffset - 1, firstYieldOffset, firstResumeOffset},
    NextAwaitCase{firstYieldOffset, firstYieldOffset, firstResumeOffset},
    NextAwaitCase{firstYieldOffset + 1, 0, 0},
    NextAwaitCase{firstResumeOffset - 1, 0, 0},
    NextAwaitCase{firstResumeOffset, secondYieldOffset, secondResumeOffset},
    NextAwaitCase{secondYieldOffset - 1, secondYieldOffset, secondResumeOffset},
    NextAwaitCase{secondYieldOffset, secondYieldOffset, secondResumeOffset},
    NextAwaitCase{secondYieldOffset + 1, 0, 0},
    NextAwaitCase{secondResumeOffset - 1, 0, 0},
    NextAwaitCase{secondResumeOffset, thirdYieldOffset, thirdResumeOffset},
    NextAwaitCase{thirdYieldOffset - 1, thirdYieldOffset, thirdResumeOffset},
    NextAwaitCase{thirdYieldOffset, thirdYieldOffset, thirdResumeOffset},
    NextAwaitCase{thirdYieldOffset + 1, 0, 0},
    NextAwaitCase{thirdResumeOffset - 1, 0, 0},
    NextAwaitCase{thirdResumeOffset, 0, 0},
    NextAwaitCase{thirdResumeOffset + 1, 0, 0},
    NextAwaitCase{std::numeric_limits<uint32_t>::max(), 0, 0},
};

// The cached data and the stub state are global, so every test starts and ends with an empty cache and the
// default PDB reader double results. The module symbols are loaded through the debug info layer, and they are
// released before the stub drops the PDB images of the modules.
class AsyncInfoTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        GetStub() = DebugInfoStub{};
        DNCDbg::DebugInfo::Initialize();
    }

    void TearDown() override
    {
        DNCDbg::DebugInfo::Cleanup();
        GetStub() = DebugInfoStub{};
    }

    // Loads the symbols of a module at `modAddress`, so the async info layer reads the PDB data of the module
    // through the PDB reader doubles.
    static void AddModuleWithPdb(CORDB_ADDRESS modAddress)
    {
        AddLoadedModule("/pdbs/asyncinfo.pdb", {}, modAddress);
    }
};

// ---------------------------------------------------------------------------
// IsMethodHaveAwait()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsTrueForAsyncMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    EXPECT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsFalseForNormalMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod({}, lastUserIlOffset);

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsFalseWhenModuleHasNoPdb)
{
    // The symbols of the module are not loaded, so the debug info layer has no PDB data for the module.
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    // The PDB reader is not called when the debug info of the module is not available.
    EXPECT_TRUE(GetStub().getAsyncMethodSteppingInfoRequests.empty());
    EXPECT_TRUE(GetStub().getLastIlOffsetRequests.empty());
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitStopsAtMissingAwaits)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod({}, lastUserIlOffset);

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    // The method is not async, so the last user code IL offset is not requested.
    ASSERT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.size(), 1U);
    EXPECT_TRUE(GetStub().getLastIlOffsetRequests.empty());
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsFalseWhenLastIlOffsetIsUnavailable)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().getLastIlOffsetResult = E_FAIL;

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    ASSERT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.size(), 1U);
    ASSERT_EQ(GetStub().getLastIlOffsetRequests.size(), 1U);
}

// ---------------------------------------------------------------------------
// FindNextAwaitInfo()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsExpectedAwaitBlock)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    for (const NextAwaitCase &testCase : nextAwaitCases)
    {
        AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
        const bool found =
            AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, testCase.ipOffset, awaitInfo);

        EXPECT_EQ(found, testCase.expectedYieldOffset != 0) << "ipOffset: " << testCase.ipOffset;
        if (found)
        {
            ExpectAwaitInfo(awaitInfo, testCase.expectedYieldOffset, testCase.expectedResumeOffset);
        }
        else
        {
            // A search that found no await block must not modify the output.
            ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);
        }
    }
}

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsFalseForNormalMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod({}, lastUserIlOffset);

    AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
    EXPECT_FALSE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, 0, awaitInfo));
    ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);
}

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsFalseWhenModuleHasNoPdb)
{
    // The symbols of the module are not loaded, so the debug info layer has no PDB data for the module.
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
    EXPECT_FALSE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, 0, awaitInfo));
    ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);
}

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsFalseWhenLastIlOffsetIsUnavailable)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().getLastIlOffsetResult = E_FAIL;

    // The await blocks and the last user code IL offset are read as one result, so an error in the last IL
    // offset lookup makes the await blocks unavailable as well.
    AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
    EXPECT_FALSE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, 0, awaitInfo));
    ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);
}

// ---------------------------------------------------------------------------
// FindLastIlOffsetAwaitInfo()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsLastUserCodeOffset)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_TRUE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, lastUserIlOffset);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReportsZeroOffset)
{
    AddModuleWithPdb(firstModAddress);
    // The last user code IL offset can be 0, which is still a valid result.
    SetMethod(MakeAwaitBlocks(), 0);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_TRUE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, 0U);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsFalseForNormalMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod({}, lastUserIlOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsFalseWhenModuleHasNoPdb)
{
    // The symbols of the module are not loaded, so the debug info layer has no PDB data for the module.
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsFalseWhenLastIlOffsetIsUnavailable)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().getLastIlOffsetResult = E_FAIL;

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);
}

// ---------------------------------------------------------------------------
// Cache
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, PdbIsReadOnceForTheSameMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    AsyncAwaitInfoBlock awaitInfo;
    ASSERT_TRUE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, firstYieldOffset, awaitInfo));
    ExpectAwaitInfo(awaitInfo, firstYieldOffset, firstResumeOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    ASSERT_TRUE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, lastUserIlOffset);

    // All queries of the method share the PDB data that was read for the first of them.
    EXPECT_EQ(GetStub().getAsyncMethodSteppingInfoRequests, std::vector<mdMethodDef>{asyncMethodToken});
    EXPECT_EQ(GetStub().getLastIlOffsetRequests, std::vector<mdMethodDef>{asyncMethodToken});
}

TEST_F(AsyncInfoTest, ChangingMethodTokenDiscardsCachedMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    // The second method is a normal method, so the cached await blocks of the async method must not leak into
    // the queries of the second method.
    SetMethod({}, lastUserIlOffset);
    ASSERT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, otherMethodToken));

    AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
    EXPECT_FALSE(AsyncInfo::FindNextAwaitInfo(firstModAddress, otherMethodToken, firstYieldOffset, awaitInfo));
    ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, otherMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);

    ASSERT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.size(), 2U);
    EXPECT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.at(0), asyncMethodToken);
    EXPECT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.at(1), otherMethodToken);
}

TEST_F(AsyncInfoTest, ChangingModuleAddressReadsPdbAgain)
{
    AddModuleWithPdb(firstModAddress);
    AddModuleWithPdb(secondModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(secondModAddress, asyncMethodToken));

    // The cached method belongs to the first module, so the method of the second module is read again.
    ASSERT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.size(), 2U);
    EXPECT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.at(0), asyncMethodToken);
    EXPECT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.at(1), asyncMethodToken);
}

TEST_F(AsyncInfoTest, FailedLookupIsCachedForTheSameMethod)
{
    // The symbols of the module are not loaded, so the first query fails.
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    ASSERT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    // The error is part of the cached result of the method, so the PDB is not requested again after the symbols
    // of the module are loaded.
    AddModuleWithPdb(firstModAddress);
    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    EXPECT_TRUE(GetStub().getAsyncMethodSteppingInfoRequests.empty());
}

// ---------------------------------------------------------------------------
// Cleanup()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, CleanupDiscardsCachedMethod)
{
    AddModuleWithPdb(firstModAddress);
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    AsyncInfo::Cleanup();
    AsyncInfo::Cleanup();

    // Cleanup() must not keep the old result, so the PDB data of the same method is read again.
    EXPECT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    EXPECT_EQ(GetStub().getAsyncMethodSteppingInfoRequests.size(), 2U);
    EXPECT_EQ(GetStub().getLastIlOffsetRequests.size(), 2U);
}

TEST_F(AsyncInfoTest, CleanedStateDoesNotReportCachedAwaitForNilKey)
{
    // Cleanup() leaves the nil module address and the nil method token as the cached key. A query for exactly
    // that key must not be treated as a cached successful lookup.
    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(0, mdMethodDefNil));

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(0, mdMethodDefNil, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);

    // The nil key is a cached failure, so the PDB is not requested for it.
    EXPECT_TRUE(GetStub().getAsyncMethodSteppingInfoRequests.empty());
    EXPECT_TRUE(GetStub().getLastIlOffsetRequests.empty());
}

} // unnamed namespace
