export module kivovik.virtual_device;

import kivovik.video;
import std;

namespace kivovik {
export class VirtualDisplayDevice {
public:
    static bool configured();
    static std::wstring connectedInstance(unsigned slot);
    VirtualDisplayDevice(unsigned slot, DisplayResolution size, VirtualDisplayMode mode);
    ~VirtualDisplayDevice();
    void update(DisplayResolution size, VirtualDisplayMode mode);
    bool remove(std::uint64_t deadlineMs) noexcept;
    const std::wstring& instanceId() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

export namespace display {
using Devices = std::array<std::optional<VirtualDisplayDevice>, 8>;
Instances prepareDevices(Devices& devices, const VirtualLayout& layout);
bool releaseDevices(Devices& devices, const VirtualLayout& retained = {}) noexcept;
}
}
