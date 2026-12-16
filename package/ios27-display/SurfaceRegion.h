// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSArray.h>

// 24B119 IOSurfaceDeviceMemoryRegion uses provider index 1 for PurpleGfxMem.
// The descriptor owns the backing pages for the lifetime of the display.
static void marble_add_surface_region(OSArray *ranges)
{
    static IOBufferMemoryDescriptor *backing;
    backing = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryKernelUserShared,
        32U << 20, 0x4000);
    IODeviceMemory *region = backing ? IODeviceMemory::withRange(
        backing->getPhysicalAddress(), backing->getLength()) : nullptr;
    if (!region || !ranges->setObject(region)) panic("MarbleDisplay: IOSurface region");
    region->release();
}
