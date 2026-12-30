module kivovik.video:paired_weights;

import std;
import kivovik.video;
import kivovik.tile_rectangles;

namespace kivovik {
// The auxiliary NV12 picture places U and V in opposite halves. Two adjacent
// desktop blocks can therefore share one encoder block in each half.
class PairedWeights {
public:
    bool build(std::span<const std::uint32_t> selected, int width, int height, unsigned blockSize = 16,
               unsigned maxRectangles = 0)
    {
        const auto columns = (width + 15u) / 16;
        const auto count = columns * ((height + 15u) / 16);
        if (selected.size() != (count + 31) / 32) throw std::invalid_argument("Invalid refinement grid");
        if (blockSize != 16 && blockSize != 32 && blockSize != 64) throw std::invalid_argument("Invalid ROI size");
        const auto step = blockSize / 16;
        const auto stride = (columns + step - 1) / step;
        const auto cells = stride * ((height + blockSize - 1) / blockSize);
        main_.assign(cells, RoiBlockClass::StaticNeutral);
        aux_.assign(cells, RoiBlockClass::StaticNeutral);
        for (unsigned w = 0; w < selected.size(); ++w) {
            for (auto bits = selected[w]; bits; bits &= bits - 1) {
                const unsigned block = w * 32 + std::countr_zero(bits);
                if (block >= count) throw std::invalid_argument("Invalid refinement tile");
                const auto x = block % columns;
                const auto row = (block / columns / step) * stride;
                main_[row + x / step] = RoiBlockClass::StaticRefine;
                aux_[row + x / (2 * step)] = RoiBlockClass::StaticRefine;
                aux_[row + (columns + x) / (2 * step)] = RoiBlockClass::StaticRefine;
            }
        }
        if (!maxRectangles) return true;
        // Adjacent projected spans can split into more rectangles when their
        // top and bottom rows differ. Match the driver's actual rasterization.
        const auto fits = [&](std::span<const RoiBlockClass> blocks) {
            return collectTileRectangles(stride, cells / stride,
                [&](unsigned i) { return blocks[i] == RoiBlockClass::StaticRefine; }, maxRectangles, rectangles_);
        };
        return fits(main_) && fits(aux_);
    }

    std::span<const RoiBlockClass> main() const { return main_; }
    std::span<const RoiBlockClass> auxiliary() const { return aux_; }

private:
    std::vector<RoiBlockClass> main_, aux_;
    std::vector<TileRectangle> rectangles_;
};
}
