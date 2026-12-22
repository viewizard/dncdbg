// Copyright (c) 2026 Mikhail Kurinnoi
// Distributed under the MIT License.
// See the LICENSE file in the project root for more information.

// The tests cover the nlohmann::json and nlohmann::ordered_json functionality used by the
// project: type queries, parsing, serialization, element access, JSON pointers and container
// conversions. The library is header-only and depends only on the standard library.

#include <cstdint>
#include <gtest/gtest.h>
#include <json/json.hpp>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace
{

// ---------------------------------------------------------------------------
// Values and types
// ---------------------------------------------------------------------------

TEST(JsonTest, DefaultConstructedIsNull)
{
    const nlohmann::json j;
    EXPECT_TRUE(j.is_null());
    EXPECT_EQ(j.dump(), "null");
    EXPECT_STREQ(j.type_name(), "null");
}

TEST(JsonTest, ScalarTypesAreDetected)
{
    EXPECT_TRUE(nlohmann::json(true).is_boolean());
    EXPECT_TRUE(nlohmann::json(int32_t{42}).is_number_integer());
    EXPECT_FALSE(nlohmann::json(int32_t{42}).is_number_unsigned());
    EXPECT_TRUE(nlohmann::json(uint32_t{42}).is_number_unsigned());
    // An unsigned number is also an integer; only a floating-point number is not.
    EXPECT_TRUE(nlohmann::json(uint32_t{42}).is_number_integer());
    EXPECT_TRUE(nlohmann::json(1.5).is_number_float());
    EXPECT_FALSE(nlohmann::json(1.5).is_number_integer());
    EXPECT_TRUE(nlohmann::json("text").is_string());
}

TEST(JsonTest, StructuredTypesAreDetected)
{
    EXPECT_TRUE(nlohmann::json::array().is_array());
    EXPECT_TRUE(nlohmann::json::object().is_object());
    EXPECT_TRUE(nlohmann::json::array().is_structured());
    EXPECT_TRUE(nlohmann::json::object().is_structured());
    EXPECT_FALSE(nlohmann::json("text").is_structured());
    EXPECT_FALSE(nlohmann::json(int32_t{42}).is_structured());
}

TEST(JsonTest, TypeNamesDescribeValueTypes)
{
    EXPECT_STREQ(nlohmann::json().type_name(), "null");
    EXPECT_STREQ(nlohmann::json(true).type_name(), "boolean");
    EXPECT_STREQ(nlohmann::json(int32_t{42}).type_name(), "number");
    EXPECT_STREQ(nlohmann::json(1.5).type_name(), "number");
    EXPECT_STREQ(nlohmann::json("text").type_name(), "string");
    EXPECT_STREQ(nlohmann::json::array().type_name(), "array");
    EXPECT_STREQ(nlohmann::json::object().type_name(), "object");
    EXPECT_STREQ(nlohmann::json::parse("{", nullptr, false).type_name(), "discarded");
}

TEST(JsonTest, ScalarValuesDump)
{
    EXPECT_EQ(nlohmann::json(true).dump(), "true");
    EXPECT_EQ(nlohmann::json(false).dump(), "false");
    EXPECT_EQ(nlohmann::json(int32_t{-17}).dump(), "-17");
    EXPECT_EQ(nlohmann::json(uint32_t{17}).dump(), "17");
    EXPECT_EQ(nlohmann::json(1.5).dump(), "1.5");
    // A floating-point value keeps its decimal point, even when its fractional part is zero.
    EXPECT_EQ(nlohmann::json(1.0).dump(), "1.0");
    EXPECT_EQ(nlohmann::json("text").dump(), R"("text")");
}

TEST(JsonTest, IntegerLimitsRoundTrip)
{
    const auto maxInt64 = std::numeric_limits<int64_t>::max();
    const auto minInt64 = std::numeric_limits<int64_t>::min();
    const auto maxUint64 = std::numeric_limits<uint64_t>::max();

    EXPECT_EQ(nlohmann::json(maxInt64).dump(), "9223372036854775807");
    EXPECT_EQ(nlohmann::json(minInt64).dump(), "-9223372036854775808");
    EXPECT_EQ(nlohmann::json(maxUint64).dump(), "18446744073709551615");

    EXPECT_EQ(nlohmann::json::parse("9223372036854775807").get<int64_t>(), maxInt64);
    EXPECT_EQ(nlohmann::json::parse("-9223372036854775808").get<int64_t>(), minInt64);
    EXPECT_EQ(nlohmann::json::parse("18446744073709551615").get<uint64_t>(), maxUint64);
}

TEST(JsonTest, IntegerOverflowIsStoredAsFloatingPoint)
{
    // A number that does not fit uint64_t is parsed as a double instead of being rejected.
    const auto j = nlohmann::json::parse("18446744073709551616");
    EXPECT_TRUE(j.is_number_float());
    EXPECT_DOUBLE_EQ(j.get<double>(), 18446744073709551616.0);
}

// ---------------------------------------------------------------------------
// Objects and arrays
// ---------------------------------------------------------------------------

TEST(JsonTest, ObjectKeysAreSortedByDefault)
{
    // nlohmann::json stores an object in std::map, so the keys are serialized in ascending order.
    nlohmann::json j = nlohmann::json::object();
    j.emplace("b", 1);
    j.emplace("a", 2);
    j.emplace("c", 3);
    EXPECT_EQ(j.dump(), R"({"a":2,"b":1,"c":3})");
}

TEST(JsonTest, OrderedJsonPreservesInsertionOrder)
{
    nlohmann::ordered_json j = nlohmann::ordered_json::object();
    j.emplace("b", 1);
    j.emplace("a", 2);
    j.emplace("c", 3);
    EXPECT_EQ(j.dump(), R"({"b":1,"a":2,"c":3})");

    // Erasing a key keeps the order of the remaining keys.
    EXPECT_EQ(j.erase("a"), 1U);
    EXPECT_EQ(j.dump(), R"({"b":1,"c":3})");
}

TEST(JsonTest, OrderedJsonParsePreservesKeyOrder)
{
    // The launchSettings.json profiles are read from an ordered_json to keep their order.
    const auto j = nlohmann::ordered_json::parse(R"({"z":1,"a":2,"m":3})");
    EXPECT_EQ(j.dump(), R"({"z":1,"a":2,"m":3})");

    std::vector<std::string> keys;
    for (const auto &item : j.items())
    {
        keys.emplace_back(item.key());
    }
    const std::vector<std::string> expected{"z", "a", "m"};
    EXPECT_EQ(keys, expected);
}

TEST(JsonTest, FindReturnsElementOrEnd)
{
    const auto j = nlohmann::json::parse(R"({"a":1,"b":2})");
    const auto found = j.find("b");
    ASSERT_NE(found, j.cend());
    EXPECT_EQ(*found, 2);
    EXPECT_EQ(j.find("missing"), j.cend());
}

TEST(JsonTest, ItemsIteratesKeysAndValues)
{
    const auto j = nlohmann::json::parse(R"({"b":2,"a":1})");
    std::vector<std::string> entries;
    for (const auto &[key, value] : j.items())
    {
        entries.emplace_back(key + "=" + value.dump());
    }
    // The plain json object iterates in key order.
    const std::vector<std::string> expected{"a=1", "b=2"};
    EXPECT_EQ(entries, expected);
}

TEST(JsonTest, EmplaceDoesNotOverwriteExistingKey)
{
    nlohmann::json j = nlohmann::json::object();
    const auto inserted = j.emplace("a", 1);
    EXPECT_TRUE(inserted.second);

    // An existing key is not overwritten; the returned iterator refers to the existing value.
    const auto duplicate = j.emplace("a", 2);
    EXPECT_FALSE(duplicate.second);
    EXPECT_EQ(duplicate.first.value(), 1);
    EXPECT_EQ(j.dump(), R"({"a":1})");
}

TEST(JsonTest, EmplaceReturnsIteratorToInsertedValue)
{
    // The DAP code builds nested values by emplacing an initial value and then using the
    // returned iterator: emplace(key, json::array()).first.value().
    nlohmann::json j = nlohmann::json::object();
    nlohmann::json &items = j.emplace("items", nlohmann::json::array()).first.value();
    items.emplace_back(nlohmann::json::object());
    items.back().emplace("id", 1);
    EXPECT_EQ(j.dump(), R"({"items":[{"id":1}]})");
}

TEST(JsonTest, ContainsAndErase)
{
    auto j = nlohmann::json::parse(R"({"a":1,"b":2})");
    EXPECT_TRUE(j.contains("a"));
    EXPECT_EQ(j.erase("a"), 1U);
    EXPECT_FALSE(j.contains("a"));
    EXPECT_EQ(j.dump(), R"({"b":2})");

    // Erasing a missing key does nothing and reports zero erased elements.
    EXPECT_EQ(j.erase("a"), 0U);
    EXPECT_EQ(j.dump(), R"({"b":2})");
}

TEST(JsonTest, CopyIsDeep)
{
    const auto original = nlohmann::json::parse(R"({"nested":{"value":1}})");
    auto copy = original;
    copy.at("nested").at("value") = 2;
    EXPECT_EQ(original.dump(), R"({"nested":{"value":1}})");
    EXPECT_EQ(copy.dump(), R"({"nested":{"value":2}})");
}

TEST(JsonTest, ArrayDumps)
{
    const nlohmann::json j = {1, "two", nullptr, true};
    EXPECT_TRUE(j.is_array());
    EXPECT_FALSE(j.empty());
    EXPECT_EQ(j.size(), 4U);
    EXPECT_EQ(j.dump(), R"([1,"two",null,true])");

    EXPECT_TRUE(nlohmann::json::array().empty());
    EXPECT_EQ(nlohmann::json::array().dump(), "[]");
}

TEST(JsonTest, ArrayEmplaceBackAndIterate)
{
    nlohmann::json j = nlohmann::json::array();
    j.emplace_back(1);
    j.emplace_back("two");
    j.emplace_back(nlohmann::json::object());

    std::vector<std::string> types;
    for (const auto &item : j)
    {
        types.emplace_back(item.type_name());
    }
    const std::vector<std::string> expected{"number", "string", "object"};
    EXPECT_EQ(types, expected);
}

TEST(JsonTest, ArrayEraseByIndexRemovesElement)
{
    auto j = nlohmann::json::parse("[1,2,3]");
    j.erase(1);
    EXPECT_EQ(j.dump(), "[1,3]");
    EXPECT_EQ(j.size(), 2U);
}

// ---------------------------------------------------------------------------
// Serialization
// ---------------------------------------------------------------------------

TEST(JsonTest, DumpEscapesControlCharacters)
{
    // The serializer uses the short escapes for the well-known control characters and the
    // six-character form for the remaining ones.
    nlohmann::json j;
    j.emplace("test", std::string("bell\a backspace\b formfeed\f newline\n return\r tab\t \x13"));

    const std::string expected = R"({"test":"bell\u0007 backspace\b formfeed\f newline\n return\r tab\t \u0013"})";
    EXPECT_EQ(j.dump(), expected);

    // An embedded NUL byte is escaped in the same way.
    EXPECT_EQ(nlohmann::json(std::string("a\0b", 3)).dump(), R"("a\u0000b")");
}

TEST(JsonTest, DumpEscapesQuotesAndBackslashes)
{
    const nlohmann::json quoted = "say \"hi\"";
    EXPECT_EQ(quoted.dump(), "\"say \\\"hi\\\"\"");

    const nlohmann::json backslash = "a\\b";
    EXPECT_EQ(backslash.dump(), R"("a\\b")");
}

TEST(JsonTest, DumpKeepsUtf8UnlessEnsureAsciiIsRequested)
{
    const nlohmann::json j = "\xD0\xBF\xD1\x80"; // "пр" in UTF-8
    EXPECT_EQ(j.dump(), "\"\xD0\xBF\xD1\x80\"");
    EXPECT_EQ(j.dump(-1, ' ', /*ensure_ascii*/ true), R"("\u043f\u0440")");
}

TEST(JsonTest, DumpRejectsInvalidUtf8)
{
    const nlohmann::json j = std::string("\xFF");
    EXPECT_THROW(j.dump(), nlohmann::json::type_error);
    EXPECT_THROW(j.dump(-1, ' ', /*ensure_ascii*/ true), nlohmann::json::type_error);
}

TEST(JsonTest, DumpErrorHandlerReplacesOrSkipsInvalidUtf8)
{
    const nlohmann::json j = std::string("a\xFF b");
    // The replacement character U+FFFD is written as the UTF-8 sequence EF BF BD.
    EXPECT_EQ(j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace), "\"a\xEF\xBF\xBD b\"");
    EXPECT_EQ(j.dump(-1, ' ', false, nlohmann::json::error_handler_t::ignore), "\"a b\"");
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

    // The indent character is configurable, so tabs can be used instead of spaces.
    const std::string tabExpected = "{\n"
                                    "\t\"a\": 1,\n"
                                    "\t\"b\": [\n"
                                    "\t\t2,\n"
                                    "\t\t3\n"
                                    "\t]\n"
                                    "}";
    EXPECT_EQ(j.dump(1, '\t'), tabExpected);
}

TEST(JsonTest, DetailSerializerWritesCompactJson)
{
    // The DAP message writer serializes into a reusable buffer with nlohmann's internal
    // serializer instead of dump(), which always allocates a new string (see SerializeInto()
    // in src/protocol/internal_helpers.cpp).
    const nlohmann::json j = {{"name", "dncdbg"}, {"port", 4711}};

    std::string output;
    nlohmann::detail::serializer<nlohmann::json> writer(nlohmann::detail::output_adapter<char, std::string>(output),
                                                        ' ');
    writer.dump(j, /*pretty_print*/ false, /*ensure_ascii*/ false, /*indent_step*/ 0);

    EXPECT_EQ(output, j.dump());
    EXPECT_EQ(output, R"({"name":"dncdbg","port":4711})");
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

TEST(JsonTest, ParseObjectAndAccessValues)
{
    const auto j = nlohmann::json::parse(R"({"name":"dncdbg","port":4711,"enabled":true,"ratio":0.25})");
    EXPECT_EQ(j.at("name").get<std::string>(), "dncdbg");
    EXPECT_EQ(j.at("port").get<int32_t>(), 4711);
    EXPECT_TRUE(j.at("enabled").get<bool>());
    EXPECT_DOUBLE_EQ(j.at("ratio").get<double>(), 0.25);
}

TEST(JsonTest, ParseUnescapesStrings)
{
    const auto j = nlohmann::json::parse("\"\\u0041\\n\\t\\\"\\\\\"");
    EXPECT_EQ(j.get<std::string>(), std::string("A\n\t\"\\"));
}

TEST(JsonTest, ParseNestedStructure)
{
    const auto j = nlohmann::json::parse(R"({"items":[{"id":1},{"id":2}]})");
    ASSERT_TRUE(j.contains("items"));
    ASSERT_EQ(j.at("items").size(), 2U);
    EXPECT_EQ(j.at("items").at(1).at("id").get<int32_t>(), 2);
}

TEST(JsonTest, ParseInvalidInputThrows)
{
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("{")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("[1,]")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("")), nlohmann::json::parse_error);
    // Content that follows a complete value.
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse(R"({"a":1} extra)")), nlohmann::json::parse_error);
    // The number grammar rejects leading zeros, a plus sign and a leading decimal point.
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("01")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("+1")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse(".5")), nlohmann::json::parse_error);
    // Single quotes are not string delimiters.
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("'a'")), nlohmann::json::parse_error);
    // Unescaped control characters and invalid UTF-8 bytes are not allowed in strings.
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("\"a\nb\"")), nlohmann::json::parse_error);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("\"\xFF\"")), nlohmann::json::parse_error);
}

TEST(JsonTest, ParseWithoutExceptionsReturnsDiscarded)
{
    const auto discarded = nlohmann::json::parse("{", nullptr, /*allow_exceptions*/ false);
    EXPECT_TRUE(discarded.is_discarded());
    EXPECT_STREQ(discarded.type_name(), "discarded");

    const auto valid = nlohmann::json::parse(R"({"a":1})", nullptr, /*allow_exceptions*/ false);
    EXPECT_FALSE(valid.is_discarded());
    EXPECT_EQ(valid.at("a").get<int32_t>(), 1);
}

TEST(JsonTest, ParseAllowsComments)
{
    const std::string text = "// line comment\n{ /* block */ \"a\": 1 }";
    const auto j = nlohmann::json::parse(text, nullptr, /*allow_exceptions*/ true, /*ignore_comments*/ true);
    EXPECT_EQ(j.at("a").get<int32_t>(), 1);

    // launchSettings.json is read with the same options, but into an ordered_json.
    const auto ordered =
        nlohmann::ordered_json::parse(text, nullptr, /*allow_exceptions*/ true, /*ignore_comments*/ true);
    EXPECT_EQ(ordered.at("a").get<int32_t>(), 1);

    // Comments are rejected unless they are allowed explicitly.
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse(text)), nlohmann::json::parse_error);
}

TEST(JsonTest, RoundTripPreservesValue)
{
    const std::string text = R"({"arr":[1,2.5,"x",null,false],"obj":{"k":"v"}})";
    const auto j = nlohmann::json::parse(text);
    EXPECT_EQ(j.dump(), text);
    EXPECT_EQ(nlohmann::json::parse(j.dump()), j);
}

TEST(JsonTest, AcceptValidatesInput)
{
    EXPECT_TRUE(nlohmann::json::accept(R"({"a":1})"));
    EXPECT_TRUE(nlohmann::json::accept("[1, 2]"));
    EXPECT_FALSE(nlohmann::json::accept(R"({"a":})"));
    EXPECT_FALSE(nlohmann::json::accept("{"));

    // Comments are allowed only on request.
    EXPECT_FALSE(nlohmann::json::accept("/* comment */ 1"));
    EXPECT_TRUE(nlohmann::json::accept("/* comment */ 1", /*ignore_comments*/ true));
}

// ---------------------------------------------------------------------------
// Element access
// ---------------------------------------------------------------------------

TEST(JsonTest, GetWithWrongTypeThrows)
{
    const nlohmann::json j = "not a number";
    EXPECT_THROW(j.get<int32_t>(), nlohmann::json::type_error);
    EXPECT_THROW(nlohmann::json(int32_t{1}).get<std::string>(), nlohmann::json::type_error);
    EXPECT_THROW(nlohmann::json::object().get<std::string>(), nlohmann::json::type_error);
    EXPECT_THROW(nlohmann::json::array().get<int32_t>(), nlohmann::json::type_error);
}

TEST(JsonTest, FloatingPointValueIsTruncatedToInteger)
{
    // get<int32_t>() and value() with an integer default accept a floating-point number and
    // truncate its fractional part instead of throwing.
    EXPECT_EQ(nlohmann::json(1.9).get<int32_t>(), 1);
    EXPECT_EQ(nlohmann::json::parse(R"({"port":4711.9})").value("port", 0), 4711);
}

TEST(JsonTest, MissingKeyAtThrowsAndValueReturnsDefault)
{
    const auto j = nlohmann::json::parse(R"({"a":1})");
    EXPECT_THROW(j.at("missing"), nlohmann::json::out_of_range);
    EXPECT_EQ(j.value("missing", 42), 42);
    EXPECT_EQ(j.value("a", 42), 1);

    // The default is used only for a missing key: an existing key of another type makes the
    // conversion throw, which the DAP field accessors rely on.
    EXPECT_THROW(j.value("a", std::string("default")), nlohmann::json::type_error);
}

TEST(JsonTest, AtThrowsForWrongKeyTypeOrIndex)
{
    const nlohmann::json array = {1, 2};
    EXPECT_THROW(array.at("key"), nlohmann::json::type_error);
    EXPECT_THROW(array.at(2), nlohmann::json::out_of_range);

    const nlohmann::json object = {{"key", 1}};
    EXPECT_THROW(object.at(0), nlohmann::json::type_error);
}

TEST(JsonTest, GetRefReturnsStoredValueWithoutCopying)
{
    nlohmann::json j = "text";
    const auto &text = j.get_ref<const std::string &>();
    EXPECT_EQ(text, "text");
    EXPECT_EQ(&text, j.get_ptr<const std::string *>());
    EXPECT_EQ(nlohmann::json(int32_t{1}).get_ptr<const std::string *>(), nullptr);
    EXPECT_THROW(j.get_ref<const nlohmann::json::array_t &>(), nlohmann::json::type_error);

    const nlohmann::json withArray = {{"items", {1, 2}}};
    const auto &items = withArray.at("items").get_ref<const nlohmann::json::array_t &>();
    EXPECT_EQ(items.size(), 2U);
}

TEST(JsonTest, GetToExtractsValue)
{
    const auto j = nlohmann::json::parse(R"({"name":"dncdbg"})");
    std::string name;
    j.at("name").get_to(name);
    EXPECT_EQ(name, "dncdbg");
}

// ---------------------------------------------------------------------------
// JSON pointers
// ---------------------------------------------------------------------------

TEST(JsonTest, JsonPointerResolvesNestedValue)
{
    const auto j = nlohmann::json::parse(R"({"a":{"b":[10,20,30]}})");
    EXPECT_EQ(j.at(nlohmann::json::json_pointer("/a/b/2")).get<int32_t>(), 30);
    EXPECT_EQ(j.value(nlohmann::json::json_pointer("/a/b/0"), 0), 10);
}

TEST(JsonTest, JsonPointerEscapesSlashAndTilde)
{
    // "~1" refers to a "/" inside a key and "~0" to a "~".
    const auto j = nlohmann::json::parse(R"({"m/n":1,"t~x":2})");
    EXPECT_EQ(j.at(nlohmann::json::json_pointer("/m~1n")).get<int32_t>(), 1);
    EXPECT_EQ(j.at(nlohmann::json::json_pointer("/t~0x")).get<int32_t>(), 2);
}

TEST(JsonTest, JsonPointerMissingPathThrowsAndValueReturnsDefault)
{
    const auto j = nlohmann::json::parse(R"({"a":{"b":1}})");
    const nlohmann::json::json_pointer missing("/a/z");
    EXPECT_FALSE(j.contains(missing));
    EXPECT_THROW(j.at(missing), nlohmann::json::out_of_range);
    EXPECT_EQ(j.value(missing, 7), 7);
    EXPECT_THROW(j.at(nlohmann::json::json_pointer("/a/5")), nlohmann::json::out_of_range);
}

TEST(JsonTest, JsonPointerMustStartWithSlash)
{
    EXPECT_THROW(nlohmann::json::json_pointer("a/b"), nlohmann::json::parse_error);
    EXPECT_NO_THROW(nlohmann::json::json_pointer(""));
}

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------

TEST(JsonTest, JsonConvertsToStdContainers)
{
    const auto array = nlohmann::json::parse("[1,2,3]");
    const std::vector<int32_t> expectedVector{1, 2, 3};
    EXPECT_EQ(array.get<std::vector<int32_t>>(), expectedVector);

    const auto object = nlohmann::json::parse(R"({"a":1,"b":2})");
    const auto convertedMap = object.get<std::map<std::string, int32_t>>();
    const std::map<std::string, int32_t> expectedMap{{"a", 1}, {"b", 2}};
    EXPECT_EQ(convertedMap, expectedMap);
}

TEST(JsonTest, StdContainersConvertToJson)
{
    const nlohmann::json array = std::vector<int32_t>{1, 2};
    EXPECT_EQ(array.dump(), "[1,2]");

    const nlohmann::json object = std::map<std::string, int32_t>{{"b", 2}, {"a", 1}};
    EXPECT_EQ(object.dump(), R"({"a":1,"b":2})");
}

// ---------------------------------------------------------------------------
// Comparison and errors
// ---------------------------------------------------------------------------

TEST(JsonTest, EqualityComparesStructure)
{
    const auto a = nlohmann::json::parse(R"({"x":[1,2]})");
    const auto b = nlohmann::json::parse(R"({ "x" : [ 1 , 2 ] })");
    const auto c = nlohmann::json::parse(R"({"x":[2,1]})");
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);

    // Objects are compared as key/value sets, so the key order does not matter.
    EXPECT_EQ(nlohmann::json::parse(R"({"a":1,"b":2})"), nlohmann::json::parse(R"({"b":2,"a":1})"));

    // Numbers are compared by value, even when they are stored in different number types.
    EXPECT_EQ(nlohmann::json(int32_t{1}), nlohmann::json(1.0));
    EXPECT_EQ(nlohmann::json(int64_t{1}), nlohmann::json(uint32_t{1}));

    // Values of different types are not equal.
    EXPECT_NE(nlohmann::json(int32_t{1}), nlohmann::json("1"));
    EXPECT_NE(nlohmann::json(nullptr), nlohmann::json(false));
    EXPECT_NE(nlohmann::json::array(), nlohmann::json::object());
}

TEST(JsonTest, ExceptionsAreCatchableAsJsonException)
{
    // Parsing errors of ordered_json are catchable as nlohmann::json::exception, which is what
    // the SourceLink reader relies on.
    EXPECT_THROW(static_cast<void>(nlohmann::ordered_json::parse("{")), nlohmann::json::exception);
    EXPECT_THROW(static_cast<void>(nlohmann::json::parse("{")), nlohmann::json::parse_error);
    EXPECT_THROW(nlohmann::json::object().at("missing"), nlohmann::json::out_of_range);
    EXPECT_THROW(nlohmann::json(int32_t{1}).get<std::string>(), nlohmann::json::type_error);
}

} // unnamed namespace
