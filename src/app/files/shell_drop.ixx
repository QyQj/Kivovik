export module kivovik.shell_drop;

import std;
extern "C++" {
class QQuickWindow;
class QQuickItem;
class QString;
template<class T> class QList;
}

namespace kivovik {
export std::vector<std::wstring> clipboardFiles();
export void enableShellDrop(QQuickWindow* window, QQuickItem* pane, std::function<void(QList<QString>, double, double)> action);
}
