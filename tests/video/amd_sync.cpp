module kivovik.tests;

import std;
import kivovik.amd_sync;

namespace kivovik::tests {
void checkAmdSync()
{
    using namespace amd_sync;
    struct Profiles {
        Lookup blacklist = Lookup::present;
        Lookup sync = Lookup::absent;
        Lookup graphics = Lookup::absent;
        Lookup dedicated = Lookup::absent;
        Lookup bindResult = Lookup::present;
        bool canCreate = true;
        int writes = 0;

        Lookup exists(std::wstring_view area, std::wstring_view profile) const
        {
            if (area == L"TURBOSYNC" && profile == L"TSBlacklistProfile") return blacklist;
            require(area == L"3D_User" && profile == L"Kivovik_EnhancedSyncOff", "Unexpected AMD profile");
            return dedicated;
        }

        Lookup lookup(std::wstring_view area) const
        {
            return area == L"TURBOSYNC" ? sync : graphics;
        }

        Lookup assign(std::wstring_view area, std::wstring_view profile)
        {
            require(exists(area, profile) == Lookup::present && lookup(area) == Lookup::absent,
                    "Only bind an available AMD profile to an unconfigured application");
            ++writes;
            if (area == L"TURBOSYNC" && bindResult != Lookup::present) return bindResult;
            (area == L"TURBOSYNC" ? sync : graphics) = Lookup::present;
            return Lookup::present;
        }

        bool createSyncOff(std::wstring_view area, std::wstring_view name)
        {
            require(area == L"3D_User" && exists(area, name) == Lookup::absent, "Do not replace an AMD profile");
            ++writes;
            if (!canCreate) return false;
            dedicated = Lookup::present;
            return true;
        }
    };

    Profiles normal;
    require(apply(normal) == Result::excluded && normal.writes == 1, "Prefer the built-in AMD exclusion");
    require(apply(normal) == Result::unchanged && normal.writes == 1, "Do not write twice at startup");

    Profiles fallback{.blacklist = Lookup::absent};
    require(apply(fallback) == Result::disabled && fallback.writes == 2, "Create and assign the fallback");
    require(apply(fallback) == Result::unchanged && fallback.writes == 2, "Preserve a previous fallback");

    Profiles unreadable{.sync = Lookup::failed};
    require(apply(unreadable) == Result::unavailable && !unreadable.writes, "Skip an uncertain AMD mapping");
    Profiles uncertain{.bindResult = Lookup::failed};
    require(apply(uncertain) == Result::unavailable && uncertain.writes == 1, "Do not fall back after uncertain readback");
    Profiles unsupported{.blacklist = Lookup::absent, .canCreate = false};
    require(apply(unsupported) == Result::unavailable && unsupported.writes == 1, "Do not bind a missing fallback");
    Profiles rejected{.bindResult = Lookup::absent};
    require(apply(rejected) == Result::disabled && rejected.writes == 3, "Handle rejected built-in assignment");
    Profiles custom{.blacklist = Lookup::absent, .graphics = Lookup::present};
    require(apply(custom) == Result::unchanged && !custom.writes, "Preserve user graphics settings");
    Profiles collision{.blacklist = Lookup::absent, .dedicated = Lookup::present};
    require(apply(collision) == Result::unavailable && !collision.writes, "Do not reuse an unknown named profile");
    Profiles failed{.blacklist = Lookup::absent, .graphics = Lookup::failed};
    require(apply(failed) == Result::unavailable && !failed.writes, "Do not write after a graphics lookup error");
}
}
