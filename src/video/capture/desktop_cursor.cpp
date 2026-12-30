module;
#include <windows.h>
#include <QSize>
#include <QScopeGuard>

module kivovik.video:desktop_cursor;
import kivovik.desktop_geometry;

namespace kivovik {

void drawDesktopCursor(HDC target, PixelRect source, QSize frameSize)
{
    CURSORINFO cursor{sizeof(CURSORINFO)};
    if (!GetCursorInfo(&cursor) || (cursor.flags & CURSOR_SHOWING) == 0
        || (cursor.flags & CURSOR_SUPPRESSED) || !source.contains({cursor.ptScreenPos.x, cursor.ptScreenPos.y}))
        return;

    ICONINFO icon{};
    if (!GetIconInfo(cursor.hCursor, &icon)) return;
    const auto bitmaps = qScopeGuard([&] {
        if (icon.hbmMask) DeleteObject(icon.hbmMask);
        if (icon.hbmColor) DeleteObject(icon.hbmColor);
    });
    const int x = MulDiv(cursor.ptScreenPos.x - source.left, frameSize.width(), static_cast<int>(source.width())) - static_cast<int>(icon.xHotspot);
    const int y = MulDiv(cursor.ptScreenPos.y - source.top, frameSize.height(), static_cast<int>(source.height())) - static_cast<int>(icon.yHotspot);
    DrawIconEx(target, x, y, cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
}
}
