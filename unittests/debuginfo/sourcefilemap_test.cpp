// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include "debuginfo/sourcefilemap.h"
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <utility>

namespace
{

class SourceFileMapTest : public ::testing::Test
{
  protected:

    void SetUp() override
    {
        dncdbg::SourceFileMap::SetSourceFileMap({});
    }

    void TearDown() override
    {
        // The map is global state, so reset it for the next test.
        dncdbg::SourceFileMap::SetSourceFileMap({});
    }
};

TEST_F(SourceFileMapTest, EmptyMapIsEmptyAndPathIsUnchanged)
{
    EXPECT_TRUE(dncdbg::SourceFileMap::IsEmpty());
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir1\Project.cs)"), R"(C:\Dir1\Project.cs)");
    EXPECT_EQ(dncdbg::SourceFileMap::Path("/dir1/Project.cs"), "/dir1/Project.cs");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(""), "");
}

TEST_F(SourceFileMapTest, NonEmptyMapIsNotEmpty)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Dir1)", "/dir1");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_FALSE(dncdbg::SourceFileMap::IsEmpty());
}

TEST_F(SourceFileMapTest, SettingEmptyMapMakesItEmpty)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Dir1)", "/dir1");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));
    ASSERT_FALSE(dncdbg::SourceFileMap::IsEmpty());

    dncdbg::SourceFileMap::SetSourceFileMap({});
    EXPECT_TRUE(dncdbg::SourceFileMap::IsEmpty());
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir1\Project.cs)"), R"(C:\Dir1\Project.cs)");
}

TEST_F(SourceFileMapTest, SetReplacesWholeMap)
{
    std::map<std::string, std::string> first;
    first.emplace(R"(C:\Dir1)", "/dir1");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(first));

    std::map<std::string, std::string> second;
    second.emplace(R"(C:\Dir2)", "/dir2");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(second));

    // Entries from the previous map must no longer apply.
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir1\Project.cs)"), R"(C:\Dir1\Project.cs)");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir2\Project.cs)"), "/dir2/Project.cs");
}

TEST_F(SourceFileMapTest, WindowsDirectoryIsMappedToUnixDirectory)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Dir1)", "/dir1");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir1\Project.cs)"), "/dir1/Project.cs");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir1\Sub\Project.cs)"), "/dir1/Sub/Project.cs");
}

TEST_F(SourceFileMapTest, UnixDirectoryIsMappedToWindowsDirectory)
{
    std::map<std::string, std::string> map;
    map.emplace("/dir2", R"(C:\Dir2)");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path("/dir2/Project.cs"), R"(C:\Dir2\Project.cs)");
    EXPECT_EQ(dncdbg::SourceFileMap::Path("/dir2/Sub/Project.cs"), R"(C:\Dir2\Sub\Project.cs)");
}

TEST_F(SourceFileMapTest, ExactFilePathIsReplacedWithNewLocation)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\test1\test3\Project.cs)", "/test1/test2/file.cs");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\test1\test3\Project.cs)"), "/test1/test2/file.cs");
}

TEST_F(SourceFileMapTest, DirectoryPrefixDoesNotMatchPartialComponentName)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Test)", "/testdir");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    // "Testing" starts with "Test", but "Test" is not a complete path component here.
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Testing\Project.cs)"), R"(C:\Testing\Project.cs)");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Test)"), "/testdir");
}

TEST_F(SourceFileMapTest, FilePrefixDoesNotMatchLongerFileName)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\dir\Project.cs)", "/mapped/Project.cs");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\dir\Project.cs.bak)"), R"(C:\dir\Project.cs.bak)");
}

TEST_F(SourceFileMapTest, LongestMatchingPrefixIsUsed)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Test)", "/testdir");
    map.emplace(R"(C:\Test\Sub)", "/testdir/sub");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Test\Sub\Project.cs)"), "/testdir/sub/Project.cs");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Test\Other\Project.cs)"), "/testdir/Other/Project.cs");
}

TEST_F(SourceFileMapTest, ReverseMappingUsesBackslashesForWindowsTarget)
{
    std::map<std::string, std::string> map;
    map.emplace("/testdir", R"(C:\Test\Sub)");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path("/testdir/Project.cs"), R"(C:\Test\Sub\Project.cs)");
}

TEST_F(SourceFileMapTest, MixedDelimitersInNewLocationAreKeptAsIs)
{
    // The first delimiter in the new prefix is '/', so the rest of the path uses '/'.
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Test2\Sub2)", "/test\\dir/sub");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Test2\Sub2\Project.cs)"), "/test\\dir/sub/Project.cs");
}

TEST_F(SourceFileMapTest, UnmappedPathIsReturnedUnchanged)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Dir1)", "/dir1");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path("/some/other/Project.cs"), "/some/other/Project.cs");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(D:\Dir1\Project.cs)"), R"(D:\Dir1\Project.cs)");
}

TEST_F(SourceFileMapTest, MultipleEntriesAreAppliedIndependently)
{
    std::map<std::string, std::string> map;
    map.emplace(R"(C:\Dir1)", "/dir1");
    map.emplace("/dir2", R"(C:\Dir2)");
    map.emplace(R"(C:\Test)", "/testdir");
    dncdbg::SourceFileMap::SetSourceFileMap(std::move(map));

    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Dir1\Project.cs)"), "/dir1/Project.cs");
    EXPECT_EQ(dncdbg::SourceFileMap::Path("/dir2/Project.cs"), R"(C:\Dir2\Project.cs)");
    EXPECT_EQ(dncdbg::SourceFileMap::Path(R"(C:\Test\Project.cs)"), "/testdir/Project.cs");
}

} // unnamed namespace
