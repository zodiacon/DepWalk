#include "pch.h"
#include "RecentFilesManager.h"

namespace {
	// paths are compared in any case, as Windows does
	auto SamePath(std::wstring const& file) {
		return [&](std::wstring const& other) { return _wcsicmp(other.c_str(), file.c_str()) == 0; };
	}
}

void RecentFilesManager::AddFile(std::wstring const& path) {
	auto file = path;	// in case it's one of the list's
	std::erase_if(m_files, SamePath(file));
	m_files.insert(m_files.begin(), std::move(file));
	if (m_files.size() > m_maxFiles)
		m_files.resize(m_maxFiles);
}

bool RecentFilesManager::RemoveFile(std::wstring const& file) {
	return std::erase_if(m_files, SamePath(file)) > 0;
}

std::vector<std::wstring> const& RecentFilesManager::Files() const {
	return m_files;
}

bool RecentFilesManager::IsEmpty() const {
	return m_files.empty();
}

void RecentFilesManager::Set(std::vector<std::wstring> files) {
	m_files = std::move(files);
	if (m_files.size() > m_maxFiles)
		m_files.resize(m_maxFiles);
}
