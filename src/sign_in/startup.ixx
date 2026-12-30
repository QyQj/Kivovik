export module kivovik.startup;

import std;

export namespace kivovik::startup {
bool trayStartupEnabled();
bool upgradeRequested();
bool canResumeTray(std::string_view owner);
void setTrayStartup(bool enabled);
void configureHost(bool enable, bool loopback);
bool startHost();
std::wstring currentOwner();
std::filesystem::path hostSettingsExecutable();
std::wstring preferencesDirectory();
bool installedRuntime();
}

namespace kivovik::startup {
std::wstring installFiles();
}
