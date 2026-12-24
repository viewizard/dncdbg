// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// Async method stepping information (src/debuginfo/asyncinfo.cpp).
// The AsyncInfo namespace reads the await blocks and the last user code IL offset of an async method from the
// Portable PDB of the module, and keeps the result for the last requested method. The debug info layer and the
// PDB reader are replaced by the test doubles below, so the tests control the PDB content of every module and
// method and can check how many times the PDB was requested. The cached data and the test double state are
// global, so every test starts and ends with an empty state.

#include "debuginfo/asyncinfo.h"
#include "debuginfo/debuginfo.h"
#include "debuginfo/pdbreader.h"
#include "utils/hresult.h"
#include <array>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace
{

using DNCDbg::PDB::AsyncAwaitInfoBlock;

namespace AsyncInfo = DNCDbg::AsyncInfo;

// Module addresses and method tokens used by the tests.
constexpr CORDB_ADDRESS firstModAddress = 0x10000000U;
constexpr CORDB_ADDRESS secondModAddress = 0x20000000U;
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

// The state of the debug info test double (see the doubles in DNCDbg::DebugInfo and DNCDbg::PDBReader below).
// asyncinfo.cpp asks DebugInfo::GetPDBInfo() for the PDB handle of a module and reads the async method data of
// that handle through the PDBReader functions. The doubles record every request and return the values stored
// here, so a test can check which module and method were requested and how the AsyncInfo namespace processed
// the result.
struct DebugInfoStub
{
    // Results returned by the doubles. By default the module has a PDB and the method is a normal (not async)
    // method.
    HRESULT pdbInfoResult{S_OK};
    HRESULT steppingInfoResult{E_FAIL};
    HRESULT lastIlOffsetResult{S_OK};

    // The await blocks and the last user code IL offset returned for the method.
    std::vector<AsyncAwaitInfoBlock> awaits;
    uint32_t lastIlOffset{0};

    // The module addresses passed to DebugInfo::GetPDBInfo() and the method tokens passed to the PDB reader
    // doubles, in call order.
    std::vector<CORDB_ADDRESS> pdbInfoRequests;
    std::vector<mdMethodDef> steppingInfoRequests;
    std::vector<mdMethodDef> lastIlOffsetRequests;
};

DebugInfoStub &GetStub()
{
    static DebugInfoStub debugInfoStub;
    return debugInfoStub;
}

// Returns the await blocks of the async method under test, in the order stored in the PDB.
std::vector<AsyncAwaitInfoBlock> MakeAwaitBlocks()
{
    return {AsyncAwaitInfoBlock{firstYieldOffset, firstResumeOffset},
            AsyncAwaitInfoBlock{secondYieldOffset, secondResumeOffset},
            AsyncAwaitInfoBlock{thirdYieldOffset, thirdResumeOffset}};
}

// Prepares the doubles for a method of a module with a PDB: the PDB reader returns the given await blocks and
// last user code IL offset. An empty list of await blocks describes a normal method, which the PDB reader
// reports as an error.
void SetMethod(const std::vector<AsyncAwaitInfoBlock> &awaits, uint32_t lastIlOffset)
{
    DebugInfoStub &stub = GetStub();
    stub.pdbInfoResult = S_OK;
    stub.steppingInfoResult = awaits.empty() ? E_FAIL : S_OK;
    stub.lastIlOffsetResult = S_OK;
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
    uint32_t ipOffset;
    uint32_t expectedYieldOffset;
    uint32_t expectedResumeOffset;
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

} // unnamed namespace

// The doubles replace the debug info layer, which requires the managed debugging API. The tests control the PDB
// data of a module through them and check what the AsyncInfo namespace requests from it.
namespace DNCDbg::DebugInfo
{

HRESULT GetPDBInfo(CORDB_ADDRESS modAddress, PDBInfoCallback cb)
{
    DebugInfoStub &stub = GetStub();
    stub.pdbInfoRequests.emplace_back(modAddress);
    if (FAILED(stub.pdbInfoResult))
    {
        return stub.pdbInfoResult;
    }

    // The PDB reader doubles ignore the handle, so no real PDB handle is needed here. PDBInfo destroys its
    // handle in the destructor, so the handle must stay nullptr.
    const PDBInfo pdbInfo{};
    return cb(pdbInfo);
}

} // namespace DNCDbg::DebugInfo

namespace DNCDbg::PDBReader
{

HRESULT GetAsyncMethodSteppingInfo(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken,
                                   std::vector<PDB::AsyncAwaitInfoBlock> &awaitInfos)
{
    DebugInfoStub &stub = GetStub();
    stub.steppingInfoRequests.emplace_back(methodToken);

    // Like the real function, clears the output and reports an error for a method without await blocks.
    awaitInfos.clear();
    if (FAILED(stub.steppingInfoResult))
    {
        return stub.steppingInfoResult;
    }
    awaitInfos = stub.awaits;
    return S_OK;
}

HRESULT GetLastIlOffset(mdhandle_t /*pdbHandle*/, mdMethodDef methodToken, uint32_t &lastIlOffset)
{
    DebugInfoStub &stub = GetStub();
    stub.lastIlOffsetRequests.emplace_back(methodToken);

    // Like the real function, resets the output before reading it.
    lastIlOffset = 0;
    if (FAILED(stub.lastIlOffsetResult))
    {
        return stub.lastIlOffsetResult;
    }
    lastIlOffset = stub.lastIlOffset;
    return S_OK;
}

} // namespace DNCDbg::PDBReader

namespace
{

// The cached data and the test double state are global, so every test starts and ends with an empty cache and
// default double results.
class AsyncInfoTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        AsyncInfo::Cleanup();
        GetStub() = DebugInfoStub{};
    }

    void TearDown() override
    {
        AsyncInfo::Cleanup();
        GetStub() = DebugInfoStub{};
    }
};

// ---------------------------------------------------------------------------
// IsMethodHaveAwait()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsTrueForAsyncMethod)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    EXPECT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsFalseForNormalMethod)
{
    SetMethod({}, lastUserIlOffset);

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsFalseWhenModuleHasNoPdb)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().pdbInfoResult = E_FAIL;

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    // The PDB reader is not called when the debug info of the module is not available.
    EXPECT_TRUE(GetStub().steppingInfoRequests.empty());
    EXPECT_TRUE(GetStub().lastIlOffsetRequests.empty());
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitStopsAtMissingAwaits)
{
    SetMethod({}, lastUserIlOffset);

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    // The method is not async, so the last user code IL offset is not requested.
    ASSERT_EQ(GetStub().steppingInfoRequests.size(), 1U);
    EXPECT_TRUE(GetStub().lastIlOffsetRequests.empty());
}

TEST_F(AsyncInfoTest, IsMethodHaveAwaitIsFalseWhenLastIlOffsetIsUnavailable)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().lastIlOffsetResult = E_FAIL;

    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    ASSERT_EQ(GetStub().steppingInfoRequests.size(), 1U);
    ASSERT_EQ(GetStub().lastIlOffsetRequests.size(), 1U);
}

// ---------------------------------------------------------------------------
// FindNextAwaitInfo()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsExpectedAwaitBlock)
{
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
    SetMethod({}, lastUserIlOffset);

    AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
    EXPECT_FALSE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, 0, awaitInfo));
    ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);
}

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsFalseWhenModuleHasNoPdb)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().pdbInfoResult = E_FAIL;

    AsyncAwaitInfoBlock awaitInfo{sentinelYieldOffset, sentinelResumeOffset};
    EXPECT_FALSE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, 0, awaitInfo));
    ExpectAwaitInfo(awaitInfo, sentinelYieldOffset, sentinelResumeOffset);
}

TEST_F(AsyncInfoTest, FindNextAwaitInfoReturnsFalseWhenLastIlOffsetIsUnavailable)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().lastIlOffsetResult = E_FAIL;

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
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_TRUE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, lastUserIlOffset);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReportsZeroOffset)
{
    // The last user code IL offset can be 0, which is still a valid result.
    SetMethod(MakeAwaitBlocks(), 0);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_TRUE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, 0U);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsFalseForNormalMethod)
{
    SetMethod({}, lastUserIlOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsFalseWhenModuleHasNoPdb)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().pdbInfoResult = E_FAIL;

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);
}

TEST_F(AsyncInfoTest, FindLastIlOffsetAwaitInfoReturnsFalseWhenLastIlOffsetIsUnavailable)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().lastIlOffsetResult = E_FAIL;

    uint32_t lastIlOffset = sentinelIlOffset;
    EXPECT_FALSE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, sentinelIlOffset);
}

// ---------------------------------------------------------------------------
// Cache
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, PdbIsReadOnceForTheSameMethod)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);

    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    AsyncAwaitInfoBlock awaitInfo;
    ASSERT_TRUE(AsyncInfo::FindNextAwaitInfo(firstModAddress, asyncMethodToken, firstYieldOffset, awaitInfo));
    ExpectAwaitInfo(awaitInfo, firstYieldOffset, firstResumeOffset);

    uint32_t lastIlOffset = sentinelIlOffset;
    ASSERT_TRUE(AsyncInfo::FindLastIlOffsetAwaitInfo(firstModAddress, asyncMethodToken, lastIlOffset));
    EXPECT_EQ(lastIlOffset, lastUserIlOffset);

    // All queries of the method share the PDB data that was read for the first of them.
    EXPECT_EQ(GetStub().pdbInfoRequests, std::vector<CORDB_ADDRESS>{firstModAddress});
    EXPECT_EQ(GetStub().steppingInfoRequests, std::vector<mdMethodDef>{asyncMethodToken});
    EXPECT_EQ(GetStub().lastIlOffsetRequests, std::vector<mdMethodDef>{asyncMethodToken});
}

TEST_F(AsyncInfoTest, ChangingMethodTokenDiscardsCachedMethod)
{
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

    ASSERT_EQ(GetStub().pdbInfoRequests.size(), 2U);
    ASSERT_EQ(GetStub().steppingInfoRequests.size(), 2U);
    EXPECT_EQ(GetStub().steppingInfoRequests.at(0), asyncMethodToken);
    EXPECT_EQ(GetStub().steppingInfoRequests.at(1), otherMethodToken);
}

TEST_F(AsyncInfoTest, ChangingModuleAddressReadsPdbAgain)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(secondModAddress, asyncMethodToken));

    ASSERT_EQ(GetStub().pdbInfoRequests.size(), 2U);
    EXPECT_EQ(GetStub().pdbInfoRequests.at(0), firstModAddress);
    EXPECT_EQ(GetStub().pdbInfoRequests.at(1), secondModAddress);
}

TEST_F(AsyncInfoTest, FailedLookupIsCachedForTheSameMethod)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    GetStub().pdbInfoResult = E_FAIL;
    ASSERT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    // The error is part of the cached result of the method, so the PDB is not requested again.
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    EXPECT_EQ(GetStub().pdbInfoRequests.size(), 1U);
}

// ---------------------------------------------------------------------------
// Cleanup()
// ---------------------------------------------------------------------------

TEST_F(AsyncInfoTest, CleanupDiscardsCachedMethod)
{
    SetMethod(MakeAwaitBlocks(), lastUserIlOffset);
    ASSERT_TRUE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));

    AsyncInfo::Cleanup();
    AsyncInfo::Cleanup();

    // Cleanup() must not keep the old result, so the same method is looked up again. The stub reports no PDB
    // for the module, so the lookup fails.
    GetStub().pdbInfoResult = E_FAIL;
    EXPECT_FALSE(AsyncInfo::IsMethodHaveAwait(firstModAddress, asyncMethodToken));
    EXPECT_EQ(GetStub().pdbInfoRequests.size(), 2U);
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
    EXPECT_TRUE(GetStub().pdbInfoRequests.empty());
}

} // unnamed namespace
