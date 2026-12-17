export module kivovik.remote_title_bar;

extern "C++" {
class QQuickItem;
class QQuickWindow;
}

namespace kivovik {
export void installRemoteTitleBar(QQuickWindow* window, QQuickItem* dragRegion, QQuickItem* maximizeButton);
}
