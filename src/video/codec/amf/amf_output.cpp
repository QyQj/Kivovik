module;
#include <windows.h>
#include <core/Factory.h>

module kivovik.video:amf_output;

import std;

namespace kivovik::native_amf {
void checkAmf(AMF_RESULT result, const wchar_t* property)
{
    if (result == AMF_OK) return;
    const std::wstring_view name(property);
    throw std::runtime_error(std::format("AMF {} failed ({})", std::string(name.begin(), name.end()), int(result)));
}

// Each call borrows one GPU surface. Wait for its output before releasing it.
// A full input queue or AMF_REPEAT is temporary, not a hardware failure.
amf::AMFDataPtr encodeSurface(amf::AMFComponent& encoder, amf::AMFSurface& surface, bool waitsForOutput)
{
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 250ms;
    for (;;) {
        const auto status = encoder.SubmitInput(&surface);
        if (status != AMF_INPUT_FULL) {
            checkAmf(status, L"Submit encoder surface");
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("AMF input timed out");
        std::this_thread::sleep_for(1ms);
    }
    amf::AMFDataPtr output;
    for (;;) {
        const auto status = encoder.QueryOutput(&output);
        if (status == AMF_OK && output) break;
        if (status != AMF_REPEAT) checkAmf(status, L"Query encoder output");
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("AMF output timed out");
        if (!waitsForOutput) std::this_thread::sleep_for(1ms);
    }
    if (output->GetPts() != surface.GetPts()) throw std::runtime_error("AMF reordered a low-delay access unit");
    return output;
}
}
