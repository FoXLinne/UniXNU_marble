// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOReportTypes.h>

// Exact iOS 27.0.1 (24A446) com.apple.iokit.IOAudio2Family ABI,
// verified against kernelcache.decompressed (collection base 0xfffffff007004000).

struct IOAudio2EngineStatus {
    uint64_t mSampleTime;      // +0x00
    uint64_t mHostTime;        // +0x08
    uint64_t mSeed;            // +0x10
    uint64_t mClientInputPos;  // +0x18
    uint64_t mClientOutputPos; // +0x20
};
static_assert(sizeof(IOAudio2EngineStatus) == 0x28, "IOAudio2EngineStatus ABI mismatch");

struct IOAudio2Notification {
    uint32_t mType;       // +0x00
    uint32_t mObjectID;   // +0x04
    uint32_t mArg1;       // +0x08
    uint32_t mArg2;       // +0x0c
    uint64_t mArg3;       // +0x10
    uint64_t mArg4;       // +0x18
};
static_assert(sizeof(IOAudio2Notification) == 0x20, "IOAudio2Notification ABI mismatch");

struct IOAudio2Format;
class IOAudio2DeviceUserClient;

class IOAudio2Device : public IOService {
    OSDeclareDefaultStructors(IOAudio2Device)
    // IOService is 0x88 bytes; IOAudio2Device adds 0x60 bytes (total 0xe8).
    // +0x88: int32_t  mEngineRunning (-1 initially)
    // +0x8c: bool     mIsPrivate
    // +0x90: IOBufferMemoryDescriptor *mEngineStatusMem (0x28 bytes)
    // +0xb8..0xd8: IOReporter / notification port / config change count
    unsigned char originalFields[0x60];

public:
    // IOService overrides implemented by IOAudio2Device
    void free() override;
    bool init(OSDictionary *dictionary = nullptr) override;
    IOReturn setProperties(OSObject *properties) override;
    IOReturn configureReport(IOReportChannelList *channels, IOReportConfigureAction action,
                             void *result, void *destination) override;
    IOReturn updateReport(IOReportChannelList *channels, IOReportUpdateAction action,
                          void *result, void *destination) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) override;

    // IOAudio2Device virtual table slots (vt+0x540 .. vt+0x620, 29 slots)
    virtual bool isIOEngineRunning() const;                                                            // 0x540 (0x5a19)
    virtual IOReturn startIOEngine();                                                                  // 0x548 (0xccf6)
    virtual IOReturn stopIOEngine();                                                                   // 0x550 (0x1569)
    virtual IOReturn startIOEngineWithFlags(uint32_t flags, uint64_t *outStatus);                      // 0x558 (0x40e6)
    virtual IOReturn stopIOEngineWithFlags(uint32_t flags, uint64_t *outStatus);                       // 0x560 (0x8dfc)
    virtual IOReturn _ioa2Slot568(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);         // 0x568 (0x37d6)
    virtual IOAudio2EngineStatus *getIOEngineStatus() const;                                           // 0x570 (0x6100)
    virtual IOReturn _ioa2Slot578(uint32_t, uint32_t, uint32_t);                                       // 0x578 (0x10f0)
    virtual IOReturn _ioa2Slot580(uint32_t, uint32_t);                                                 // 0x580 (0xf966)
    virtual IOReturn _ioa2Slot588(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);         // 0x588 (0x3918)
    virtual void _ioa2Slot590(IOAudio2DeviceUserClient *);                                             // 0x590 (0x0782)
    virtual IOReturn registerNotificationPort(ipc_port_t port, uint32_t type, uint32_t refCon);        // 0x598 (0xefdf)
    virtual void sendSingleNotification(uint32_t type, uint32_t objectID, uint32_t arg1,
                                        uint32_t arg2, uint64_t arg3, uint64_t arg4);                  // 0x5a0 (0x7ba8)
    virtual void sendMultiNotification(uint32_t count, const IOAudio2Notification *notifications);     // 0x5a8 (0xe879)
    virtual IOReturn clientMemoryForType(uint32_t type, IOOptionBits *options,
                                         IOMemoryDescriptor **memory);                                 // 0x5b0 (0x3ebf)
    virtual IOReturn setControlValue(uint32_t controlID, uint32_t newValue, uint32_t *outValue);       // 0x5b8 (0x7d05)
    virtual IOReturn setMultiControlValue(uint32_t *inBuf, uint32_t *outBuf,
                                          uint64_t inSize, uint64_t *outSize);                         // 0x5c0 (0x095f)
    virtual IOReturn moveBlockControlData(uint32_t controlID, uint32_t direction, uint32_t flags);     // 0x5c8 (0x5131)
    virtual void requestConfigChange(uint32_t arg1, uint32_t arg2, uint64_t arg3, uint64_t arg4);      // 0x5d0 (0x9864)
    virtual IOReturn handleConfigChange(IOAudio2Notification *notification, uint64_t size);            // 0x5d8 (0xb7ce)
    virtual IOReturn _ioa2Slot5e0(void *data, uint64_t size);                                          // 0x5e0 (0x5373)
    virtual IOReturn requestStreamFormatChange(uint32_t streamID, IOAudio2Format *format,
                                               uint64_t size);                                         // 0x5e8 (0xa754)
    virtual IOReturn setStreamActive(uint32_t streamID, uint32_t active);                              // 0x5f0 (0xbe48)
    virtual IOReturn exchangeData(uint32_t blockID, uint32_t arg1, uint32_t arg2);                     // 0x5f8 (0x3f75)
    virtual IOReturn setClientDescription(uint64_t desc1, int64_t desc2);                              // 0x600 (0x5e77)
    virtual IOReturn getIOBufferForStream(uint32_t streamID, IOOptionBits *options,
                                          IOMemoryDescriptor **memory);                                // 0x608 (0xc245)
    virtual IOReturn getDataExchangeBlock(uint32_t blockID, IOOptionBits *options,
                                          IOMemoryDescriptor **memory);                                // 0x610 (0xced1)
    virtual IOReturn getBlockControlBuffer(uint32_t controlID, IOOptionBits *options,
                                           IOMemoryDescriptor **memory);                               // 0x618 (0xdd2a)
    virtual IOReturn performConfigChange(IOAudio2Notification *notification);                          // 0x620 (0xf90c)
};

static_assert(sizeof(IOService) == 0x88, "IOService ABI changed");
static_assert(sizeof(IOAudio2Device) == 0xe8, "IOAudio2Device instance ABI changed");
