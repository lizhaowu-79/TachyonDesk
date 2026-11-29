// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "MiniJson.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace minijson {

const Value* Value::Find(const std::string& key) const
{
	if (m_type != Type::Object)
		return nullptr;
	for (const auto& kv : m_obj) {
		if (kv.first == key)
			return &kv.second;
	}
	return nullptr;
}

Value* Value::Find(const std::string& key)
{
	if (m_type != Type::Object)
		return nullptr;
	for (auto& kv : m_obj) {
		if (kv.first == key)
			return &kv.second;
	}
	return nullptr;
}

void Value::Set(const std::string& key, Value v)
{
	if (m_type != Type::Object)
		*this = MakeObject();
	for (auto& kv : m_obj) {
		if (kv.first == key) {
			kv.second = std::move(v);
			return;
		}
	}
	m_obj.emplace_back(key, std::move(v));
}

static void AppendEscaped(std::string& out, const std::string& s)
{
	out.push_back('"');
	for (unsigned char c : s) {
		switch (c) {
		case '"':  out.append("\\\""); break;
		case '\\': out.append("\\\\"); break;
		case '\b': out.append("\\b"); break;
		case '\f': out.append("\\f"); break;
		case '\n': out.append("\\n"); break;
		case '\r': out.append("\\r"); break;
		case '\t': out.append("\\t"); break;
		default:
			if (c < 0x20) {
				char buf[8];
				std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
				out.append(buf);
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	out.push_back('"');
}

std::string EscapeString(const std::string& s)
{
	std::string out;
	out.reserve(s.size() + 2);
	AppendEscaped(out, s);
	return out;
}

static void DumpInto(const Value& v, std::string& out)
{
	switch (v.GetType()) {
	case Value::Type::Null:
		out.append("null");
		break;
	case Value::Type::Bool:
		out.append(v.AsBool() ? "true" : "false");
		break;
	case Value::Type::Int:
		out.append(std::to_string(v.AsInt()));
		break;
	case Value::Type::Double: {
		const double d = v.AsDouble();
		if (!std::isfinite(d)) {
			out.append("null");
		} else {
			char buf[64];
			std::snprintf(buf, sizeof(buf), "%.17g", d);
			out.append(buf);
		}
		break;
	}
	case Value::Type::String:
		AppendEscaped(out, v.AsString());
		break;
	case Value::Type::Array: {
		out.push_back('[');
		const auto& arr = v.AsArray();
		for (size_t i = 0; i < arr.size(); ++i) {
			if (i > 0)
				out.push_back(',');
			DumpInto(arr[i], out);
		}
		out.push_back(']');
		break;
	}
	case Value::Type::Object: {
		out.push_back('{');
		const auto& obj = v.AsObject();
		for (size_t i = 0; i < obj.size(); ++i) {
			if (i > 0)
				out.push_back(',');
			AppendEscaped(out, obj[i].first);
			out.push_back(':');
			DumpInto(obj[i].second, out);
		}
		out.push_back('}');
		break;
	}
	}
}

std::string Value::Dump() const
{
	std::string out;
	DumpInto(*this, out);
	return out;
}

namespace {

void AppendUtf8(std::string& out, uint32_t cp)
{
	if (cp <= 0x7Fu) {
		out.push_back(static_cast<char>(cp));
	} else if (cp <= 0x7FFu) {
		out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
	} else if (cp <= 0xFFFFu) {
		out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
	} else if (cp <= 0x10FFFFu) {
		out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
	}
}

class Parser {
public:
	Parser(const std::string& text, int maxDepth)
		: m_s(text.data()), m_len(text.size()), m_maxDepth(maxDepth)
	{
	}

	bool ParseRoot(Value& out, std::string* err)
	{
		SkipWs();
		if (!ParseValue(out, 0)) {
			if (err)
				*err = m_err;
			return false;
		}
		SkipWs();
		if (m_pos != m_len) {
			if (err)
				*err = "unexpected trailing characters";
			return false;
		}
		return true;
	}

private:
	bool Fail(const char* msg)
	{
		if (m_err.empty())
			m_err = std::string(msg) + " at offset " + std::to_string(m_pos);
		return false;
	}

	void SkipWs()
	{
		while (m_pos < m_len) {
			const char c = m_s[m_pos];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				++m_pos;
			else
				break;
		}
	}

	bool Match(const char* lit, size_t n)
	{
		if (m_len - m_pos < n)
			return false;
		for (size_t i = 0; i < n; ++i) {
			if (m_s[m_pos + i] != lit[i])
				return false;
		}
		m_pos += n;
		return true;
	}

	bool ParseHex4(uint16_t& out)
	{
		if (m_len - m_pos < 4)
			return Fail("incomplete unicode escape");
		uint16_t v = 0;
		for (int i = 0; i < 4; ++i) {
			const char c = m_s[m_pos++];
			v <<= 4;
			if (c >= '0' && c <= '9')
				v |= static_cast<uint16_t>(c - '0');
			else if (c >= 'a' && c <= 'f')
				v |= static_cast<uint16_t>(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				v |= static_cast<uint16_t>(c - 'A' + 10);
			else
				return Fail("invalid hex digit in unicode escape");
		}
		out = v;
		return true;
	}

	bool ParseString(std::string& out)
	{
		if (m_pos >= m_len || m_s[m_pos] != '"')
			return Fail("expected '\"'");
		++m_pos;
		out.clear();
		while (m_pos < m_len) {
			const unsigned char c = static_cast<unsigned char>(m_s[m_pos++]);
			if (c == '"')
				return true;
			if (c < 0x20)
				return Fail("unescaped control character in string");
			if (c != '\\') {
				out.push_back(static_cast<char>(c));
				continue;
			}
			if (m_pos >= m_len)
				return Fail("unterminated escape sequence");
			const char esc = m_s[m_pos++];
			switch (esc) {
			case '"':  out.push_back('"'); break;
			case '\\': out.push_back('\\'); break;
			case '/':  out.push_back('/'); break;
			case 'b':  out.push_back('\b'); break;
			case 'f':  out.push_back('\f'); break;
			case 'n':  out.push_back('\n'); break;
			case 'r':  out.push_back('\r'); break;
			case 't':  out.push_back('\t'); break;
			case 'u': {
				uint16_t u1 = 0;
				if (!ParseHex4(u1))
					return false;
				uint32_t cp = u1;
				if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
					if (m_len - m_pos < 2 || m_s[m_pos] != '\\' || m_s[m_pos + 1] != 'u')
						return Fail("missing low surrogate");
					m_pos += 2;
					uint16_t u2 = 0;
					if (!ParseHex4(u2))
						return false;
					if (u2 < 0xDC00u || u2 > 0xDFFFu)
						return Fail("invalid low surrogate");
					cp = 0x10000u + ((static_cast<uint32_t>(u1 - 0xD800u) << 10) |
					                 static_cast<uint32_t>(u2 - 0xDC00u));
				} else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
					return Fail("unexpected low surrogate");
				}
				AppendUtf8(out, cp);
				break;
			}
			default:
				return Fail("invalid escape character");
			}
		}
		return Fail("unterminated string");
	}

	bool ParseNumber(Value& out)
	{
		const size_t start = m_pos;
		if (m_pos < m_len && m_s[m_pos] == '-')
			++m_pos;
		if (m_pos >= m_len)
			return Fail("incomplete number");
		if (m_s[m_pos] == '0') {
			++m_pos;
		} else if (m_s[m_pos] >= '1' && m_s[m_pos] <= '9') {
			while (m_pos < m_len && m_s[m_pos] >= '0' && m_s[m_pos] <= '9')
				++m_pos;
		} else {
			return Fail("invalid number");
		}

		bool isFloat = false;
		if (m_pos < m_len && m_s[m_pos] == '.') {
			isFloat = true;
			++m_pos;
			if (m_pos >= m_len || m_s[m_pos] < '0' || m_s[m_pos] > '9')
				return Fail("invalid fraction in number");
			while (m_pos < m_len && m_s[m_pos] >= '0' && m_s[m_pos] <= '9')
				++m_pos;
		}
		if (m_pos < m_len && (m_s[m_pos] == 'e' || m_s[m_pos] == 'E')) {
			isFloat = true;
			++m_pos;
			if (m_pos < m_len && (m_s[m_pos] == '+' || m_s[m_pos] == '-'))
				++m_pos;
			if (m_pos >= m_len || m_s[m_pos] < '0' || m_s[m_pos] > '9')
				return Fail("invalid exponent in number");
			while (m_pos < m_len && m_s[m_pos] >= '0' && m_s[m_pos] <= '9')
				++m_pos;
		}

		const std::string token(m_s + start, m_pos - start);
		if (!isFloat) {
			char* end = nullptr;
			errno = 0;
			const long long v = std::strtoll(token.c_str(), &end, 10);
			if (errno == 0 && end == token.c_str() + token.size()) {
				out = Value(static_cast<int64_t>(v));
				return true;
			}
		}
		char* end = nullptr;
		errno = 0;
		const double d = std::strtod(token.c_str(), &end);
		if (errno != 0 || end != token.c_str() + token.size() || !std::isfinite(d))
			return Fail("number out of range");
		out = Value(d);
		return true;
	}

	bool ParseArray(Value& out, int depth)
	{
		++m_pos; // '['
		Value::Array arr;
		SkipWs();
		if (m_pos < m_len && m_s[m_pos] == ']') {
			++m_pos;
			out = Value(std::move(arr));
			return true;
		}
		while (true) {
			SkipWs();
			Value elem;
			if (!ParseValue(elem, depth + 1))
				return false;
			arr.push_back(std::move(elem));
			SkipWs();
			if (m_pos >= m_len)
				return Fail("unterminated array");
			if (m_s[m_pos] == ']') {
				++m_pos;
				out = Value(std::move(arr));
				return true;
			}
			if (m_s[m_pos] != ',')
				return Fail("expected ',' or ']' in array");
			++m_pos;
		}
	}

	bool ParseObject(Value& out, int depth)
	{
		++m_pos; // '{'
		Value obj = Value::MakeObject();
		SkipWs();
		if (m_pos < m_len && m_s[m_pos] == '}') {
			++m_pos;
			out = std::move(obj);
			return true;
		}
		while (true) {
			SkipWs();
			std::string key;
			if (!ParseString(key))
				return false;
			SkipWs();
			if (m_pos >= m_len || m_s[m_pos] != ':')
				return Fail("expected ':' after object key");
			++m_pos;
			SkipWs();
			Value val;
			if (!ParseValue(val, depth + 1))
				return false;
			obj.Set(key, std::move(val));
			SkipWs();
			if (m_pos >= m_len)
				return Fail("unterminated object");
			if (m_s[m_pos] == '}') {
				++m_pos;
				out = std::move(obj);
				return true;
			}
			if (m_s[m_pos] != ',')
				return Fail("expected ',' or '}' in object");
			++m_pos;
		}
	}

	bool ParseValue(Value& out, int depth)
	{
		if (depth > m_maxDepth)
			return Fail("maximum nesting depth exceeded");
		if (m_pos >= m_len)
			return Fail("unexpected end of input");
		const char c = m_s[m_pos];
		if (c == '{')
			return ParseObject(out, depth);
		if (c == '[')
			return ParseArray(out, depth);
		if (c == '"') {
			std::string s;
			if (!ParseString(s))
				return false;
			out = Value(std::move(s));
			return true;
		}
		if (c == 't') {
			if (!Match("true", 4))
				return Fail("invalid literal");
			out = Value(true);
			return true;
		}
		if (c == 'f') {
			if (!Match("false", 5))
				return Fail("invalid literal");
			out = Value(false);
			return true;
		}
		if (c == 'n') {
			if (!Match("null", 4))
				return Fail("invalid literal");
			out = Value(nullptr);
			return true;
		}
		if (c == '-' || (c >= '0' && c <= '9'))
			return ParseNumber(out);
		return Fail("unexpected character");
	}

	const char* m_s;
	size_t m_len;
	size_t m_pos = 0;
	int m_maxDepth;
	std::string m_err;
};

} // namespace

bool Parse(const std::string& text, Value& out, std::string* error, int maxDepth)
{
	Parser p(text, maxDepth);
	return p.ParseRoot(out, error);
}

} // namespace minijson
