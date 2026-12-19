export module kivovik.shell_folder;

import std;

export namespace kivovik::files {
// Capture the window at the gesture. Resolve its folder on the file worker.
std::uintptr_t shellWindow(int x = -1, int y = -1);
std::wstring shellDirectory(std::uintptr_t window);
}