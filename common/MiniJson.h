// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Lightweight, zero-dependency JSON parser and serializer for local API,
// MCP, CLI, and audit logs. Platform independent; unit tested in
// tests/mini_json.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace minijson {

class Value {
public:
	enum class Type : uint8_t {
		Null,
		Bool,
		Int,
		Double,
		String,
		Array,
		Object,
	};

	using Array = std::vector<Value>;
	using Object = std::vector<std::pair<std::string, Value>>;

	Value() = default;
	Value(std::nullptr_t) : m_type(Type::Null) {}
	Value(bool b) : m_type(Type::Bool), m_bool(b) {}
	Value(int i) : m_type(Type::Int), m_int(i) {}
	Value(int64_t i) : m_type(Type::Int), m_int(i) {}
	Value(uint32_t i) : m_type(Type::Int), m_int(static_cast<int64_t>(i)) {}
	Value(double d) : m_type(Type::Double), m_double(d) {}
	Value(const char* s) : m_type(Type::String), m_str(s ? s : "") {}
	Value(std::string s) : m_type(Type::String), m_str(std::move(s)) {}
	Value(Array a) : m_type(Type::Array), m_arr(std::move(a)) {}
	Value(Object o) : m_type(Type::Object), m_obj(std::move(o)) {}

	static Value MakeArray() { return Value(Array{}); }
	static Value MakeObject() { return Value(Object{}); }

	Type GetType() const { return m_type; }
	bool IsNull() const { return m_type == Type::Null; }
	bool IsBool() const { return m_type == Type::Bool; }
	bool IsInt() const { return m_type == Type::Int; }
	bool IsDouble() const { return m_type == Type::Double; }
	bool IsNumber() const { return m_type == Type::Int || m_type == Type::Double; }
	bool IsString() const { return m_type == Type::String; }
	bool IsArray() const { return m_type == Type::Array; }
	bool IsObject() const { return m_type == Type::Object; }

	bool AsBool(bool def = false) const { return IsBool() ? m_bool : def; }
	int64_t AsInt(int64_t def = 0) const
	{
		if (IsInt())
			return m_int;
		if (IsDouble())
			return static_cast<int64_t>(m_double);
		return def;
	}
	double AsDouble(double def = 0.0) const
	{
		if (IsDouble())
			return m_double;
		if (IsInt())
			return static_cast<double>(m_int);
		return def;
	}
	const std::string& AsString() const { return m_str; }
	std::string AsStringOr(const std::string& def) const { return IsString() ? m_str : def; }
	const Array& AsArray() const { return m_arr; }
	Array& AsArray() { return m_arr; }
	const Object& AsObject() const { return m_obj; }
	Object& AsObject() { return m_obj; }

	// Array helpers.
	void Push(Value v)
	{
		if (m_type != Type::Array) {
			*this = MakeArray();
		}
		m_arr.push_back(std::move(v));
	}

	// Object helpers (preserves insertion order; updates in place if key exists).
	const Value* Find(const std::string& key) const;
	Value* Find(const std::string& key);
	bool Has(const std::string& key) const { return Find(key) != nullptr; }
	void Set(const std::string& key, Value v);

	std::string Dump() const;

private:
	Type m_type = Type::Null;
	bool m_bool = false;
	int64_t m_int = 0;
	double m_double = 0.0;
	std::string m_str;
	Array m_arr;
	Object m_obj;
};

// Parse UTF-8 JSON into `out`. Rejects trailing non-whitespace tokens and
// nesting deeper than `maxDepth`. On failure, `error` (if non-null) explains why.
bool Parse(const std::string& text, Value& out, std::string* error = nullptr, int maxDepth = 64);

// Escape a UTF-8 string as a JSON string literal (including surrounding quotes).
std::string EscapeString(const std::string& s);

} // namespace minijson
