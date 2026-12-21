// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include "MarbleCameraABI.h"
extern "C" { volatile uint32_t marble_camera_service[16]; volatile uint32_t marble_camera_events[MarbleCameraEventCount]; }

namespace {
static bool cameraQuarantined;
static bool cameraTake(unsigned slot,IOBufferMemoryDescriptor *copy,uint64_t *out){
    auto *d=marble_raw_capture;
    if(slot>=4 || !copy || cameraQuarantined || marble_camera_power[33] || d[32])return false;
    CameraWindow tlmm;
    if(!tlmm.open(0xf100000,0x100000))return false;
    if(slot<3)cameraModules(tlmm.va,slot);
    else {
        for(unsigned i=0;i<100;++i)if(i!=32)d[i]=0;
        for(unsigned i=0;i<176;++i)marble_receiver_probe[i]=0;
        for(unsigned i=32;i<64;++i)marble_camera_power[i]=0;
        selectedDma=&rawDma;
        selectedDma->prepare();
        if(d[1]!=3)return false;
        cameraMacroId(tlmm.va);
    }
    if(marble_camera_power[33] || d[3] || d[32] || (d[28]&0xc00001feu)){
        cameraQuarantined=true;marble_camera_service[6]=1;return false;
    }
    if(!d[34] || d[2] || d[36] || !selectedDma->owner || !selectedDma->pixels)return false;
    const auto &mode=selectedDma->profile;
    if(mode.frame()>copy->getLength() || d[39]!=mode.frame() || d[35]!=mode.rows)return false;
    uint64_t now=0;absolutetime_to_nanoseconds(mach_absolute_time(),&now);
    out[1]=now;out[2]=slot==3?1600:MarbleModules::modes[slot].width;
    out[3]=mode.rows;out[4]=mode.stride;out[5]=mode.frame();
    if(!marbleFrameValid(slot,out,copy->getLength(),0,0))return false;
    memcpy(copy->getBytesNoCopy(),selectedDma->pixels,mode.frame());
    return true;
}
}
class MarbleCameraClient : public IOUserClient {
    OSDeclareDefaultStructors(MarbleCameraClient)
    IOBufferMemoryDescriptor *pixels=nullptr;
    uint64_t sequence=0;
    unsigned lens=4;
    bool closed=false;
    void end(){
        if(pixels){
            bzero(pixels->getBytesNoCopy(),pixels->getLength());
            OSSafeReleaseNULL(pixels);
        }
        if(lens<4){
            lens=4;
            auto *service=getProvider();
            if(service && service->isOpen(this))service->close(this);
            ++marble_camera_service[5];
        }
    }
public:
    IOReturn clientClose() override {
        closed=true;end();terminate();return kIOReturnSuccess;
    }
    void stop(IOService *service) override {
        closed=true;end();IOUserClient::stop(service);
    }
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
        if(closed || !pixels || type!=MarbleCapturePixels || !options || !memory)return kIOReturnNotReady;
        *options=kIOMapReadOnly;pixels->retain();*memory=pixels;return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t op,IOExternalMethodArguments *a,IOExternalMethodDispatch *,
                            OSObject *,void *) override {
        if(closed || !getProvider())return kIOReturnNotAttached;
        if(!a || op>MarbleCaptureEvent || a->structureInputSize || a->structureOutputSize ||
           a->structureInputDescriptor || a->structureOutputDescriptor ||
           a->scalarInputCount!=((op==MarbleCaptureStart || op==MarbleCaptureEvent)?1u:0u) ||
           a->scalarOutputCount!=(op==MarbleCaptureMask?1u:op==MarbleCaptureNext?6u:0u) ||
           (a->scalarInputCount && !a->scalarInput) || (a->scalarOutputCount && !a->scalarOutput))
            return kIOReturnBadArgument;
        if(op==MarbleCaptureEvent){
            if(a->scalarInput[0]>=MarbleCameraEventCount)return kIOReturnBadArgument;
            __atomic_fetch_add(&marble_camera_events[a->scalarInput[0]],1u,__ATOMIC_RELAXED);
            return kIOReturnSuccess;
        }
        if(op==MarbleCaptureStop){end();return kIOReturnSuccess;}
        if(cameraQuarantined)return kIOReturnIOError;
        if(op==MarbleCaptureMask){a->scalarOutput[0]=15;return kIOReturnSuccess;}
        if(op==MarbleCaptureStart){
            if(a->scalarInput[0]>=4)return kIOReturnBadArgument;
            if(lens<4 || !getProvider()->open(this))return kIOReturnExclusiveAccess;
            lens=(unsigned)a->scalarInput[0];sequence=0;
            constexpr unsigned capacity[]={2592000,3732480,1915392,2400000};
            const unsigned bytes=(capacity[lens]+16383u)&~16383u;
            pixels=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
                (IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryKernelUserShared,bytes,16384);
            if(!pixels){end();return kIOReturnNoMemory;}
            bzero(pixels->getBytesNoCopy(),bytes);
            ++marble_camera_service[1];marble_camera_service[2]=lens;
            return kIOReturnSuccess;
        }
        if(lens>=4 || !pixels || !getProvider()->isOpen(this))return kIOReturnNotOpen;
        uint64_t out[MarbleFrameWords]={sequence+1};
        if(!cameraTake(lens,pixels,out)){
            ++marble_camera_service[4];
            return cameraQuarantined?kIOReturnIOError:kIOReturnNotReady;
        }
        memcpy(a->scalarOutput,out,sizeof(out));++sequence;++marble_camera_service[3];
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(MarbleCameraClient,IOUserClient)
class MarbleCameraService : public IOService {
    OSDeclareDefaultStructors(MarbleCameraService)
public:
    IOReturn newUserClient(task_t task,void *security,UInt32 type,OSDictionary *,IOUserClient **handler) override {
        if(!handler || type!=MarbleCaptureType || marble_camera_stats[30]!=0x2f2)return kIOReturnUnsupported;
        ++marble_camera_service[0];
        auto *client=OSTypeAlloc(MarbleCameraClient);
        if(!client || !client->initWithTask(task,security,type) ||
           !client->setProperty(kIOUserClientEntitlementsKey,MARBLE_CAMERA_ENTITLEMENT) ||
           !client->setProperty(kIOUserClientDefaultLockingKey,kOSBooleanTrue) ||
           !client->setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey,kOSBooleanTrue) ||
           !client->setProperty(kIOUserClientDefaultLockingSetPropertiesKey,kOSBooleanTrue)){
            OSSafeReleaseNULL(client);return kIOReturnNoMemory;
        }
        if(!client->attach(this)){client->release();return kIOReturnError;}
        if(!client->start(this)){client->detach(this);client->release();return kIOReturnError;}
        *handler=client;return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(MarbleCameraService,IOService)
