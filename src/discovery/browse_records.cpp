module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>

module kivovik.discovery:browse_records;
import kivovik.discovery;
import std;

namespace kivovik {
using DiscoveryClock = std::chrono::steady_clock;
constexpr wchar_t serviceType[] = L"_kivovik._tcp.local";

std::wstring dnsKey(std::wstring_view name)
{
    if (name.ends_with(L'.')) name.remove_suffix(1);
    std::wstring result(name);
    std::ranges::transform(result, result.begin(), [](wchar_t c) { return std::towlower(c); });
    return result;
}

bool validDeviceId(std::wstring_view id)
{
    return id.size() == 64 && std::ranges::all_of(id, [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
    });
}

std::expected<ResolvedDevice, std::string> resolvedDevice(DWORD ip, WORD port, std::wstring_view version,
                                                         std::wstring_view id)
{
    if (version != std::to_wstring(protocolVersion) || !validDeviceId(id))
        return std::unexpected("设备公告的协议版本或设备标识无效。");
    char ipv4[INET_ADDRSTRLEN]{};
    IN_ADDR address{};
    address.S_un.S_addr = ip;
    if (!ip || !port || !InetNtopA(AF_INET, &address, ipv4, INET_ADDRSTRLEN))
        return std::unexpected("设备当前没有可用的 IPv4 地址。");
    return ResolvedDevice{{ipv4, port}, std::string(id.begin(), id.end())};
}

class BrowseRecords {
    using Time = DiscoveryClock::time_point;
    struct Entry {
        std::wstring name, host, version, id;
        WORD port{};
        DWORD address{};
        Time announced{}, ptrUntil{}, srvUntil{}, txtUntil{}, addressUntil{};
    };
    std::map<std::wstring, Entry> entries;

public:
    void update(const DNS_RECORDW* records, Time now)
    {
        // Windows can return additional records in any order or in separate callbacks.
        std::erase_if(entries, [now](const auto& item) { return item.second.ptrUntil <= now; });
        for (auto* r = records; r; r = r->pNext) {
            if (r->wType != DNS_TYPE_PTR || !r->pName || dnsKey(r->pName) != serviceType || !r->Data.PTR.pNameHost)
                continue;
            std::wstring name(r->Data.PTR.pNameHost);
            if (name.ends_with(L'.')) name.pop_back();
            const auto key = dnsKey(name);
            const auto dot = key.find(L'.');
            if (dot == 0 || dot == key.npos || std::wstring_view(key).substr(dot + 1) != serviceType) continue;
            if (!r->dwTtl) entries.erase(key);
            else if (entries.contains(key) || entries.size() < 256) {
                auto& entry = entries[key];
                entry.name = std::move(name);
                entry.announced = now;
                entry.ptrUntil = now + std::chrono::seconds(r->dwTtl);
            }
        }
        for (auto* r = records; r; r = r->pNext) {
            if ((r->wType != DNS_TYPE_SRV && r->wType != DNS_TYPE_TEXT) || !r->pName) continue;
            const auto it = entries.find(dnsKey(r->pName));
            if (it == entries.end()) continue;
            auto& entry = it->second;
            const auto until = now + std::chrono::seconds(r->dwTtl);
            if (r->wType == DNS_TYPE_SRV) {
                auto host = r->Data.SRV.pNameTarget ? dnsKey(r->Data.SRV.pNameTarget) : std::wstring{};
                if (host != entry.host || !r->dwTtl) entry.addressUntil = {};
                entry.host = std::move(host);
                entry.port = r->Data.SRV.wPort;
                entry.srvUntil = until;
            } else {
                entry.version.clear();
                entry.id.clear();
                for (DWORD i = 0; i < r->Data.TXT.dwStringCount; ++i) {
                    if (!r->Data.TXT.pStringArray[i]) continue;
                    const std::wstring_view field(r->Data.TXT.pStringArray[i]);
                    if (field.starts_with(L"v=")) entry.version = field.substr(2);
                    if (field.starts_with(L"id=")) entry.id = field.substr(3);
                }
                entry.txtUntil = until;
            }
        }
        for (auto* r = records; r; r = r->pNext) {
            if (r->wType != DNS_TYPE_A || !r->pName) continue;
            const auto host = dnsKey(r->pName);
            for (auto& [key, entry] : entries) {
                if (entry.host.empty() || entry.host != host) continue;
                if (!r->dwTtl && entry.address != r->Data.A.IpAddress) continue;
                entry.address = r->Data.A.IpAddress;
                entry.addressUntil = now + std::chrono::seconds(r->dwTtl);
            }
        }
    }

    std::optional<std::expected<ResolvedDevice, std::string>> resolve(std::wstring_view name, Time now) const
    {
        const auto it = entries.find(dnsKey(name));
        if (it == entries.end()) return {};
        const auto& e = it->second;
        if (std::min({e.ptrUntil, e.srvUntil, e.txtUntil, e.addressUntil}) <= now) return {};
        return resolvedDevice(e.address, e.port, e.version, e.id);
    }

    std::vector<NearbyDevice> nearby(std::wstring_view selfId, Time now) const
    {
        const auto ownTag = L"[" + std::wstring(selfId.substr(0, 8)) + L"]";
        std::map<std::wstring_view, const Entry*> byId, pending;
        std::set<std::wstring_view> identifiedNames;
        const auto usable = [now](const Entry& entry) {
            return entry.srvUntil > now && entry.addressUntil > now && entry.port && entry.address
                && entry.version == std::to_wstring(protocolVersion);
        };
        for (const auto& [key, entry] : entries) {
            if (entry.ptrUntil <= now) continue;
            // Windows may suffix the instance on re-registration and deliver PTR before TXT.
            const auto label = std::wstring_view(key).substr(0, key.find(L'.'));
            const auto tag = label.rfind(L'[');
            const auto name = tag != label.npos && label.substr(tag).size() >= 10 && label[tag + 9] == L']'
                ? label.substr(0, tag + 10) : label;
            const bool identified = entry.txtUntil > now && validDeviceId(entry.id);
            if (identified) {
                identifiedNames.insert(name);
                if (entry.id == selfId) continue;
            } else if (name.ends_with(ownTag)) {
                continue;
            }
            auto& selected = identified ? byId[entry.id] : pending[name];
            // Aliases announced together have no ordering. Prefer the one we can resolve now.
            if (!selected || selected->announced < entry.announced
                || (identified && selected->announced == entry.announced && usable(entry) && !usable(*selected)))
                selected = &entry;
        }

        std::vector<NearbyDevice> devices;
        const auto append = [&](const Entry& entry, std::wstring_view id = {}) {
            devices.push_back({entry.name, entry.name.substr(0, entry.name.find(L'.')), std::string(id.begin(), id.end())});
        };
        for (const auto& [id, entry] : byId) append(*entry, id);
        for (const auto& [name, entry] : pending)
            if (!identifiedNames.contains(name)) append(*entry);
        std::ranges::sort(devices, {}, &NearbyDevice::displayName);
        return devices;
    }
};
}
