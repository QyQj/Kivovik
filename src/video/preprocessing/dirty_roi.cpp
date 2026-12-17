module;
#include <windows.h>
#include <d3d11.h>

module kivovik.video:dirty_roi;

import kivovik.video;
import :d3d11_encoder;
import std;

namespace kivovik {

class DirtyRoi {
public:
    DirtyRoi(ID3D11Device& device, int width, int height)
        : changes(device, width, height), width(width), height(height) {}

    void submit(ID3D11Texture2D& texture)
    {
        const auto start = Clock::now();
        changes.submit(texture);
        submitTime = Clock::now() - start;
    }

    void finish()
    {
        using Microseconds = std::chrono::microseconds;
        constexpr int blockSide = 16;
        constexpr int tileBlocks = 4;
        const auto readStart = Clock::now();
        const auto masks = changes.readMasks();
        const auto compared = Clock::now();
        stats = {};
        stats.compareUs = static_cast<int>(std::chrono::duration_cast<Microseconds>(submitTime + (compared - readStart)).count());
        rectangles.clear();

        const int columns = (width + blockSide - 1) / blockSide;
        const int tileColumns = (columns + tileBlocks - 1) / tileBlocks;
        int coveredBlocks = 0;
        for (std::size_t tile = 0; tile < masks.size(); ++tile) {
            const auto mask = masks[tile];
            if (!mask) continue;
            stats.dirtyBlocks += std::popcount(mask);
            const int x = static_cast<int>(tile % tileColumns) * tileBlocks;
            const int y = static_cast<int>(tile / tileColumns) * tileBlocks;
            // The extrema of the changed blocks give the same weights as the old pixel bounds.
            const auto columnsMask = (mask | (mask >> 4) | (mask >> 8) | (mask >> 12)) & 0xf;
            const int left = x + std::countr_zero(columnsMask);
            const int top = y + std::countr_zero(mask) / tileBlocks;
            const int right = x + static_cast<int>(std::bit_width(columnsMask));
            const int bottom = y + (static_cast<int>(std::bit_width(mask)) + tileBlocks - 1) / tileBlocks;
            coveredBlocks += (right - left) * (bottom - top);
            const int px = left * blockSide, py = top * blockSide;
            rectangles.push_back({px, py, std::min(width, right * blockSide) - px,
                                  std::min(height, bottom * blockSide) - py});
        }
        stats.addedBlocks = coveredBlocks - stats.dirtyBlocks;
        stats.outputRects = static_cast<int>(rectangles.size());
        stats.regionUs = static_cast<int>(std::chrono::duration_cast<Microseconds>(Clock::now() - compared).count());
    }

    std::vector<VideoRectangle> rectangles;
    DirtyRegionStats stats;

private:
    using Clock = std::chrono::steady_clock;
    Clock::duration submitTime{};

    DesktopChanges changes;
    int width, height;
};

}
