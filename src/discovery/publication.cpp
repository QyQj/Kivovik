module;
#include <winsock2.h>
#include <windows.h>
#include <windns.h>

module kivovik.discovery:publication;

import std;

namespace kivovik {
class Publication {
    using Instance = std::unique_ptr<DNS_SERVICE_INSTANCE, decltype(&DnsServiceFreeInstance)>;
    Instance instance;
    DNS_SERVICE_REGISTER_REQUEST request{};
    std::mutex mutex;
    std::shared_ptr<Publication> pending;
    bool retiring = false;
    bool removing = false;
    DWORD failure = ERROR_SUCCESS;

    static void WINAPI completed(DWORD status, void* context, PDNS_SERVICE_INSTANCE data)
    {
        Instance result(data, DnsServiceFreeInstance);
        auto& publication = *static_cast<Publication*>(context);
        std::shared_ptr<Publication> owner;
        {
            std::scoped_lock lock(publication.mutex);
            owner = std::move(publication.pending);
            if (publication.removing) return;
            publication.failure = status;
            if (status != ERROR_SUCCESS || !publication.retiring) return;
        }
        owner->deregister(owner);
    }

    void deregister(const std::shared_ptr<Publication>& owner)
    {
        {
            std::scoped_lock lock(mutex);
            pending = owner;
            removing = true;
        }
        if (DnsServiceDeRegister(&request, nullptr) != DNS_REQUEST_PENDING) pending.reset();
    }

public:
    explicit Publication(PDNS_SERVICE_INSTANCE data) : instance(data, DnsServiceFreeInstance) {}

    static std::shared_ptr<Publication> start(PDNS_SERVICE_INSTANCE data)
    {
        if (!data) return {};
        auto owner = std::make_shared<Publication>(data);
        auto& request = owner->request;
        request.Version = DNS_QUERY_REQUEST_VERSION1;
        request.pServiceInstance = data;
        request.pRegisterCompletionCallback = completed;
        request.pQueryContext = owner.get();
        // Keep the exact request and instance alive through each asynchronous completion.
        owner->pending = owner;
        if (DnsServiceRegister(&request, nullptr) == DNS_REQUEST_PENDING) return owner;
        owner->pending.reset();
        return {};
    }

    static void stop(std::shared_ptr<Publication> owner)
    {
        if (!owner) return;
        {
            std::scoped_lock lock(owner->mutex);
            owner->retiring = true;
            if (owner->pending || owner->failure != ERROR_SUCCESS) return;
        }
        owner->deregister(owner);
    }

    DWORD error()
    {
        std::scoped_lock lock(mutex);
        return failure;
    }
};
}
