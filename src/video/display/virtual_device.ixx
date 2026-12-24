export module kivovik.virtual_device;

import kivovik.video;
import std;

namespace kivovik {
export class VirtualDisplayDevice {
public:
    static bool configured();
    VirtualDisplayDevice(DisplayResolution size, VirtualDisplayMode mode);
    ~VirtualDisplayDevice();
    bool remove() noexcept;
    const std::wstring& instanceId() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
