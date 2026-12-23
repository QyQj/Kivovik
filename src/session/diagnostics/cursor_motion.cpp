module;
#include <windows.h>
#include <QJsonObject>

export module kivovik.session:cursor_motion;
import std;

export namespace kivovik::cursor_detail {
double milliseconds(std::int64_t ticks)
{
    static const double scale = [] {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        return 1000.0 / frequency.QuadPart;
    }();
    return ticks * scale;
}

double rounded(double value) { return std::round(value * 1000.0) / 1000.0; }

QJsonObject intervals(std::vector<double>& values)
{
    const int count = static_cast<int>(values.size());
    QJsonObject stats{{"count", count}};
    if (count) {
        std::ranges::sort(values);
        stats.insert("p50Ms", rounded(values[(count - 1) / 2]));
        stats.insert("p95Ms", rounded(values[(95 * count - 1) / 100]));
        stats.insert("maxMs", rounded(values.back()));
    }
    values.clear();
    return stats;
}

struct Motion {
    std::optional<POINT> position;
    std::int64_t lastMove = 0;
    std::vector<double> gaps;
    int longGaps = 0;

    void resetPosition()
    {
        position.reset();
        lastMove = 0;
    }

    void observe(POINT next, std::int64_t ticks)
    {
        const auto previous = std::exchange(position, next);
        if (!previous || (previous->x == next.x && previous->y == next.y) || ticks <= lastMove) return;
        if (lastMove) {
            const auto ms = milliseconds(ticks - lastMove);
            if (ms > 100) ++longGaps;
            else gaps.push_back(ms);
        }
        lastMove = ticks;
    }

    QJsonObject take()
    {
        auto stats = intervals(gaps);
        stats.insert("over100Ms", std::exchange(longGaps, 0));
        return stats;
    }
};
}
