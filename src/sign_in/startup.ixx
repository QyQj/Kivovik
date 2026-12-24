export module kivovik.startup;

import std;

export namespace kivovik::startup {
void configure(bool enable, bool loopback);
bool startHost();
std::wstring preferencesDirectory();
}

namespace kivovik::startup {
std::wstring installedDirectory();
std::wstring installFiles();
void setLogonStart(bool enabled, const std::wstring& owner, const std::wstring& directory);
}
