#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <format>

//
// Writes JSON text, indented by tabs. Members of an object take a key; elements of an array take none (an empty key).
// The calls must nest: every Begin has its End
//
class JsonWriter {
public:
	JsonWriter& BeginObject(std::wstring_view key = {}) {
		Open(key, L'{');
		return *this;
	}
	JsonWriter& EndObject() {
		Close(L'}');
		return *this;
	}
	JsonWriter& BeginArray(std::wstring_view key = {}) {
		Open(key, L'[');
		return *this;
	}
	JsonWriter& EndArray() {
		Close(L']');
		return *this;
	}
	JsonWriter& String(std::wstring_view key, std::wstring_view text) {
		Member(key);
		m_Text += Quote(text);
		return *this;
	}
	JsonWriter& Number(std::wstring_view key, long long value) {
		Member(key);
		m_Text += std::to_wstring(value);
		return *this;
	}
	JsonWriter& Bool(std::wstring_view key, bool value) {
		Member(key);
		m_Text += value ? L"true" : L"false";
		return *this;
	}
	JsonWriter& Null(std::wstring_view key) {
		Member(key);
		m_Text += L"null";
		return *this;
	}

	// the text, once every object and array is closed
	std::wstring const& Text() const {
		return m_Text;
	}

	// a JSON string: quoted, with quotes, backslashes and control characters escaped
	static std::wstring Quote(std::wstring_view text) {
		std::wstring out = L"\"";
		for (auto ch : text) {
			switch (ch) {
				case L'"': out += L"\\\""; break;
				case L'\\': out += L"\\\\"; break;
				case L'\b': out += L"\\b"; break;
				case L'\f': out += L"\\f"; break;
				case L'\n': out += L"\\n"; break;
				case L'\r': out += L"\\r"; break;
				case L'\t': out += L"\\t"; break;
				default:
					if (ch < 0x20)
						out += std::format(L"\\u{:04x}", (unsigned)ch);
					else
						out += ch;
			}
		}
		return out + L"\"";
	}

private:
	void Member(std::wstring_view key) {
		if (!m_Levels.empty()) {
			if (m_Levels.back())
				m_Text += L',';
			m_Levels.back() = true;
			m_Text += L"\r\n";
			m_Text.append(m_Levels.size(), L'\t');
		}
		if (!key.empty())
			m_Text += Quote(key) + L": ";
	}
	void Open(std::wstring_view key, wchar_t bracket) {
		Member(key);
		m_Text += bracket;
		m_Levels.push_back(false);
	}
	void Close(wchar_t bracket) {
		bool any = m_Levels.back();
		m_Levels.pop_back();
		if (any) {
			m_Text += L"\r\n";
			m_Text.append(m_Levels.size(), L'\t');
		}
		m_Text += bracket;
		if (m_Levels.empty())
			m_Text += L"\r\n";
	}

	std::wstring m_Text;
	std::vector<bool> m_Levels;	// for each open object and array, whether it has a member yet
};
