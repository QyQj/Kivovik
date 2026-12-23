export module kivovik.amd_sync;

import std;

export namespace kivovik::amd_sync {
std::string configure();

enum class Lookup { absent, present, failed };
enum class Result { unchanged, excluded, disabled, unavailable };

// FreeSync uses its own driver area, independently of Enhanced Sync and user 3D profiles.
template<class Profiles>
Result applyFreeSync(Profiles& profiles)
{
    constexpr auto area = L"DAL";
    constexpr auto off = L"FreeSyncForceDisableGaming";
    const auto current = profiles.lookup(area);
    if (current == Lookup::failed) return Result::unavailable;
    if (current == Lookup::present)
        return profiles.freeSyncDisabled() ? Result::disabled : Result::unchanged;
    if (profiles.exists(area, off) != Lookup::present || profiles.assign(area, off) != Lookup::present)
        return Result::unavailable;
    return profiles.freeSyncDisabled() ? Result::disabled : Result::unavailable;
}

// Keep an existing application mapping intact, including user-created 3D settings.
template<class Profiles>
Result apply(Profiles& profiles)
{
    constexpr auto sync = L"TURBOSYNC";
    constexpr auto blacklist = L"TSBlacklistProfile";
    if (profiles.exists(sync, blacklist) == Lookup::present) {
        const auto current = profiles.lookup(sync);
        if (current == Lookup::present) return Result::unchanged;
        if (current == Lookup::failed) return Result::unavailable;
        const auto assigned = profiles.assign(sync, blacklist);
        if (assigned == Lookup::present) return Result::excluded;
        if (assigned == Lookup::failed) return Result::unavailable;
    }

    constexpr auto graphics = L"3D_User";
    constexpr auto dedicated = L"Kivovik_EnhancedSyncOff";
    const auto current = profiles.lookup(graphics);
    if (current == Lookup::present) return Result::unchanged;
    if (current != Lookup::absent || profiles.exists(graphics, dedicated) != Lookup::absent)
        return Result::unavailable;

    if (!profiles.createSyncOff(graphics, dedicated) || profiles.assign(graphics, dedicated) != Lookup::present)
        return Result::unavailable;
    return Result::disabled;
}
}
