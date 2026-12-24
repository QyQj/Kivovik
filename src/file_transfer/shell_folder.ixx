export module kivovik.shell_folder;

import std;

export namespace kivovik::files {
// Pin the visible folder view without calling COM inside a low-level keyboard hook.
std::uintptr_t shellView(int x = -1, int y = -1);
std::uintptr_t shellViewAt(int screenX, int screenY);
std::wstring shellDirectory(std::uintptr_t view);
}