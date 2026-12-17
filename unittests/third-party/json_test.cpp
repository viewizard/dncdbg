// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

#include <cstdint>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <limits>
#include <string>
#include <vector>

namespace
{

TEST(JsonTest, DefaultConstructedIsNull)
{
    const nlohmann::json j;
    EXPECT_TRUE(j.is_null());
    EXPECT_EQ(j.dump(), "null");
}

TEST(JsonTest, ScalarTypesAreDetected)
{
    EXPECT_TRUE(nlohmann::json(true).is_boolean());
    EXPECT_TRUE(nlohmann::json(42).is_number_integer());
    EXPECT_TRUE(nlohmann::json(1.5).is_number_float());
    EXPECT_TRUE(nlohmann::json("text").is_string());
    EXPECT_TRUE(nlohmann::json::array().is_array());
    EXPECT_TRUE(nlohmann::json::object().is_object());
}

TEST(JsonTest, ScalarValuesDump)
{
    EXPECT_EQ(nlohmann::json(true).dump(), "true");
    EXPECT_EQ(nlohmann::json(false).dump(), "false");
    EXPECT_EQ(nlohmann::json(-17).dump(), "-17");
    EXPECT_EQ(nlohmann::json(1.5).dump(), "1.5");
    EXPECT_EQ(nlohmann::json("text").dump(), "\"text\"");
}

TEST(JsonTest, IntegerLimitsRoundTrip)
{
    const auto max = std::numeric_limits<int64_t>::max();
    const auto min = std::numeric_limits<int64_t>::min();

    EXPECT_EQ(nlohmann::json(max).dump(), "9223372036854775807");
    EXPECT_EQ(nlohmann::json(min).dump(), "-9223372036854775808");
    EXPECT_EQ(nlohmann::json::parse("9223372036854775807").get<int64_t>(), max);
    EXPECT_EQ(nlohmann::json::parse("-9223372036854775808").get<int64_t>(), min);
}

TEST(JsonTest, ObjectKeysAreSortedByDefault)
{
    nlohmann::json j;
    j["b"] = 1;
    j["a"] = 2;
    j["c"] = 3;
    EXPECT_EQ(j.dump(), R"({"a":2,"b":1,"c":3})");
}

TEST(JsonTest, OrderedJsonPreservesInsertionOrder)
{
    nlohmann::ordered_json j;
    j["b"] = 1;
    j["a"] = 2;
    j["c"] = 3;
    EXPECT_EQ(j.dump(), R"({"b":1,"a":2,"c":3})");
}

TEST(JsonTest, ArrayDumps)
{
    nlohmann::json j = {1, "two", nullptr, true};
    EXPECT_TRUE(j.is_array());
    EXPECT_EQ(j.size(), 4u);
    EXPECT_EQ(j.dump(), R"([1,"two",null,true])");
}

// nlohmann/json has internal dump serializer and cares about escaped characters
TEST(JsonTest, DumpEscapesControlCharacters)
{
    nlohmann::json testj;
    testj.emplace("test", std::string("te\023st\nte\023st\nte\023st\nte\023st\nte\023st234\n"));
    const std::string expected(R"({"test":"te\u0013st\nte\u0013st\nte\u0013st\nte\u0013st\nte\u0013st234\n"})");
    EXPECT_EQ(testj.dump(), expected);
}

TEST(JsonTest, DumpEscapesQuotesBackslashesAndWhitespace)
{
    const nlohmann::json quoted = "say \"hi\"";
    const std::string quotedExpected = "\"say \\\"hi\\\"\"";
    EXPECT_EQ(quoted.dump(), quotedExpected);

    const nlohmann::json backslash = "a\\b";
    const std::string backslashExpected = "\"a\\\\b\"";
    EXPECT_EQ(backslash.dump(), backslashExpected);

    const nlohmann::json whitespace = "\t\r\b\f";
    const std::string whitespaceExpected = "\"\\t\\r\\b\\f\"";
    EXPECT_EQ(whitespace.dump(), whitespaceExpected);
}

TEST(JsonTest, DumpWithEnsureAsciiEscapesNonAscii)
{
    const nlohmann::json j = "\xD0\xBF\xD1\x80"; // "пр" in UTF-8
    EXPECT_EQ(j.dump(), "\"\xD0\xBF\xD1\x80\"");
    const std::string escapedExpected = "\"\\u043f\\u0440\"";
    EXPECT_EQ(j.dump(-1, ' ', true), escapedExpected);
}

TEST(JsonTest, DumpRejectsInvalidUtf8)
{
    const nlohmann::json j = std::string("\xFF");
    EXPECT_THROW(j.dump(), nlohmann::json::type_error);
}

TEST(JsonTest, PrettyDumpUsesIndent)
{
    const nlohmann::json j = {{"a", 1}, {"b", {2, 3}}};
    const std::string expected = "{\n"
                                 "  \"a\": 1,\n"
                                 "  \"b\": [\n"
                                 "    2,\n"
                                 "    3\n"
                                 "  ]\n"
                                 "}";
    EXPECT_EQ(j.dump(2), expected);
}

TEST(JsonTest, ParseObjectAndAccessValues)
{
    const auto j = nlohmann::json::parse(R"({"name":"dncdbg","port":4711,"enabled":true,"ratio":0.25})");
    EXPECT_EQ(j.at("name").get<std::string>(), "dncdbg");
    EXPECT_EQ(j.at("port").get<int>(), 4711);
    EXPECT_TRUE(j.at("enabled").get<bool>());
    EXPECT_DOUBLE_EQ(j.at("ratio").get<double>(), 0.25);
}

TEST(JsonTest, ParseUnescapesStrings)
{
    const auto j = nlohmann::json::parse(R"("\u0041\n\t\"\\")");
    EXPECT_EQ(j.get<std::string>(), std::string("A\n\t\"\\"));
}

TEST(JsonTest, ParseNestedStructure)
{
    const auto j = nlohmann::json::parse(R"({"items":[{"id":1},{"id":2}]})");
    ASSERT_TRUE(j.contains("items"));
    ASSERT_EQ(j.at("items").size(), 2u);
    EXPECT_EQ(j.at("items")[1].at("id").get<int>(), 2);
}

TEST(JsonTest, ParseInvalidInputThrows)
{
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("{")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("[1,]")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("")), nlohmann::json::parse_error);
}

TEST(JsonTest, ParseWithoutExceptionsReturnsDiscarded)
{
    const auto j = nlohmann::json::parse("{", nullptr, false);
    EXPECT_TRUE(j.is_discarded());
}

TEST(JsonTest, ParseAllowsComments)
{
    const auto j = nlohmann::json::parse("// line comment\n{ /* block */ \"a\": 1 }", nullptr, true, true);
    EXPECT_EQ(j.at("a").get<int>(), 1);
}

TEST(JsonTest, RoundTripPreservesValue)
{
    const std::string text = R"({"arr":[1,2.5,"x",null,false],"obj":{"k":"v"}})";
    const auto j = nlohmann::json::parse(text);
    EXPECT_EQ(j.dump(), text);
    EXPECT_EQ(nlohmann::json::parse(j.dump()), j);
}

TEST(JsonTest, WrongTypeAccessThrows)
{
    const nlohmann::json j = "not a number";
    EXPECT_THROW(j.get<int>(), nlohmann::json::type_error);
}

TEST(JsonTest, MissingKeyAtThrowsAndValueReturnsDefault)
{
    const auto j = nlohmann::json::parse(R"({"a":1})");
    EXPECT_THROW(j.at("missing"), nlohmann::json::out_of_range);
    EXPECT_EQ(j.value("missing", 42), 42);
    EXPECT_EQ(j.value("a", 42), 1);
}

TEST(JsonTest, OperatorBracketCreatesMissingKey)
{
    nlohmann::json j;
    EXPECT_TRUE(j["created"].is_null());
    EXPECT_TRUE(j.is_object());
    EXPECT_TRUE(j.contains("created"));
}

TEST(JsonTest, ContainsAndErase)
{
    auto j = nlohmann::json::parse(R"({"a":1,"b":2})");
    EXPECT_TRUE(j.contains("a"));
    EXPECT_EQ(j.erase("a"), 1u);
    EXPECT_FALSE(j.contains("a"));
    EXPECT_EQ(j.dump(), R"({"b":2})");
}

TEST(JsonTest, ArrayPushBackAndIterate)
{
    nlohmann::json j = nlohmann::json::array();
    j.push_back(1);
    j.push_back("two");
    j.push_back(3.0);

    std::vector<std::string> types;
    for (const auto &item : j)
    {
        types.push_back(item.type_name());
    }
    const std::vector<std::string> expected{"number", "string", "number"};
    EXPECT_EQ(types, expected);
}

TEST(JsonTest, JsonPointerResolvesNestedValue)
{
    const auto j = nlohmann::json::parse(R"({"a":{"b":[10,20,30]}})");
    EXPECT_EQ(j.at(nlohmann::json::json_pointer("/a/b/2")).get<int>(), 30);
    EXPECT_EQ(j.value(nlohmann::json::json_pointer("/a/b/0"), 0), 10);
}

TEST(JsonTest, EqualityComparesStructure)
{
    const auto a = nlohmann::json::parse(R"({"x":[1,2]})");
    const auto b = nlohmann::json::parse(R"({ "x" : [ 1 , 2 ] })");
    const auto c = nlohmann::json::parse(R"({"x":[2,1]})");
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
}

} // unnamed namespace
