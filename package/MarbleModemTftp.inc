// SPDX-License-Identifier: BSD-2-Clause-Patent
// MPSS-thread-only QRTR firmware service. The catalog is generated from the
// same stock NON-HLOS image as modem.mbn. Responses never open arbitrary paths.
#include "MarbleModemTftp.h"
constexpr unsigned kTftpPort=0x4300;
struct MarbleTransfer {
    uint32_t peer, last, total, span, offset, block, window, expires;
    const uint8_t *src;
    bool write, final;
};
struct MarbleTftp {
    MarbleTransfer transfer[MftSessions];
    uint8_t frame[MftMaxBlock+4], probe[512];
    unsigned probeBytes;
    bool probeValid;
    IOBufferMemoryDescriptor *owner;
    const uint8_t *pack;
};
MarbleTftp *tftp;
static uint32_t mft_ms() {
    uint64_t ns=0; absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return (uint32_t)(ns/1000000);
}
static int mft_load() {
    const uint8_t required[32]={0x4f,0x05,0x3d,0x3f,0x25,0x31,0x79,0xdc,0xd2,0xad,0x30,0x3c,0x77,0x04,0xca,0x99,
                                0xe0,0xda,0xfb,0x6f,0xd5,0x1c,0xce,0x49,0x2b,0xc2,0x27,0x52,0xf4,0x91,0x78,0x6a};
    auto *state=static_cast<MarbleTftp *>(IOMallocData(sizeof(MarbleTftp)));
    if (!state) return -ENOMEM;
    bzero(state,sizeof *state);
    state->owner=IOBufferMemoryDescriptor::withCapacity(MftPackBytes,kIODirectionInOut);
    uint8_t *p=state->owner?static_cast<uint8_t *>(state->owner->getBytesNoCopy()):nullptr;
    int rc=-ENOMEM;
    if (p) {
        rc=-EIO;
        if (loadOptionalFile("/private/var/marble/modem/modem_pr.pack",p,MftPackBytes) &&
            mft_catalog(p,MftPackBytes)) {
            uint8_t digest[32]; SHA256_CTX ctx;
            SHA256_Init(&ctx); SHA256_Update(&ctx,p,MftPackBytes); SHA256_Final(digest,&ctx);
            rc=memcmp(digest,required,sizeof digest)?-EINVAL:0;
        }
    }
    if (rc) {
        if (state->owner) state->owner->release();
        IOFreeData(state,sizeof *state); return rc;
    }
    state->pack=p; tftp=state;
    native_xigua_tftp[2]=MftFileCount; return 0;
}
static bool mft_emit(unsigned port,unsigned peer,const uint8_t *p,unsigned n) {
    if (n && !qrtrEmit(QCOM_QRTR_DATA,port,gRemoteNode,peer,p,n)) return true;
    native_xigua_tftp[11]=native_xigua_tftp[11]+1; return false;
}
static void mft_error(unsigned port,unsigned peer,unsigned error) {
    uint8_t err[]={0,5,0,(uint8_t)error,'U','n','a','v','a','i','l','a','b','l','e',0};
    native_xigua_tftp[10]=native_xigua_tftp[10]+1;
    native_xigua_tftp[12]=error;
    mft_emit(port,peer,err,sizeof err);
}
static void mft_window(MarbleTransfer &s,unsigned local,unsigned first) {
    auto *b=tftp->frame;
    for (unsigned i=0;i<s.window;i++) {
        unsigned id=first+i,off=(id-1)*s.block;
        if (off>s.span || id>65535) { s={}; return; }
        const unsigned n=s.span-off<s.block?s.span-off:s.block;
        b[0]=0;b[1]=3;b[2]=(uint8_t)(id>>8);b[3]=(uint8_t)id;
        if (n) memcpy(b+4,s.src+s.offset+off,n);
        if (!mft_emit(local,s.peer,b,n+4)) { s={}; return; }
        native_xigua_tftp[7]=native_xigua_tftp[7]+1;
        native_xigua_tftp[8]=native_xigua_tftp[8]+n;
        s.last=id; s.final=n<s.block;
        if (s.final) break;
    }
}
static void mft_poll() {
    if (!tftp) return;
    const uint32_t now=mft_ms();
    for (auto &s:tftp->transfer) if (s.peer && (int32_t)(now-s.expires)>=0) {
        native_xigua_tftp[13]=native_xigua_tftp[13]+1;
        s={};
    }
}
static void mft_request(unsigned peer,const uint8_t *body,unsigned n) {
    auto *v=native_xigua_tftp;
    v[4]=v[4]+1;
    MftRequest r={};
    unsigned error=mft_parse(body,n,r);
    if (error) { mft_error(kTftpPort,peer,error);return; }
    unsigned slot=MftSessions;
    for (unsigned i=0;i<MftSessions;i++) {
        if (tftp->transfer[i].peer==peer) { slot=i; break; }
        if (slot==MftSessions && !tftp->transfer[i].peer) slot=i;
    }
    if (slot==MftSessions) { mft_error(kTftpPort,peer,0);return; }
    auto &s=tftp->transfer[slot]; s={};
    unsigned local=kTftpPort+1+slot;
    unsigned index=0;
    if (r.probe) {
        v[5]=v[5]+1;
        if (r.write) {
            for (auto &other:tftp->transfer)
                if (other.peer && other.src==tftp->probe) { mft_error(local,peer,2);return; }
            tftp->probeValid=false;tftp->probeBytes=0;
        } else if (!tftp->probeValid) { mft_error(local,peer,1);return; }
        s.src=tftp->probe;s.total=tftp->probeBytes;
    } else {
        s.src=mft_file(tftp->pack,r.name,s.total,index);
        if (!s.src) { mft_error(local,peer,1);return; }
        v[6]=v[6]+1; v[14]=index+1; v[15]=s.total;
        if (v[6]<=16) v[15+v[6]]=index+1;
    }
    error=mft_span(r,s.total,s.span);
    if (error) { mft_error(local,peer,error);s={};return; }
    s.peer=peer;s.block=r.block;s.window=r.window;s.offset=r.seek;s.write=r.write;
    s.expires=mft_ms()+15000;
    if (r.present) {
        unsigned bytes=mft_oack(r,r.write?r.size:s.total,tftp->frame,sizeof tftp->frame);
        if (!mft_emit(local,peer,tftp->frame,bytes)) s={};
    } else if (r.write) {
        const uint8_t ack[]={0,4,0,0};
        if (!mft_emit(local,peer,ack,4)) s={};
    } else mft_window(s,local,1);
}
static void mft_input(unsigned local,unsigned node,unsigned peer,const uint8_t *p,unsigned n) {
    if (!tftp || node!=gRemoteNode || !peer || !p || n<2) return;
    if (local==kTftpPort) { mft_request(peer,p,n);return; }
    if (local<=kTftpPort || local>kTftpPort+MftSessions || n<4) return;
    auto &s=tftp->transfer[local-kTftpPort-1];
    if (s.peer!=peer) return;
    unsigned op=mft_be16(p),id=mft_be16(p+2);
    if (op==5) {
        if (id==9) native_xigua_tftp[9]=native_xigua_tftp[9]+1;
        else native_xigua_tftp[12]=0x10000+id;
        s={};return;
    }
    s.expires=mft_ms()+15000;
    if (s.write) {
        // Sole writable name is the modem's volatile, bounded service probe.
        if (op!=3 || id!=s.last+1 || n-4>s.block || n-4>sizeof tftp->probe-tftp->probeBytes) {
            mft_error(local,peer,3);s={};return;
        }
        memcpy(tftp->probe+tftp->probeBytes,p+4,n-4); tftp->probeBytes+=n-4;
        s.last=id;
        const uint8_t ack[]={0,4,p[2],p[3]};
        if (!mft_emit(local,peer,ack,4)) { s={};return; }
        if (n-4<s.block) { tftp->probeValid=true;s={}; }
        return;
    }
    if (op!=4 || n!=4 || id!=s.last) return;
    if (s.final) { native_xigua_tftp[9]=native_xigua_tftp[9]+1;s={};return; }
    mft_window(s,local,id+1);
}
