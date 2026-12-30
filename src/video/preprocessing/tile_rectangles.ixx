export module kivovik.tile_rectangles;
import std;

export namespace kivovik {
struct TileRectangle {
    std::uint16_t left, top, right, bottom;
    bool operator==(const TileRectangle&) const = default;
};

// Merge maximal horizontal runs vertically only if both endpoints match.
// Abort when the recipient's rectangle or byte budget would be exceeded.
bool collectTileRectangles(unsigned columns, unsigned rows, auto selected, std::size_t limit,
                           std::vector<TileRectangle>& output)
{
    output.clear();
    if (!columns || columns > 512 || !rows || rows > 512) return false;
    std::array<std::uint32_t, 512> last{};
    for (unsigned y = 0; y < rows; ++y) {
        for (unsigned x = 0; x < columns;) {
            if (!selected(y * columns + x)) {
                ++x;
                continue;
            }
            const auto left = x++;
            while (x < columns && selected(y * columns + x)) ++x;
            if (last[left]) {
                auto& above = output[last[left] - 1];
                if (above.bottom == y && above.right == x) {
                    ++above.bottom;
                    continue;
                }
            }
            if (output.size() >= limit) return false;
            output.push_back({static_cast<std::uint16_t>(left), static_cast<std::uint16_t>(y),
                              static_cast<std::uint16_t>(x), static_cast<std::uint16_t>(y + 1)});
            last[left] = static_cast<std::uint32_t>(output.size());
        }
    }
    return true;
}
}
