export module kivovik.discovery;

import std;

export namespace kivovik {
inline constexpr std::uint16_t sessionPort = 47980;
inline constexpr int protocolVersion = 18;

struct Endpoint {
    std::string ipv4;
    std::uint16_t port = sessionPort;
};

struct NearbyDevice {
    std::wstring serviceName;
    std::wstring displayName;
    std::string deviceId;
};

struct ResolvedDevice {
    Endpoint endpoint;
    std::string deviceId;
};

class Discovery {
public:
    Discovery(std::wstring computerName, std::string deviceId);
    ~Discovery();

    bool browse();
    bool publish(std::uint16_t port);
    void unpublish();
    std::vector<NearbyDevice> nearby() const;
    bool resolve(std::wstring serviceName);
    void cancelResolve();
    std::optional<std::expected<ResolvedDevice, std::string>> takeResolved();
    std::string takeError();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
