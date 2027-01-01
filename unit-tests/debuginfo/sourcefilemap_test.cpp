// Copyright (c) 2026-2027 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// SourceFileMap only manipulates path strings, so these tests are built and run on every platform.
// The mapping is configured with the `sourceFileMap` debug configuration option:
// https://code.visualstudio.com/docs/csharp/debugger-settings#_source-file-map

#include "debuginfo/sourcefilemap.h"
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <utility>

namespace
{

using DNCDbg::SourceFileMap::IsEmpty;
using DNCDbg::SourceFileMap::Path;
using DNCDbg::SourceFileMap::SetSourceFileMap;

// Replaces the whole map with the given list of location pairs, for example SetMap({{"/old", "/new"}}).
void SetMap(std::map<std::string, std::string> &&map)
{
    SetSourceFileMap(std::move(map));
}

// The map is global state, so every test starts and ends with an empty map.
class SourceFileMapTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        SetSourceFileMap({});
    }

    void TearDown() override
    {
        SetSourceFileMap({});
    }
};

// ---------------------------------------------------------------------------
// Map configuration
// ---------------------------------------------------------------------------

TEST_F(SourceFileMapTest, IsEmptyReflectsConfiguredMap)
{
    EXPECT_TRUE(IsEmpty());

    SetMap({{R"(C:\Dir1)", "/dir1"}});
    EXPECT_FALSE(IsEmpty());

    SetSourceFileMap({});
    EXPECT_TRUE(IsEmpty());
}

TEST_F(SourceFileMapTest, EmptyMapLeavesPathUnchanged)
{
    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), R"(C:\Dir1\Project.cs)");
    EXPECT_EQ(Path("/dir1/Project.cs"), "/dir1/Project.cs");
    EXPECT_EQ(Path(""), "");
}

TEST_F(SourceFileMapTest, SettingEmptyMapDropsMapping)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});
    SetSourceFileMap({});

    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), R"(C:\Dir1\Project.cs)");
}

TEST_F(SourceFileMapTest, SetReplacesWholeMap)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});
    SetMap({{R"(C:\Dir2)", "/dir2"}});

    // Entries of the previous map must no longer apply.
    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), R"(C:\Dir1\Project.cs)");
    EXPECT_EQ(Path(R"(C:\Dir2\Project.cs)"), "/dir2/Project.cs");
}

// ---------------------------------------------------------------------------
// Directory and file locations
// ---------------------------------------------------------------------------

TEST_F(SourceFileMapTest, WindowsDirectoryIsMappedToUnixDirectory)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});

    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), "/dir1/Project.cs");
    EXPECT_EQ(Path(R"(C:\Dir1\Sub\Project.cs)"), "/dir1/Sub/Project.cs");
}

TEST_F(SourceFileMapTest, UnixDirectoryIsMappedToWindowsDirectory)
{
    SetMap({{"/dir2", R"(C:\Dir2)"}});

    EXPECT_EQ(Path("/dir2/Project.cs"), R"(C:\Dir2\Project.cs)");
    EXPECT_EQ(Path("/dir2/Sub/Project.cs"), R"(C:\Dir2\Sub\Project.cs)");
}

TEST_F(SourceFileMapTest, UnixDirectoryIsMappedToUnixDirectory)
{
    SetMap({{"/home/user", "/mnt/home/user"}});

    EXPECT_EQ(Path("/home/user/Project.cs"), "/mnt/home/user/Project.cs");
    EXPECT_EQ(Path("/home/user/sub/Project.cs"), "/mnt/home/user/sub/Project.cs");
    // Only complete path components are matched.
    EXPECT_EQ(Path("/home/username/Project.cs"), "/home/username/Project.cs");
}

TEST_F(SourceFileMapTest, WindowsDirectoryIsMappedToWindowsDirectory)
{
    SetMap({{R"(C:\Dir1)", R"(D:\Dir2)"}});

    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), R"(D:\Dir2\Project.cs)");
    EXPECT_EQ(Path(R"(C:\Dir1\Sub\Project.cs)"), R"(D:\Dir2\Sub\Project.cs)");
}

TEST_F(SourceFileMapTest, ExactPathIsReplacedWithNewLocation)
{
    SetMap({{R"(C:\test1\test3\Project.cs)", "/test1/test2/file.cs"}, {R"(C:\Dir1)", "/dir1"}});

    // A complete path to a source file.
    EXPECT_EQ(Path(R"(C:\test1\test3\Project.cs)"), "/test1/test2/file.cs");
    // A directory location that matches the whole path.
    EXPECT_EQ(Path(R"(C:\Dir1)"), "/dir1");
}

TEST_F(SourceFileMapTest, LocationPrefixDoesNotMatchPartialComponentName)
{
    SetMap({{R"(C:\Test)", "/testdir"}});

    // "Testing" starts with "Test", but "Test" is not a complete path component here.
    EXPECT_EQ(Path(R"(C:\Testing\Project.cs)"), R"(C:\Testing\Project.cs)");
}

TEST_F(SourceFileMapTest, FileLocationDoesNotMatchLongerFileName)
{
    SetMap({{R"(C:\dir\Project.cs)", "/mapped/Project.cs"}});

    EXPECT_EQ(Path(R"(C:\dir\Project.cs.bak)"), R"(C:\dir\Project.cs.bak)");
}

TEST_F(SourceFileMapTest, LocationIsMatchedAtPathStartOnly)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});

    // The location must start the path; it is not an arbitrary substring of it.
    EXPECT_EQ(Path(R"(D:\C:\Dir1\Project.cs)"), R"(D:\C:\Dir1\Project.cs)");
}

TEST_F(SourceFileMapTest, PathShorterThanLocationIsUnchanged)
{
    SetMap({{R"(C:\Dir1\Sub)", "/dir1/sub"}});

    EXPECT_EQ(Path(R"(C:\Dir1)"), R"(C:\Dir1)");
}

TEST_F(SourceFileMapTest, LongestMatchingLocationIsUsed)
{
    SetMap({{R"(C:\Test)", "/testdir"}, {R"(C:\Test\Sub)", "/testdir/sub"}});

    EXPECT_EQ(Path(R"(C:\Test\Sub\Project.cs)"), "/testdir/sub/Project.cs");
    EXPECT_EQ(Path(R"(C:\Test\Other\Project.cs)"), "/testdir/Other/Project.cs");
}

TEST_F(SourceFileMapTest, ExactFileLocationOverridesDirectoryLocation)
{
    SetMap({{R"(C:\Test)", "/testdir"}, {R"(C:\Test\Project.cs)", "/mapped/Project.cs"}});

    EXPECT_EQ(Path(R"(C:\Test\Project.cs)"), "/mapped/Project.cs");
    EXPECT_EQ(Path(R"(C:\Test\Other.cs)"), "/testdir/Other.cs");
}

TEST_F(SourceFileMapTest, MappingIsAppliedOnlyOnce)
{
    SetMap({{"/folder1", "/folder2"}, {"/folder2", "/folder3"}});

    // The result of a mapping is not mapped again.
    EXPECT_EQ(Path("/folder1/Project.cs"), "/folder2/Project.cs");
    EXPECT_EQ(Path("/folder2/Project.cs"), "/folder3/Project.cs");
}

TEST_F(SourceFileMapTest, MultipleEntriesAreAppliedIndependently)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}, {"/dir2", R"(C:\Dir2)"}, {R"(C:\Test)", "/testdir"}});

    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), "/dir1/Project.cs");
    EXPECT_EQ(Path("/dir2/Project.cs"), R"(C:\Dir2\Project.cs)");
    EXPECT_EQ(Path(R"(C:\Test\Project.cs)"), "/testdir/Project.cs");
}

TEST_F(SourceFileMapTest, UnmappedPathIsReturnedUnchanged)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});

    EXPECT_EQ(Path("/some/other/Project.cs"), "/some/other/Project.cs");
    EXPECT_EQ(Path(R"(D:\Dir1\Project.cs)"), R"(D:\Dir1\Project.cs)");
}

// ---------------------------------------------------------------------------
// Delimiters
// ---------------------------------------------------------------------------

TEST_F(SourceFileMapTest, MixedDelimitersInNewLocationAreKeptAsIs)
{
    SetMap({{R"(C:\Test2\Sub2)", "/test\\dir/sub"}});

    // The first delimiter of the new location is '/', so the appended part of the path uses '/', while the new
    // location itself is kept exactly as configured.
    EXPECT_EQ(Path(R"(C:\Test2\Sub2\Project.cs)"), "/test\\dir/sub/Project.cs");
}

TEST_F(SourceFileMapTest, MixedDelimitersInSourcePathAreNormalized)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});

    // The rest of the path after the mapped location uses the delimiter of the new location, which is '/'.
    EXPECT_EQ(Path(R"(C:\Dir1/Sub\Project.cs)"), "/dir1/Sub/Project.cs");
}

TEST_F(SourceFileMapTest, TrailingDelimiterOfSourcePathIsKept)
{
    SetMap({{R"(C:\Dir1)", "/dir1"}});

    EXPECT_EQ(Path(R"(C:\Dir1\)"), "/dir1/");
}

TEST_F(SourceFileMapTest, TrailingDelimiterInLocationIsIgnored)
{
    SetMap({{R"(C:\Dir1\)", "/dir1"}});

    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), "/dir1/Project.cs");
    EXPECT_EQ(Path(R"(C:\Dir1)"), "/dir1");
    EXPECT_EQ(Path(R"(C:\Dir1\)"), "/dir1/");
}

TEST_F(SourceFileMapTest, TrailingDelimiterInNewLocationIsNotDoubled)
{
    SetMap({{R"(C:\Dir1)", "/dir1/"}});

    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), "/dir1/Project.cs");
    EXPECT_EQ(Path(R"(C:\Dir1\Sub\Project.cs)"), "/dir1/Sub/Project.cs");
}

TEST_F(SourceFileMapTest, DriveRootIsMapped)
{
    SetMap({{R"(C:\)", "/mnt/c"}});

    EXPECT_EQ(Path(R"(C:\Project.cs)"), "/mnt/c/Project.cs");
    EXPECT_EQ(Path(R"(C:\Dir1\Project.cs)"), "/mnt/c/Dir1/Project.cs");
    // A path on another drive is not affected.
    EXPECT_EQ(Path(R"(D:\Project.cs)"), R"(D:\Project.cs)");
}

TEST_F(SourceFileMapTest, EmptyLocationIsIgnored)
{
    SetMap({{"", "/dir1"}});

    // An empty location must not match every path.
    EXPECT_EQ(Path("/dir1/Project.cs"), "/dir1/Project.cs");
    EXPECT_EQ(Path(""), "");
}

} // unnamed namespace
