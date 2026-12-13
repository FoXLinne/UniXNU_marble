/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include "MarbleVideoFirmware.h"

int marble_video_fw_open(const char *path, void **handle, uint64_t *size)
{
    if (!path || !handle || !size) return EINVAL;
    *handle = NULL;
    *size = 0;
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULL;
    int error = vnode_open(path, FREAD, 0, 0, &vp, ctx);
    if (error) return error;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    error = vnode_getattr(vp, &va, ctx);
    if (!error && (vnode_vtype(vp) != VREG || !va.va_data_size || va.va_data_size > 16u * 1024u * 1024u))
        error = EINVAL;
    if (error) {
        vnode_close(vp, FREAD, ctx);
        return error;
    }
    *handle = vp;
    *size = (uint64_t)va.va_data_size;
    return 0;
}

int marble_video_fw_read(void *handle, uint64_t offset, void *to, size_t length)
{
    if (!handle || !to) return EINVAL;
    if (!length) return 0;
    vfs_context_t ctx = vfs_context_kernel();
    int resid = 0;
    int error = vn_rdwr(UIO_READ, (vnode_t)handle, (caddr_t)to, (int)length, (off_t)offset,
                        UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
    if (!error && resid) error = EIO;
    return error;
}

void marble_video_fw_close(void *handle)
{
    if (!handle) return;
    vnode_close((vnode_t)handle, FREAD, vfs_context_kernel());
}
