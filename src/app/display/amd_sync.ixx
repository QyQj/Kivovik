export module kivovik.amd_sync;

export namespace kivovik::amd_sync {
void configure();

enum class Lookup { absent, present, failed };
enum class Result { unchanged, excluded, disabled, unavailable };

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
