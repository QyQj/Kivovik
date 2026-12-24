export module kivovik.app;

import kivovik.session;

extern "C++" { class QObject; }

export extern "C++" QObject* createFilePanel(kivovik::SessionService& session, const kivovik::SessionStatus& view, QObject* parent);

export extern "C++" void startDirectTransfer(QObject* panel, kivovik::FileRequest request);
export extern "C++" int runInterface(bool background);
export extern "C++" void restoreExistingInstance();
export extern "C++" QObject* createSystemTray(QObject* parent);
