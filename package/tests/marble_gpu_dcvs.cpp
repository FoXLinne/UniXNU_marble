// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleGpuDcvsPolicy.h"
#include "../MarbleGpuThermal.h"
#include <cassert>

int main() {
    using namespace MarbleGpuThermal;
    constexpr uint32_t ctrl = 1u | (3u << 17);
    unsigned reads = 0;
    auto sample = [&](unsigned offset) {
        assert(offset == 0xd8 || offset == 0xdc);
        ++reads;
        return THERMAL_STATUS_VALID | (offset == 0xd8 ? 910u : 950u);
    };
    assert(hottest(0, sample) == SHENG_GPU_THERMAL_NONE && reads == 0);
    assert(hottest(ctrl, sample) == 95000 && reads == 2);
    assert(hottest(ctrl & ~(1u << 18), sample) == 91000);
    assert(hottest(ctrl, [](unsigned) { return 0xfffu; }) == -100);
    unsigned seq = 0;
    assert(hottest(ctrl, [&](unsigned) { return ++seq; }) == SHENG_GPU_THERMAL_NONE);
    const auto cfg = sheng_gpu_dcvs_make_config(1, 1, 80, true, 95, 5);
    ShengGpuDcvsState state{};
    ShengGpuDcvsInput in{};
    in.cur = 1;
    in.sum_ns = 16000000;
    in.active = true;
    in.gpu_mc = 84000;
    in.disp_age_ns = 1000;
    auto decide = [&] { return sheng_gpu_dcvs_decide(&cfg, &in, &state); };
    auto d = decide();
    assert(d.display_boosted && d.want == 7 && sheng_gpu_mhz[d.want] == 580);
    in.disp_age_ns = UINT64_MAX;
    in.touch_active = true;
    assert(decide().want == 7);
    in.gpu_mc = 94000;
    assert(decide().want == 5);
    in.gpu_mc = 95000;
    assert(decide().want == 1 && state.cooling);
    in.gpu_mc = 92000;
    assert(decide().want == 1);
    in.gpu_mc = 90000;
    assert(decide().want == 7 && !state.cooling);
    in.touch_active = in.active = false;
    in.cur = 7;
    in.quiet_ns = 80000000;
    assert(decide().want == 1);
}
