// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#ifdef DEBUG_INTERNAL_TESTS

#include <json/json.hpp>
#include <cassert>
#include <string>

void RunInternalTests() // NOLINT(misc-use-internal-linkage)
{
    // nlohmann/json has internal dump serializer and cares about escaped characters
    {
        nlohmann::json testj;
        testj.emplace("test", std::string("te\023st\nte\023st\nte\023st\nte\023st\nte\023st234\n"));
        const std::string expected(R"({"test":"te\u0013st\nte\u0013st\nte\u0013st\nte\u0013st\nte\u0013st234\n"})");
        assert(testj.dump() == expected);
    }
}

#endif // DEBUG_INTERNAL_TESTS
