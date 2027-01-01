module;
#include <winsock2.h>
#include <windows.h>
#include <windns.h>

module kivovik.discovery;
import :browse_records;
import std;

extern "C" void checkDiscoveryRecords() noexcept(false)
{
    using namespace kivovik;
    using namespace std::chrono_literals;
    const auto now = DiscoveryClock::now();
    wchar_t type[] = L"_kivovik._tcp.local";
    wchar_t service[] = L"Host [12345678]._kivovik._tcp.local.";
    wchar_t host[] = L"Host.local.";
    std::wstring version = L"v=" + std::to_wstring(protocolVersion);
    std::wstring invalidVersion = L"v=" + std::to_wstring(protocolVersion - 1);
    const std::wstring selfId = L"12345678" + std::wstring(56, L'a');
    std::wstring id = L"id=" + selfId;
    DNS_RECORDW ptr{}, srv{}, txt{}, a{};
    ptr.wType = DNS_TYPE_PTR;
    ptr.pName = type;
    ptr.Data.PTR.pNameHost = service;
    ptr.dwTtl = 4500;
    srv.wType = DNS_TYPE_SRV;
    srv.pName = service;
    srv.Data.SRV.pNameTarget = host;
    srv.Data.SRV.wPort = 47980;
    srv.dwTtl = 120;
    txt.wType = DNS_TYPE_TEXT;
    txt.pName = service;
    txt.Data.TXT.dwStringCount = 2;
    txt.Data.TXT.pStringArray[0] = version.data();
    txt.Data.TXT.pStringArray[1] = id.data();
    txt.dwTtl = 4500;
    a.wType = DNS_TYPE_A;
    a.pName = host;
    a.Data.A.IpAddress = htonl(INADDR_LOOPBACK);
    a.dwTtl = 60;

    BrowseRecords records;
    records.update(&ptr, now);
    const auto pending = records.nearby(L"other", now);
    if (records.resolve(service, now) || pending.size() != 1 || !pending.front().deviceId.empty())
        throw std::runtime_error("Browse PTR alone must remain visible and require resolution");
    wchar_t alias[] = L"Host [12345678] (2)._kivovik._tcp.local.";
    wchar_t another[] = L"HOST [12345678]-3._KIVOVIK._TCP.LOCAL";
    for (auto* instance : {alias, another}) {
        ptr.Data.PTR.pNameHost = instance;
        records.update(&ptr, now);
        if (!records.nearby(selfId, now).empty() || records.nearby(L"other", now).size() != 1)
            throw std::runtime_error("Hide local aliases and collapse repeated PTRs before TXT arrives");
    }
    a.pNext = &txt;
    txt.pNext = &srv;
    records.update(&a, now);
    const auto device = records.resolve(L"HOST [12345678]._KIVOVIK._TCP.LOCAL", now);
    if (!device || !*device || (*device)->endpoint.ipv4 != "127.0.0.1" || (*device)->endpoint.port != 47980
        || (*device)->deviceId != std::string(selfId.begin(), selfId.end()) || !records.nearby(selfId, now).empty())
        throw std::runtime_error("Use the advertised host, port and identity on click");
    const auto partial = records.nearby(L"other", now);
    if (partial.size() != 1 || partial.front().deviceId != (*device)->deviceId
        || partial.front().serviceName != L"Host [12345678]._kivovik._tcp.local")
        throw std::runtime_error("Keep the identified service when another alias only has PTR");
    // A single callback can include two aliases with the same identity and timestamp.
    // The suffixed name sorts first, but only the original still has a usable endpoint.
    txt.pName = alias;
    txt.pNext = nullptr;
    records.update(&txt, now);
    const auto simultaneous = records.nearby(L"other", now);
    if (simultaneous.size() != 1 || simultaneous.front().serviceName != partial.front().serviceName)
        throw std::runtime_error("Prefer a live address when identical device announcements tie");
    txt.pName = service;
    ptr.dwTtl = 0;
    for (auto* instance : {alias, another}) {
        ptr.Data.PTR.pNameHost = instance;
        records.update(&ptr, now);
    }
    ptr.dwTtl = 4500;
    wchar_t renamed[] = L"Other name [87654321]._kivovik._tcp.local";
    ptr.Data.PTR.pNameHost = renamed;
    txt.pName = renamed;
    txt.pNext = nullptr;
    ptr.pNext = &txt;
    records.update(&ptr, now + 1s);
    const auto peers = records.nearby(L"other", now + 1s);
    if (!records.nearby(selfId, now + 1s).empty() || peers.size() != 1 || peers.front().serviceName != renamed)
        throw std::runtime_error("Merge aliases by full identity and use the latest announcement");
    id.back() = L'b';
    records.update(&txt, now + 2s);
    const auto sameTag = records.nearby(L"other", now + 2s);
    if (records.nearby(selfId, now + 2s).size() != 1 || sameTag.size() != 2
        || sameTag[0].deviceId.empty() || sameTag[1].deviceId.empty() || sameTag[0].deviceId == sameTag[1].deviceId)
        throw std::runtime_error("Keep different full identities that share a short identifier");
    id.back() = L'a';
    ptr.pNext = nullptr;
    ptr.dwTtl = 0;
    records.update(&ptr, now + 3s);
    ptr.Data.PTR.pNameHost = service;
    txt.pName = service;
    txt.dwTtl = 1;
    records.update(&txt, now);
    const auto expired = records.nearby(L"other", now + 4s);
    if (expired.size() != 1 || !expired.front().deviceId.empty())
        throw std::runtime_error("An expired TXT record cannot identify a paired device");
    txt.dwTtl = 4500;
    records.update(&txt, now);
    if (records.resolve(service, now + 60s))
        throw std::runtime_error("A long-lived PTR must not extend the IPv4 address lifetime");
    txt.Data.TXT.pStringArray[0] = invalidVersion.data();
    records.update(&txt, now);
    const auto incompatible = records.resolve(service, now);
    if (!incompatible || *incompatible)
        throw std::runtime_error("Reject incompatible TXT protocol versions");
    txt.Data.TXT.pStringArray[0] = version.data();
    id[3] = L'X';
    records.update(&txt, now);
    const auto invalidIdentity = records.resolve(service, now);
    const auto unidentified = records.nearby(L"other", now);
    if (!invalidIdentity || *invalidIdentity || unidentified.size() != 1 || !unidentified.front().deviceId.empty())
        throw std::runtime_error("Reject invalid TXT identities");
    ptr.dwTtl = 0;
    records.update(&ptr, now);
    if (records.resolve(service, now) || !records.nearby(L"other", now).empty())
        throw std::runtime_error("Forget withdrawn discovery records");
}
