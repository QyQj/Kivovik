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
    wchar_t type[] = L"_ejyrdp._tcp.local";
    wchar_t service[] = L"Host [12345678]._ejyrdp._tcp.local.";
    wchar_t host[] = L"Host.local.";
    std::wstring version = L"v=" + std::to_wstring(protocolVersion);
    wchar_t invalidVersion[] = L"v=0";
    std::wstring id = L"id=" + std::wstring(64, L'a');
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
    if (records.resolve(service, now) || records.nearby(L"other", now).size() != 1)
        throw std::runtime_error("Browse PTR alone must remain visible and require resolution");
    a.pNext = &txt;
    txt.pNext = &srv;
    records.update(&a, now);
    const auto device = records.resolve(L"HOST [12345678]._EJYRDP._TCP.LOCAL", now);
    if (!device || !*device || (*device)->endpoint.ipv4 != "127.0.0.1" || (*device)->endpoint.port != 47980
        || (*device)->deviceId != std::string(64, 'a') || !records.nearby(service, now).empty())
        throw std::runtime_error("Use the advertised host, port and identity on click");
    if (records.resolve(service, now + 60s))
        throw std::runtime_error("A long-lived PTR must not extend the IPv4 address lifetime");
    txt.Data.TXT.pStringArray[0] = invalidVersion;
    records.update(&txt, now);
    const auto incompatible = records.resolve(service, now);
    if (!incompatible || *incompatible)
        throw std::runtime_error("Reject incompatible TXT protocol versions");
    txt.Data.TXT.pStringArray[0] = version.data();
    id[3] = L'X';
    records.update(&txt, now);
    const auto invalidIdentity = records.resolve(service, now);
    if (!invalidIdentity || *invalidIdentity)
        throw std::runtime_error("Reject invalid TXT identities");
    ptr.dwTtl = 0;
    records.update(&ptr, now);
    if (records.resolve(service, now) || !records.nearby(L"other", now).empty())
        throw std::runtime_error("Forget withdrawn discovery records");
}
