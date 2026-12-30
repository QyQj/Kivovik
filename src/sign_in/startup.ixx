export module kivovik.startup;

import std;

export namespace kivovik::startup {
bool trayStartupEnabled();
void setTrayStartup(bool enabled);
void configureHost(bool enable, bool loopback);
bool startHost();
std::wstring currentOwner();
std::wstring preferencesDirectory();
bool installedRuntime();
}

namespace kivovik::startup {
std::wstring installFiles();
}
