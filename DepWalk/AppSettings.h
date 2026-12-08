#pragma once

#include <Settings.h>

class AppSettings : public Settings {
public:
	BEGIN_SETTINGS(AppSettings)
		SETTING(DarkMode, 0, SettingType::Bool);
		SETTING(AlwaysOnTop, 0, SettingType::Bool);
		SETTING(Font, LOGFONT{}, SettingType::Binary);
	END_SETTINGS

	DEF_SETTING(DarkMode, int)
	DEF_SETTING(AlwaysOnTop, int)
	DEF_SETTING_MULTI(RecentFiles)
	DEF_SETTING(Font, LOGFONT)

	// a list of numbers, kept as a binary value (empty if it isn't set)
	std::vector<int> GetInts(PCWSTR name) const {
		auto it = m_settings.find(name);
		if (it == m_settings.end() || it->second.Type != SettingType::Binary)
			return {};
		auto values = reinterpret_cast<int const*>(it->second.Buffer.get());
		return std::vector<int>(values, values + it->second.Size / sizeof(int));
	}
	void SetInts(PCWSTR name, std::vector<int> const& values) {
		m_settings.erase(name);
		m_settings.insert({ name, Setting(name, values.data(), (int)(values.size() * sizeof(int))) });
	}
};
