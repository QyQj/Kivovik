module;
#include <windows.h>
#include <QSize>
#include <QScopeGuard>

module kivovik.video:desktop_cursor;

namespace kivovik {

void drawDesktopCursor(HDC target, int sourceWidth, int sourceHeight, QSize frameSize)
{
    CURSORINFO cursor{sizeof(CURSORINFO)};
    if (!GetCursorInfo(&cursor) || (cursor.flags & CURSOR_SHOWING) == 0
        || cursor.ptScreenPos.x < 0 || cursor.ptScreenPos.x >= sourceWidth
        || cursor.ptScreenPos.y < 0 || cursor.ptScreenPos.y >= sourceHeight)
        return;

    ICONINFO icon{};
    if (!GetIconInfo(cursor.hCursor, &icon)) return;
    const auto bitmaps = qScopeGuard([&] {
        if (icon.hbmMask) DeleteObject(icon.hbmMask);
        if (icon.hbmColor) DeleteObject(icon.hbmColor);
    });
    const int x = MulDiv(cursor.ptScreenPos.x, frameSize.width(), sourceWidth) - static_cast<int>(icon.xHotspot);
    const int y = MulDiv(cursor.ptScreenPos.y, frameSize.height(), sourceHeight) - static_cast<int>(icon.yHotspot);
    DrawIconEx(target, x, y, cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
}
}
