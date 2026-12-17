module;
#include <d3d11_4.h>
#include <winrt/base.h>

module kivovik.video:gpu_preprocess_timing;
import std;
import kivovik.video;

namespace kivovik {
// A query set belongs to one NV12 slot. The encoder holds the slot while reading it.
class GpuPreprocessTiming {
public:
    void initialize(ID3D11Device& device)
    {
        const D3D11_QUERY_DESC interval{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        const D3D11_QUERY_DESC stamp{D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(device.CreateQuery(&interval, interval_.put()))) return;
        for (auto& point : points_)
            if (FAILED(device.CreateQuery(&stamp, point.put()))) return;
        enabled_ = true;
    }

    void begin(ID3D11DeviceContext& context, bool copy)
    {
        if (!enabled_) return;
        copied_ = copy;
        context.Begin(interval_.get());
        if (copy) context.End(points_[copyStart].get());
    }

    void copied(ID3D11DeviceContext& context)
    {
        if (enabled_) context.End(points_[copyEnd].get());
    }

    void dispatching(ID3D11DeviceContext& context)
    {
        if (enabled_) context.End(points_[shaderStart].get());
    }

    void dispatched(ID3D11DeviceContext& context)
    {
        if (enabled_) context.End(points_[shaderEnd].get());
    }

    void finish(ID3D11DeviceContext& context, bool staged)
    {
        if (!enabled_) return;
        staged_ = staged;
        if (staged) context.End(points_[stageEnd].get());
        context.End(interval_.get());
    }

    // No polling or extra Flush. Missing or disjoint results keep their -1 sentinel.
    void read(ID3D11DeviceContext& context, GpuFrameTiming& result) const
    {
        if (!enabled_) return;
        const auto ready = [&](ID3D11Query* query, auto& value) {
            return context.GetData(query, &value, sizeof(value), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        };
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT interval{};
        if (!ready(interval_.get(), interval) || interval.Disjoint || !interval.Frequency) return;
        std::array<UINT64, pointCount> ticks{};
        for (int i = copied_ ? copyStart : shaderStart; i <= (staged_ ? stageEnd : shaderEnd); ++i) {
            if (!ready(points_[i].get(), ticks[i]) || (i && ticks[i] < ticks[i - 1])) return;
        }
        const auto us = [&](int start, int end) {
            return std::llround(double(ticks[end] - ticks[start]) * 1'000'000.0 / interval.Frequency);
        };
        result.copyUs = copied_ ? us(copyStart, copyEnd) : 0;
        result.shaderUs = us(shaderStart, shaderEnd);
        result.stageUs = staged_ ? us(shaderEnd, stageEnd) : 0;
        result.totalUs = us(copied_ ? copyStart : shaderStart, staged_ ? stageEnd : shaderEnd);
    }

private:
    enum Point { copyStart, copyEnd, shaderStart, shaderEnd, stageEnd, pointCount };
    winrt::com_ptr<ID3D11Query> interval_;
    std::array<winrt::com_ptr<ID3D11Query>, pointCount> points_;
    bool enabled_ = false, copied_ = false, staged_ = false;
};
}
