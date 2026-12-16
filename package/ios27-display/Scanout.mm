// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <mach/mach.h>
#include <pthread.h>
#include "GpuScanoutClient.h"
#include "ScanoutLibrary.h"

extern "C" {
int nm_ios_IOServiceOpen(uint32_t, uint32_t, uint32_t, uint32_t *);
int nm_ios_IOServiceClose(uint32_t);
int nm_ios_IOConnectCallStructMethod(uint32_t, uint32_t, const void *, size_t, void *, size_t *);
int nm_ios_IOConnectMapMemory64(uint32_t, uint32_t, uint32_t, uint64_t *, uint64_t *, uint32_t);
int nm_ios_IOConnectUnmapMemory64(uint32_t, uint32_t, uint32_t, uint64_t);
}

static id<MTLDevice> displayDevice;

extern "C" const void *nmb_scanout_convert_air(size_t *length) {
    *length = sizeof(scanoutLibrary);
    return scanoutLibrary;
}

extern "C" id native_bridge_metal_library_with_air(const void *bytes, size_t length) {
    dispatch_data_t data = dispatch_data_create(bytes, length, nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    return [displayDevice newLibraryWithData:data error:nil];
}

namespace {
struct Handoff {
    uint32_t connection = 0, selector = 0;
    uint64_t mapping = 0;

    ~Handoff() {
        if (mapping) nm_ios_IOConnectUnmapMemory64(connection, 0x5343, mach_task_self(), mapping);
        if (connection) nm_ios_IOServiceClose(connection);
    }

    bool open(uint32_t port) {
        if (nm_ios_IOServiceOpen(port, mach_task_self(), 0x4148, &connection) || !connection) return false;
        const uint32_t query[] = {0x4e544e4c, UINT32_MAX};
        for (; selector < 256; ++selector)
            if (!nm_ios_IOConnectCallStructMethod(connection, selector, query, sizeof(query), nullptr, nullptr))
                return true;
        return false;
    }

    static int call(void *cookie, uint32_t method, const void *input, size_t size, void *out, size_t length) {
        auto &link = *static_cast<Handoff *>(cookie);
        struct { uint32_t magic, method; uint8_t body[sizeof(NGPComplete)]; } packet{0x4e544e4c, 0x7000 + method};
        if (size > sizeof(packet.body)) return EINVAL;
        if (size) memcpy(packet.body, input, size);
        return nm_ios_IOConnectCallStructMethod(link.connection, link.selector, &packet, size + 8,
                                                out, length ? &length : nullptr);
    }

    static int map(void *cookie, uint64_t *address, uint64_t *length) {
        auto &link = *static_cast<Handoff *>(cookie);
        int status = nm_ios_IOConnectMapMemory64(link.connection, 0x5343, mach_task_self(), address, length, 0x101);
        if (!status) link.mapping = *address;
        return status;
    }
};
}

extern "C" void nm_v2_start_display_handoff(uint32_t port, id<MTLDevice> device) {
    if (strcmp(getprogname(), "backboardd")) return;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        static Handoff link;
        if (!link.open(port)) return;
        displayDevice = device;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
            pthread_setname_np("Marble GPU scanout");
            gpuscanout::Client client;
            gpuscanout::Stats stats{};
            if (!client.open(device, {&link, Handoff::call, Handoff::map, nullptr}, &stats)) return;
            for (;;) @autoreleasepool {
                if (!client.serveOne(500)) break;
            }
        });
    });
}
