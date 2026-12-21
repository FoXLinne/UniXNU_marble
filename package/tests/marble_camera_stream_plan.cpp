// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleCameraStreamPlan.h"

#include <cassert>
#include <cstdio>

int main()
{
    using namespace MarbleCameraStreamPlan;
    marble_apps_smmu_domain domain = {};
    domain.count = kSids;
    for (unsigned i = 0; i < kSids; ++i) {
        domain.sids[i] = kIfeSid[i];
        domain.masks[i] = kIfeMask[i];
    }

    Plan plan = {};
    Request request = {};
    request.rdi = 0;
    request.vc = 0;
    request.dt = kMipiRaw10;
    request.width = 1600;
    request.height = 1200;
    assert(build(request, &domain, &plan) == kOk);
    assert(plan.stride == 2000u && plan.frameBytes == 2400000u);
    assert(plan.rdiCfg0Address == 0x500u && plan.rdiCtrlAddress == 0x504u);
    assert(plan.rdiCfg1Address == 0x510u && plan.requiresRoute);

    request.lite = true;
    request.rdi = 4;
    assert(build(request, &domain, &plan) == kLiteRdi4);
    request.rdi = 0;
    request.dt = 0x2c;
    assert(build(request, &domain, &plan) == kBadFormat);
    request.dt = kMipiRaw10;
    request.width = 1601;
    assert(build(request, &domain, &plan) == kBadDimensions);
    request.width = 1600;
    domain.routed = true;
    assert(build(request, &domain, &plan) == kRoutedDomain);
    domain.routed = false;
    assert(kSids == 1 && domain.masks[0] == 0x460);
    domain.sids[0] ^= 0x20;
    assert(build(request, &domain, &plan) == kBadSmmuPlan);

    std::puts("PASS host-only RAW10 RDI stream plan, Lite rejection, format/dimension and SMMU ownership guards");
    return 0;
}
