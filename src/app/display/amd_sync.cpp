module;
#include <windows.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <QLoggingCategory>
#include <QScopeGuard>

module kivovik.amd_sync;

import std;

namespace kivovik::amd_sync {
namespace {
using Microsoft::WRL::ComPtr;

bool hasAmdAdapter()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT index = 0; ; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(index, &adapter))) return false;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            && desc.VendorId == 0x1002)
            return true;
    }
}

void* __stdcall allocate(int bytes)
{
    return bytes > 0 ? std::malloc(static_cast<std::size_t>(bytes)) : nullptr;
}

template<class Signature>
auto resolve(HMODULE library, const char* name)
{
    return reinterpret_cast<Signature*>(GetProcAddress(library, name));
}

// Only the x64 ADL application profile API is needed. No adapter-wide setters.
class AdlProfiles {
    struct Property {
        const wchar_t* name;
        int type;
        const wchar_t* value;
    };
    using Text = const wchar_t*;
    using Exists = int(void*, Text, Text, int*);
    using Search = int(void*, Text, Text, Text, Text, void**);
    using Assign = int(void*, Text, Text, Text, Text, Text, Text);
    using Create = int(void*, Text, Text, int, const Property*);

    HMODULE library;
    void* context;
    Text directory;
    Exists* const profileExists;
    Search* const search;
    Assign* const bind;

public:
    AdlProfiles(HMODULE library, void* context, Text directory)
        : library(library), context(context), directory(directory),
          profileExists(resolve<Exists>(library, "ADL2_ApplicationProfiles_Profile_Exist")),
          search(resolve<Search>(library, "ADL2_ApplicationProfiles_ProfileOfAnApplicationX2_Search")),
          bind(resolve<Assign>(library, "ADL2_ApplicationProfiles_ProfileApplicationX2_Assign")) {}

    Lookup exists(Text area, Text profile) const
    {
        int found = 0;
        if (!profileExists || profileExists(context, area, profile, &found) != 0) return Lookup::failed;
        return found ? Lookup::present : Lookup::absent;
    }

    bool freeSyncDisabled() const
    {
        // ADLApplicationProfile starts with the count and a variable-size PropertyRecord.
        struct Profile {
            int count;
            char name[64];
            int type;
            int size;
            std::uint32_t value;
        };
        void* record = nullptr;
        const int status = search(context, L"Kivovik.exe", directory, L"", L"DAL", &record);
        const auto release = qScopeGuard([&] { std::free(record); });
        if (status != 0 || !record) return false;
        const auto& profile = *static_cast<const Profile*>(record);
        return profile.count == 1 && !std::memcmp(profile.name, "FreeSyncForce", sizeof("FreeSyncForce"))
            && profile.size == sizeof(profile.value) && profile.value == 2;
    }

    Lookup lookup(Text area) const
    {
        if (!search || !bind) return Lookup::failed;
        void* record = nullptr;
        const int status = search(context, L"Kivovik.exe", directory, L"", area, &record);
        const auto release = qScopeGuard([&] { std::free(record); });
        if (status == 0 && record) return Lookup::present;
        // ADL returns ADL_ERR and a null record for an unmatched application.
        return status == -1 && !record ? Lookup::absent : Lookup::failed;
    }

    Lookup assign(Text area, Text profile) const
    {
        const int status = bind(context, L"Kivovik.exe", directory, L"", L"Kivovik", area, profile);
        if (status != 0) qWarning("AMD application profile assignment failed (%d)", status);
        const auto result = lookup(area);
        // A successful write can take time to appear. Never add a second mapping on an uncertain result.
        if (status == 0 && result == Lookup::absent) return Lookup::failed;
        return result;
    }

    bool createSyncOff(Text area, Text profile) const
    {
        const auto type = resolve<Exists>(library, "ADL2_ApplicationProfiles_PropertyType_Get");
        const auto create = resolve<Create>(library, "ADL2_ApplicationProfiles_Profile_Create");
        // The query uses DATATYPES, creation uses ADLProfilePropertyType.
        constexpr int dtStringed = 6, profileString = 5;
        int reported = 0;
        if (!type || !create || type(context, area, L"TurboSync", &reported) != 0 || reported != dtStringed)
            return false;
        const Property off{L"TurboSync", profileString, L"0"};
        return create(context, area, profile, 1, &off) == 0;
    }
};
}

std::string configure()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return "unavailable";
    path.resize(length);
    const auto split = path.rfind(L'\\');
    if (split == std::wstring::npos || _wcsicmp(path.c_str() + split + 1, L"Kivovik.exe") != 0) return "not_applicable";
    path.resize(split);
    if (!hasAmdAdapter()) return "no_amd_adapter";

    const auto library = LoadLibraryExW(L"atiadlxx.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return "unavailable";
    const auto unload = qScopeGuard([&] { FreeLibrary(library); });
    const auto init = resolve<int(decltype(&allocate), int, void**)>(library, "ADL2_Main_Control_Create");
    const auto destroy = resolve<int(void*)>(library, "ADL2_Main_Control_Destroy");
    void* context = nullptr;
    if (!init || !destroy || init(allocate, 1, &context) != 0 || !context) return "unavailable";
    const auto cleanup = qScopeGuard([&] { destroy(context); });

    AdlProfiles profiles(library, context, path.c_str());
    switch (apply(profiles)) {
    case Result::excluded: qInfo("AMD Enhanced Sync: assigned TSBlacklistProfile"); break;
    case Result::disabled: qInfo("AMD Enhanced Sync: assigned Kivovik application override"); break;
    case Result::unavailable: qWarning("AMD Enhanced Sync application settings unavailable"); break;
    case Result::unchanged: break;
    }
    const auto result = applyFreeSync(profiles);
    if (result == Result::disabled) return "disabled";
    if (result == Result::unchanged) return "existing_profile";
    qWarning("AMD FreeSync application settings unavailable");
    return "unavailable";
}
}
