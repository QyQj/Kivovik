export module kivovik.file_window_device;

import std;
extern "C++" { class QQuickWindow; }

namespace kivovik {
export class FileWindowDevice {
    struct Impl;
    std::unique_ptr<Impl> impl;

public:
    static bool canPrepare();
    FileWindowDevice();
    FileWindowDevice(FileWindowDevice&&) noexcept;
    ~FileWindowDevice();

    void install(QQuickWindow* window) const;
};
}
