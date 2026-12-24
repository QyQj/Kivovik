export module kivovik.startup;

import std;

export namespace kivovik::startup {
void configureLogon(bool enable, bool loopback);
void configureHost(bool enable, bool loopback);
bool startHost();
std::wstring currentOwner();
std::wstring preferencesDirectory();
bool installedRuntime();
}

namespace kivovik::startup {
std::wstring installedDirectory();
std::wstring installFiles();
void setLogonStart(bool enabled, const std::wstring& owner, const std::wstring& directory);
}
