// Unit tests for common/MiniJson.

#include "../../common/MiniJson.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

using namespace minijson;

static void TestRoundTrip()
{
	Value root = Value::MakeObject();
	root.Set("nullVal", nullptr);
	root.Set("boolT", true);
	root.Set("boolF", false);
	root.Set("intPos", static_cast<int64_t>(1234567890123LL));
	root.Set("intNeg", static_cast<int64_t>(-9876543210LL));
	root.Set("dbl", 3.14159);
	root.Set("str", std::string("hello \"world\"\n\t\\中文\xF0\x9F\x98\x80"));

	Value arr = Value::MakeArray();
	arr.Push(1);
	arr.Push("two");
	arr.Push(false);
	Value nested = Value::MakeObject();
	nested.Set("k", "v");
	arr.Push(std::move(nested));
	root.Set("arr", std::move(arr));

	// Overwrite existing key in place.
	root.Set("boolF", true);
	assert(root.Find("boolF")->AsBool() == true);

	const std::string dumped = root.Dump();
	Value parsed;
	std::string err;
	assert(Parse(dumped, parsed, &err));
	assert(parsed.IsObject());
	assert(parsed.Find("nullVal")->IsNull());
	assert(parsed.Find("boolT")->AsBool() == true);
	assert(parsed.Find("boolF")->AsBool() == true);
	assert(parsed.Find("intPos")->AsInt() == 1234567890123LL);
	assert(parsed.Find("intNeg")->AsInt() == -9876543210LL);
	assert(std::fabs(parsed.Find("dbl")->AsDouble() - 3.14159) < 1e-9);
	assert(parsed.Find("str")->AsString() == "hello \"world\"\n\t\\中文\xF0\x9F\x98\x80");
	assert(parsed.Find("arr")->IsArray());
	assert(parsed.Find("arr")->AsArray().size() == 4);
	assert(parsed.Find("arr")->AsArray()[3].Find("k")->AsString() == "v");
}

static void TestUnicodeEscapes()
{
	Value v;
	std::string err;
	// \u4e2d\u6587 = 中文, \uD83D\uDE00 = 😀
	assert(Parse("\"\\u4e2d\\u6587\\uD83D\\uDE00\"", v, &err));
	assert(v.IsString());
	assert(v.AsString() == "\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x98\x80");
}

static void TestErrors()
{
	const char* bad[] = {
		"",
		"   ",
		"{",
		"[1, 2,]",
		"{\"a\": 1} trailing",
		"\"unterminated",
		"\"bad\\xescape\"",
		"\"raw\nnewline\"",
		"\"\\uD83D\"",            // lone high surrogate
		"\"\\uDE00\"",            // lone low surrogate
		"\"\\uD83D\\u0041\"",     // invalid low surrogate
		"01",                     // leading zero
		"1.",                     // missing fraction
		"1e",                     // missing exponent
		"tru",
		"nul",
	};
	for (const char* s : bad) {
		Value v;
		std::string err;
		const bool ok = Parse(s, v, &err);
		assert(!ok);
		assert(!err.empty());
	}

	// Nesting depth limit.
	std::string deep(100, '[');
	deep.append(100, ']');
	Value v;
	std::string err;
	assert(!Parse(deep, v, &err, 32));
}

int main()
{
	TestRoundTrip();
	TestUnicodeEscapes();
	TestErrors();
	std::printf("mini_json_test: all passed\n");
	return 0;
}
