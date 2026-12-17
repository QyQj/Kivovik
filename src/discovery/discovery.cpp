module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>

module kivovik.discovery;

import :browse_records;
import std;

namespace kivovik {
namespace {
using Clock = std::chrono::steady_clock;
using Instance = std::unique_ptr<DNS_SERVICE_INSTANCE, decltype(&DnsServiceFreeInstance)>;

struct Announcements {
    std::mutex mutex;
    BrowseRecords records;
    std::optional<std::expected<ResolvedDevice, std::string>> resolved;
    std::string error;
};

struct CallbackTokens {
    std::mutex mutex;
    std::uintptr_t next = 0;
    std::map<void*, std::weak_ptr<Announcements>> states;
};

CallbackTokens& callbacks()
{
    // Windows may finish a cancelled request during process shutdown.
    static auto* tokens = new CallbackTokens;
    return *tokens;
}

void* addCallback(const std::shared_ptr<Announcements>& state)
{
    auto& tokens = callbacks();
    std::scoped_lock lock(tokens.mutex);
    auto* token = reinterpret_cast<void*>(++tokens.next);
    tokens.states.emplace(token, state);
    return token;
}

void removeCallback(void*& token)
{
    auto& tokens = callbacks();
    std::scoped_lock lock(tokens.mutex);
    tokens.states.erase(std::exchange(token, nullptr));
}

std::shared_ptr<Announcements> callbackFor(void* token)
{
    auto& tokens = callbacks();
    std::scoped_lock lock(tokens.mutex);
    auto it = tokens.states.find(token);
    return it == tokens.states.end() ? nullptr : it->second.lock();
}

void WINAPI onBrowse(DWORD status, void* token, PDNS_RECORD records)
{
    if (auto state = callbackFor(token); state && status == ERROR_SUCCESS) {
        std::scoped_lock lock(state->mutex);
        state->records.update(records, Clock::now());
    }
    if (records) DnsFree(records, DnsFreeRecordList);
}

std::expected<ResolvedDevice, std::string> parseResolved(DWORD status, const DNS_SERVICE_INSTANCE* data)
{
    if (status != ERROR_SUCCESS || !data || !data->ip4Address || !data->wPort)
        return std::unexpected("设备当前没有可用的 IPv4 地址。");
    std::wstring_view id, version;
    for (DWORD i = 0; i < data->dwPropertyCount; ++i) {
        if (!data->keys[i] || !data->values[i]) continue;
        const std::wstring_view key(data->keys[i]);
        if (key == L"id") id = data->values[i];
        if (key == L"v") version = data->values[i];
    }
    return resolvedDevice(*data->ip4Address, data->wPort, version, id);
}

void WINAPI onResolve(DWORD status, void* token, PDNS_SERVICE_INSTANCE data)
{
    Instance instance(data, DnsServiceFreeInstance);
    if (auto state = callbackFor(token)) {
        std::scoped_lock lock(state->mutex);
        state->resolved = parseResolved(status, instance.get());
    }
}

void WINAPI onPublish(DWORD status, void* token, PDNS_SERVICE_INSTANCE data)
{
    Instance instance(data, DnsServiceFreeInstance);
    if (auto state = callbackFor(token); state && status != ERROR_SUCCESS) {
        std::scoped_lock lock(state->mutex);
        state->error = "无法发布 DNS-SD 公告。Windows 错误 " + std::to_string(status);
    }
}
}

struct Discovery::Impl {
    std::wstring hostname;
    std::wstring name;
    std::wstring id;
    std::wstring resolveName;
    std::shared_ptr<Announcements> announcements = std::make_shared<Announcements>();
    std::shared_ptr<Announcements> resolution = std::make_shared<Announcements>();
    DNS_SERVICE_CANCEL browseHandle{};
    DNS_SERVICE_CANCEL resolveHandle{};
    DNS_SERVICE_REGISTER_REQUEST registration{};
    Instance published{nullptr, DnsServiceFreeInstance};
    void* browseToken = nullptr;
    void* resolveToken = nullptr;
    void* publishToken = nullptr;
    Clock::time_point resolveDeadline{};

    Impl(std::wstring computerName, std::string_view deviceId)
        : id(deviceId.begin(), deviceId.end())
    {
        std::replace(computerName.begin(), computerName.end(), L'.', L'-');
        computerName.resize(std::min<std::size_t>(computerName.size(), 40));
        hostname = computerName + L".local.";
        name = computerName + L" [" + id.substr(0, 8) + L"]." + serviceType;
    }

    auto announcedEndpoint() const
    {
        std::scoped_lock lock(announcements->mutex);
        return announcements->records.resolve(resolveName, Clock::now());
    }

    void stopResolve()
    {
        if (resolveToken) {
            removeCallback(resolveToken);
            DnsServiceResolveCancel(&resolveHandle);
            resolveHandle = {};
        }
        resolveName.clear();
    }
};

Discovery::Discovery(std::wstring computerName, std::string deviceId)
    : impl(std::make_unique<Impl>(std::move(computerName), deviceId)) {}

Discovery::~Discovery()
{
    unpublish();
    impl->stopResolve();
    if (impl->browseToken) {
        removeCallback(impl->browseToken);
        DnsServiceBrowseCancel(&impl->browseHandle);
    }
}

bool Discovery::browse()
{
    if (impl->browseToken) return true;
    impl->browseToken = addCallback(impl->announcements);
    DNS_SERVICE_BROWSE_REQUEST request{};
    request.Version = DNS_QUERY_REQUEST_VERSION1;
    request.QueryName = serviceType;
    request.pBrowseCallback = onBrowse;
    request.pQueryContext = impl->browseToken;
    if (DnsServiceBrowse(&request, &impl->browseHandle) == DNS_REQUEST_PENDING)
        return true;
    removeCallback(impl->browseToken);
    return false;
}

bool Discovery::publish(std::uint16_t port)
{
    if (impl->published) return true;
    const wchar_t* keys[] = {L"v", L"id"};
    const auto version = std::to_wstring(protocolVersion);
    const wchar_t* values[] = {version.c_str(), impl->id.c_str()};
    impl->published.reset(DnsServiceConstructInstance(impl->name.c_str(), impl->hostname.c_str(),
                                                       nullptr, nullptr, port, 0, 0, 2, keys, values));
    if (!impl->published) return false;
    impl->publishToken = addCallback(impl->announcements);
    auto& request = impl->registration;
    request.Version = DNS_QUERY_REQUEST_VERSION1;
    request.pServiceInstance = impl->published.get();
    request.pRegisterCompletionCallback = onPublish;
    request.pQueryContext = impl->publishToken;
    if (DnsServiceRegister(&request, nullptr) == DNS_REQUEST_PENDING) return true;
    removeCallback(impl->publishToken);
    impl->published.reset();
    return false;
}

void Discovery::unpublish()
{
    if (!impl->published) return;
    removeCallback(impl->publishToken);
    impl->registration.pQueryContext = nullptr;
    DnsServiceDeRegister(&impl->registration, nullptr);
    impl->published.reset();
}

std::vector<NearbyDevice> Discovery::nearby() const
{
    auto& state = *impl->announcements;
    std::scoped_lock lock(state.mutex);
    return state.records.nearby(impl->name, Clock::now());
}

bool Discovery::resolve(std::wstring serviceName)
{
    if (!impl->resolveName.empty() || serviceName.empty()) return false;
    impl->resolution = std::make_shared<Announcements>();
    impl->resolveName = std::move(serviceName);
    if (auto endpoint = impl->announcedEndpoint()) {
        impl->resolution->resolved = std::move(endpoint);
        return true;
    }
    impl->resolveToken = addCallback(impl->resolution);
    impl->resolveDeadline = Clock::now() + std::chrono::seconds(10);
    DNS_SERVICE_RESOLVE_REQUEST request{};
    request.Version = DNS_QUERY_REQUEST_VERSION1;
    request.QueryName = impl->resolveName.data();
    request.pResolveCompletionCallback = onResolve;
    request.pQueryContext = impl->resolveToken;
    if (DnsServiceResolve(&request, &impl->resolveHandle) == DNS_REQUEST_PENDING)
        return true;
    removeCallback(impl->resolveToken);
    impl->resolveName.clear();
    return false;
}

std::optional<std::expected<ResolvedDevice, std::string>> Discovery::takeResolved()
{
    if (impl->resolveName.empty()) return {};
    auto& state = *impl->resolution;
    std::optional<std::expected<ResolvedDevice, std::string>> result;
    {
        std::scoped_lock lock(state.mutex);
        result = std::exchange(state.resolved, std::nullopt);
    }
    if (!result) result = impl->announcedEndpoint();
    if (result || Clock::now() >= impl->resolveDeadline) {
        impl->stopResolve();
        if (!result) return std::unexpected("解析附近设备超时，可尝试手填 IPv4 地址。");
    }
    return result;
}

std::string Discovery::takeError()
{
    auto& state = *impl->announcements;
    std::scoped_lock lock(state.mutex);
    return std::exchange(state.error, {});
}
}
