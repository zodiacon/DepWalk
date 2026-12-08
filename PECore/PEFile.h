#pragma once

#include <string>
#include <string_view>
#include <vector>
#include "libpe.h"
#include <cassert>

class PEFile {
public:
	PEFile() = default;
	PEFile(PEFile&&) = default;

	PEFile(PEFile const&) = delete;
	PEFile& operator=(PEFile const&) = delete;

	bool Open(std::wstring_view path);
	void Close();

	std::wstring const& GetPath() const;
	uint32_t GetFileSize() const;

	// libpe unmaps the file once it has parsed it (everything is parsed then, and copied): there's nothing to read
	// from afterwards, and these read zeros (Read returns false). Use what the Get* methods of libpe return
	bool Read(uint32_t offset, uint32_t size, void* buffer) const;
	template<typename T>
	T Read(uint32_t offset) const {
		T value;
		Read(offset, sizeof(T), &value);
		return value;
	}

	const BYTE* GetData() const;
	std::span<const std::byte> GetSpan(uint32_t offset, uint32_t size) const;

	libpe::Ilibpe* operator->() const;

	operator bool() const;

private:
	libpe::IlibpePtr m_pe{ libpe::Createlibpe() };
	std::wstring m_Path;
};

