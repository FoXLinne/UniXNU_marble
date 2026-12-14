#!/usr/bin/env python3
"""Host verification for marble's UFS transport headers, alignment planner, range lock, buffer pool, and write cache."""
from pathlib import Path
import subprocess
import tomllib

repo = Path(__file__).resolve().parents[2]
out = repo.parents[1] / 'outputs/UniXNU_marble/ios18-port/power-v62-ios18/host-tests/marble-ufs'
out.mkdir(parents=True, exist_ok=True)
ufs_tests = repo / 'ios18/sources/ShengUfs/tests'

for name in ('CompletionWait.cpp', 'RootCommands.cpp', 'SmmuTakeover.cpp', 'TransferPoll.cpp', 'RootWindowRead.cpp'):
    exe = out / name.replace('.cpp', '')
    subprocess.run([
        'xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-fsanitize=address,undefined', '-g', str(ufs_tests / name), '-o', str(exe)
    ], check=True)
    subprocess.run([str(exe)], check=True)

source = r'''#include "MarbleStorageCore.h"
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <thread>
#include <vector>

struct StdPoolOps {
  std::mutex mu;
  std::condition_variable cv;
  uint64_t ticks = 0;
  void lock() { mu.lock(); }
  void unlock() { mu.unlock(); }
  void sleep(void *) {
    std::unique_lock<std::mutex> lk(mu, std::adopt_lock);
    cv.wait(lk);
    lk.release();
  }
  void wakeupOne(void *) { cv.notify_one(); }
  void wakeupAll(void *) { cv.notify_all(); }
  uint64_t now() { return ++ticks; }
};

struct StdFlushOps {
  std::mutex flushMu;
  std::shared_mutex rw;
  std::atomic<unsigned> syncCount{0};
  std::atomic<bool> failNext{false};
  std::atomic<int> inFlightWrites{0};
  bool syncSawInFlight = false;
  void lockFlushMutex() { flushMu.lock(); }
  void unlockFlushMutex() { flushMu.unlock(); }
  void lockShared() { rw.lock_shared(); }
  void unlockShared() { rw.unlock_shared(); }
  void lockExclusive() { rw.lock(); }
  void unlockExclusive() { rw.unlock(); }
  bool syncMedium() {
    if (inFlightWrites.load(std::memory_order_acquire) != 0) syncSawInFlight = true;
    ++syncCount;
    if (failNext.exchange(false)) return false;
    return true;
  }
};

struct MemStore {
  std::vector<uint8_t> disk;
  unsigned readCalls = 0, writeCalls = 0, readBlocks = 0, writeBlocks = 0;
  unsigned fuaCalls = 0, cachedCalls = 0;
  int failAfter = -1;
  std::mutex mu;

  explicit MemStore(size_t blocks) : disk(blocks * 4096, 0) {}
  bool read(uint64_t block, uint32_t count, void *dst) {
    std::lock_guard<std::mutex> g(mu);
    if (failAfter == 0) return false;
    if (failAfter > 0) --failAfter;
    assert((block + count) * 4096 <= disk.size());
    memcpy(dst, disk.data() + block * 4096, static_cast<size_t>(count) * 4096);
    ++readCalls;
    readBlocks += count;
    return true;
  }
  bool write(uint64_t block, uint32_t count, const void *src, bool fua) {
    std::lock_guard<std::mutex> g(mu);
    if (failAfter == 0) return false;
    if (failAfter > 0) --failAfter;
    assert((block + count) * 4096 <= disk.size());
    memcpy(disk.data() + block * 4096, src, static_cast<size_t>(count) * 4096);
    ++writeCalls;
    writeBlocks += count;
    if (fua) ++fuaCalls; else ++cachedCalls;
    return true;
  }
};

struct VecBuf {
  std::vector<uint8_t> &data;
  uint64_t shortLimit = UINT64_MAX;
  uint64_t readFromCaller(uint64_t off, void *dst, uint64_t n) {
    uint64_t take = n < shortLimit ? n : shortLimit;
    memcpy(dst, data.data() + off, take);
    return take;
  }
  uint64_t writeToCaller(uint64_t off, const void *src, uint64_t n) {
    uint64_t take = n < shortLimit ? n : shortLimit;
    memcpy(data.data() + off, src, take);
    return take;
  }
};

static void testAlignedPlanner() {
  constexpr uint32_t kStage = 256 * 1024;
  std::vector<uint8_t> stage(kStage);

  // 1) Aligned 512 KiB write: zero pre-reads, exactly two 256 KiB commands.
  {
    MemStore store(256);
    std::vector<uint8_t> src(512 * 1024);
    for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint8_t>((i * 37) ^ 0x5a);
    VecBuf buf{src};
    uint64_t cmds = 0;
    uint64_t done = marbleAlignedStoreIO(store, buf, stage.data(), kStage, true, false, 4096 * 4, src.size(), &cmds);
    assert(done == src.size() && cmds == 2);
    assert(store.readCalls == 0 && store.writeCalls == 2 && store.writeBlocks == 128 && store.cachedCalls == 2);
    assert(memcmp(store.disk.data() + 4096 * 4, src.data(), src.size()) == 0);
  }

  // 2) Unaligned 128 KiB write starting at byte 512: only 1 leading + 1 trailing 4K pre-read,
  //    middle 31 aligned blocks written with zero pre-read in one command.
  {
    MemStore store(128);
    for (size_t i = 0; i < store.disk.size(); ++i) store.disk[i] = static_cast<uint8_t>(i ^ 0xa3);
    std::vector<uint8_t> expected = store.disk;
    std::vector<uint8_t> src(128 * 1024);
    for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint8_t>((i * 13 + 7) & 0xff);
    memcpy(expected.data() + 512, src.data(), src.size());
    VecBuf buf{src};
    uint64_t cmds = 0;
    uint64_t done = marbleAlignedStoreIO(store, buf, stage.data(), kStage, true, true, 512, src.size(), &cmds);
    assert(done == src.size());
    assert(store.readCalls == 2 && store.readBlocks == 2);     // Only leading & trailing 4K edge blocks!
    assert(store.writeCalls == 3 && store.writeBlocks == 33);  // Leading(1) + middle(31) + trailing(1)
    assert(store.fuaCalls == 3 && store.cachedCalls == 0);
    assert(store.disk == expected);
  }

  // 3) Single 512 B write inside a 4K block preserves surrounding 3584 bytes.
  {
    MemStore store(4);
    memset(store.disk.data(), 0xcc, store.disk.size());
    std::vector<uint8_t> src(512, 0x33);
    VecBuf buf{src};
    assert(marbleAlignedStoreIO(store, buf, stage.data(), kStage, true, false, 1536, 512) == 512);
    assert(store.readCalls == 1 && store.readBlocks == 1 && store.writeCalls == 1 && store.writeBlocks == 1);
    for (size_t i = 0; i < 4096; ++i) {
      assert(store.disk[i] == (i >= 1536 && i < 2048 ? 0x33 : 0xcc));
    }
  }

  // 4) Randomized 512B-aligned fuzz against reference byte array.
  {
    MemStore store(128);
    std::vector<uint8_t> ref(store.disk.size(), 0);
    std::mt19937 rng(20261214);
    for (int iter = 0; iter < 500; ++iter) {
      const bool write = (rng() & 1) != 0;
      const uint64_t sectors = store.disk.size() / 512;
      const uint64_t first = rng() % sectors;
      const uint64_t maxLen = std::min<uint64_t>(sectors - first, 600);
      const uint64_t count = 1 + (rng() % maxLen);
      const uint64_t off = first * 512, len = count * 512;
      std::vector<uint8_t> io(len);
      if (write) {
        for (auto &b : io) b = static_cast<uint8_t>(rng());
        VecBuf buf{io};
        assert(marbleAlignedStoreIO(store, buf, stage.data(), kStage, true, (iter & 3) == 0, off, len) == len);
        memcpy(ref.data() + off, io.data(), len);
      } else {
        VecBuf buf{io};
        assert(marbleAlignedStoreIO(store, buf, stage.data(), kStage, false, false, off, len) == len);
        assert(memcmp(io.data(), ref.data() + off, len) == 0);
      }
    }
    assert(store.disk == ref);
  }

  // 5) Store failure stops cleanly without claiming full progress.
  {
    MemStore store(16);
    store.failAfter = 1;
    std::vector<uint8_t> io(16384, 0x11);
    VecBuf buf{io};
    assert(marbleAlignedStoreIO(store, buf, stage.data(), 4096, true, false, 0, io.size()) == 4096);
  }
}

static void testWriteCacheSemantics() {
  MarbleWriteCacheState wc;
  StdFlushOps ops;

  // Clean disk skips sync.
  assert(wc.synchronize(ops));
  assert(ops.syncCount.load() == 0 && wc.syncSkipped == 1 && wc.syncIssued == 0);

  // FUA write leaves dirty == 0 so sync still skips.
  wc.beginWrite(ops, true);
  wc.endWrite(ops, true);
  assert(wc.synchronize(ops));
  assert(ops.syncCount.load() == 0 && wc.fuaWrites == 1 && wc.syncSkipped == 2);

  // Cached write marks dirty; first sync issues, second sync skips.
  wc.beginWrite(ops, false);
  wc.endWrite(ops, false);
  assert(wc.synchronize(ops));
  assert(ops.syncCount.load() == 1 && wc.cachedWrites == 1 && wc.syncIssued == 1);
  assert(wc.synchronize(ops));
  assert(ops.syncCount.load() == 1 && wc.syncSkipped == 3);

  // Failed sync keeps dirty set until a retry succeeds.
  wc.beginWrite(ops, false);
  wc.endWrite(ops, false);
  ops.failNext.store(true);
  assert(!wc.synchronize(ops));
  assert(wc.syncFailed == 1 && wc.dirty == 1);
  assert(wc.synchronize(ops));
  assert(wc.dirty == 0 && ops.syncCount.load() == 3);
}

static void testConcurrentRangePoolAndFlush() {
  constexpr unsigned kPool = 4;
  constexpr uint32_t kStageBytes = 16 * 1024;
  std::vector<uint8_t> raw(kPool * kStageBytes);
  MarbleBufferPool<kPool> pool;
  for (unsigned i = 0; i < kPool; ++i) assert(pool.add(raw.data() + i * kStageBytes));
  MarbleRangeLock<16> rangeLock;
  MarbleWriteCacheState wc;
  StdPoolOps poolOps, rangeOps;
  StdFlushOps flushOps;

  // 8 disjoint 512-byte sectors inside the SAME 4K block (block 0) plus additional blocks.
  // Each worker owns its own 512B sector inside block 0 and verifies its sector is never clobbered
  // by concurrent partial-block RMW from sibling threads!
  MemStore store(32);
  std::atomic<unsigned> concurrentReaders{0}, maxReaders{0};
  std::vector<std::thread> threads;

  for (unsigned tid = 0; tid < 8; ++tid) {
    threads.emplace_back([&, tid]() {
      std::vector<uint8_t> wr(512), rd(512);
      for (unsigned round = 0; round < 80; ++round) {
        const uint8_t tag = static_cast<uint8_t>((tid << 4) ^ round ^ 0x55);
        memset(wr.data(), tag, wr.size());
        const uint64_t off = tid * 512ULL;  // Same 4 KiB block 0, disjoint 512B sectors!
        const bool fua = (round % 5 == 0);
        unsigned tok = rangeLock.acquire(rangeOps, 0, 0, true);
        wc.beginWrite(flushOps, fua);
        if (!fua) flushOps.inFlightWrites.fetch_add(1, std::memory_order_acq_rel);
        uint8_t *stage = pool.take(poolOps);
        VecBuf wb{wr};
        assert(marbleAlignedStoreIO(store, wb, stage, kStageBytes, true, fua, off, 512) == 512);
        pool.give(poolOps, stage);
        if (!fua) flushOps.inFlightWrites.fetch_sub(1, std::memory_order_acq_rel);
        wc.endWrite(flushOps, fua);
        rangeLock.release(rangeOps, tok);

        // Immediately verify our own sector back under a shared read range.
        tok = rangeLock.acquire(rangeOps, 0, 0, false);
        const unsigned cur = concurrentReaders.fetch_add(1) + 1;
        unsigned prev = maxReaders.load();
        while (cur > prev && !maxReaders.compare_exchange_weak(prev, cur)) {}
        stage = pool.take(poolOps);
        VecBuf rb{rd};
        assert(marbleAlignedStoreIO(store, rb, stage, kStageBytes, false, false, off, 512) == 512);
        pool.give(poolOps, stage);
        concurrentReaders.fetch_sub(1);
        rangeLock.release(rangeOps, tok);
        for (uint8_t b : rd) assert(b == tag);

        if (round % 13 == 0) assert(wc.synchronize(flushOps));
      }
    });
  }
  for (auto &t : threads) t.join();
  assert(!flushOps.syncSawInFlight);
  assert(rangeLock.active == 0 && rangeLock.peak >= 2);
  assert(pool.freeMask == (1U << kPool) - 1U);
  assert(wc.synchronize(flushOps));
}

int main() {
  assert(marbleEncodeAhitMs(0) == 0);
  assert(marbleEncodeAhitMs(1) == ((3U << 10) | 1U));
  assert(marbleEncodeAhitMs(10) == ((3U << 10) | 10U));
  assert(marbleEncodeAhitMs(1023) == ((3U << 10) | 1023U));
  assert(marbleEncodeAhitMs(1024) == ((4U << 10) | 103U));
  assert(marbleEncodeAhitMs(50000) == ((4U << 10) | 1023U));
  testAlignedPlanner();
  testWriteCacheSemantics();
  testConcurrentRangePoolAndFlush();
  puts("PASS: marble AHIT encoding, aligned 4K planner, edge-only RMW, concurrent range lock, staging pool, and write-cache sync");
  return 0;
}
'''

(out / 'marble_storage_core_test.cpp').write_text(source)
subprocess.run([
    'xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread',
    '-fsanitize=address,undefined', '-g',
    '-I', str(repo / 'package'),
    str(out / 'marble_storage_core_test.cpp'), '-o', str(out / 'marble_storage_core_test')
], check=True)
subprocess.run([str(out / 'marble_storage_core_test')], check=True)

# Static contract checks against production driver files.
ufs_src = (repo / 'package/MarbleUfs.cpp').read_text()
disk_src = (repo / 'package/MarbleRootDisk.cpp').read_text()
rt_src = (repo / 'package/MarbleRuntime18.cpp').read_text()

for required in ('hostSlotsUpgrade', 'probeUfsCoherence', 'enableUfsStage1Coherent',
                 'hostEnableInterrupt', 'hostConfigureAutoHibern8', 'kMarbleUfsIrq = 265 + 32',
                 'ufsAdaptiveSpinTicks', 'ml_vtophys', 'marble_ufs_stats_text',
                 'marble_ufs_store_write_opts', 'kRootBuffers = 16'):
    assert required in ufs_src, f'missing in MarbleUfs.cpp: {required}'
for forbidden in ('static bool hostInterruptMode(void) { return false; }',
                  'static uint64_t hostDmaAddress(const void *) { return 0; }',
                  'hostSlotsInit(1, slotLock)'):
    assert forbidden not in ufs_src, f'stale stub left in MarbleUfs.cpp: {forbidden}'

for required in ('kIOPropertyDeviceCharacteristicsKey', 'kIOPropertyMediumTypeSolidStateKey',
                 'kIOMaximumByteCountReadKey', 'kIOMaximumByteCountWriteKey',
                 'kIOStorageOptionForceUnitAccess', 'MarbleRangeLock', 'MarbleBufferPool',
                 'MarbleWriteCacheState', 'marbleAlignedStoreIO', 'marble_storage_stats_text'):
    assert required in disk_src, f'missing in MarbleRootDisk.cpp: {required}'
start_fn = disk_src.split('extern "C" void native_marble_root_start(void)', 1)[1]
assert start_fn.index('publishData(dataBytes, provider);') < start_fn.index('for (unsigned i = 0; i < table->DiskCount; ++i)'), \
    'Data must publish before root disks so MobileGestalt NANDSize reads disk0 as 64 GiB Data'
for required in ('marble_ufs_stats_text', 'marble_storage_stats_text'):
    assert required in rt_src, f'missing in MarbleRuntime18.cpp: {required}'
profile = tomllib.loads((repo / 'profiles/ios-18.7.11-22H384.toml').read_text())
series = repo / profile['kernel']['series']
patches = [(series.parent / line).resolve() for line in series.read_text().splitlines()]
assert repo / 'patches/xnu-11417/marble-storage-capacity.patch' in patches, 'missing capacity patch in XNU series'
assert (repo / 'patches/xnu-11417/marble-storage-capacity.patch').is_file(), 'missing XNU capacity patch'

# Unit test the production native_marble_storage_register_data/getattr logic from MarbleSystemOS.c.
sysos_src = (repo / 'package/MarbleSystemOS.c').read_text()
cap_start = sysos_src.index('void native_marble_storage_register_data(mount_t data)')
cap_end = sysos_src.index('static int prepareData(', cap_start)
cap_body = sysos_src[cap_start:cap_end]
cap_harness = '''#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
struct mount;
struct vnode { unsigned v_flag; struct mount *v_mount; };
struct vfs_attr {
    uint64_t f_active, f_supported;
    uint32_t f_bsize;
    uint64_t f_blocks, f_bfree, f_bavail, f_bused, f_quota, f_reserved, f_files;
};
struct mount {
    unsigned mnt_flag, mnt_kern_flag;
    struct vnode *mnt_vnodecovered;
    struct vfs_attr mnt_vfsstat;
    unsigned fsid, refs;
};
typedef struct mount *mount_t;
typedef struct vnode *vnode_t;
typedef void *vfs_context_t;
#define NULLVP NULL
#define MNT_ROOTFS 1
#define MNT_UNION 2
#define VROOT 1
#define LK_NOWAIT 1
#define VFSATTR_f_bsize 1ULL
#define VFSATTR_f_blocks 2ULL
#define VFSATTR_f_bfree 4ULL
#define VFSATTR_f_bavail 8ULL
#define VFSATTR_f_bused 16ULL
#define VFSATTR_f_quota 32ULL
#define VFSATTR_f_reserved 64ULL
#define VFSATTR_INIT(v) memset(v, 0, sizeof *(v))
#define VFSATTR_IS_SUPPORTED(v, f) (((v)->f_supported & VFSATTR_ ## f) != 0)
#define VFSATTR_IS_ACTIVE(v, f) (((v)->f_active & VFSATTR_ ## f) != 0)
#define VFSATTR_RETURN(v, f, x) do { (v)->f = (x); (v)->f_supported |= VFSATTR_ ## f; } while (0)
static mount_t marble_capacity_data_mount;
static volatile uint64_t marble_storage_capacity[8];
static int busy_error, attr_error, reads;
static struct vfs_attr data_stats;
static void mount_ref(mount_t m, int n) { (void)n; ++m->refs; }
static void mount_drop(mount_t m, int n) { (void)n; --m->refs; }
static void vfs_setmntsystemdata(mount_t m) { m->mnt_kern_flag |= 1; }
static int vfs_busy(mount_t m, int n) { (void)m; (void)n; return busy_error; }
static void vfs_unbusy(mount_t m) { (void)m; }
static int vfs_getattr(mount_t, struct vfs_attr *, vfs_context_t);
void native_marble_storage_register_data(mount_t);
void native_marble_storage_getattr(mount_t, struct vfs_attr *, vfs_context_t);
''' + cap_body + '''
static int vfs_getattr(mount_t m, struct vfs_attr *a, vfs_context_t c) {
    ++reads;
    if (attr_error) return attr_error;
    *a = data_stats;
    native_marble_storage_getattr(m, a, c);
    return 0;
}
int main(void) {
    const uint64_t gib = 1024ULL * 1024ULL * 1024ULL;
    const uint64_t os_used_blocks = 7ULL * gib / 4096ULL;
    const uint64_t data_blocks = 64ULL * gib / 4096ULL;
    const uint64_t data_free = 60ULL * gib / 4096ULL;
    const uint64_t data_avail = 59ULL * gib / 4096ULL;
    struct mount root = { .mnt_flag = MNT_ROOTFS, .fsid = 9 };
    struct mount data = { .fsid = 64 }, other = { .fsid = 7 };
    root.mnt_vfsstat = (struct vfs_attr){ .f_bsize = 4096, .f_blocks = os_used_blocks };
    data_stats = (struct vfs_attr){
        .f_active = 127, .f_supported = 127, .f_bsize = 4096,
        .f_blocks = data_blocks, .f_bfree = data_free, .f_bavail = data_avail,
        .f_bused = 4ULL * gib / 4096ULL, .f_quota = 0, .f_reserved = 0
    };
    struct vfs_attr original = {
        .f_active = 127, .f_supported = 127, .f_bsize = 4096,
        .f_blocks = os_used_blocks, .f_bfree = 0, .f_bavail = 0,
        .f_bused = os_used_blocks, .f_quota = 123, .f_files = 111
    };

    // Before registration, root is untouched.
    struct vfs_attr a = original;
    native_marble_storage_getattr(&root, &a, NULL);
    assert(a.f_blocks == original.f_blocks && reads == 0);

    // Registration refs Data once and sets MNTK_SYSTEMDATA.
    native_marble_storage_register_data(&data);
    assert(data.refs == 1 && data.mnt_kern_flag == 1);
    native_marble_storage_register_data(&other);
    assert(other.refs == 0);

    // Root mirrors Data total/free/avail while preserving root f_bused (TotalSystemCapacity).
    a = original;
    native_marble_storage_getattr(&root, &a, NULL);
    assert((uint64_t)a.f_bsize * a.f_blocks == 64ULL * gib);
    assert((uint64_t)a.f_bsize * a.f_bfree == 60ULL * gib);
    assert((uint64_t)a.f_bsize * a.f_bavail == 59ULL * gib);
    assert((uint64_t)a.f_bsize * a.f_bused == 7ULL * gib);
    assert(a.f_files == 111 && a.f_quota == 0 && reads == 1);

    // SystemOS union mount over root also mirrors Data total/free/avail and keeps its own f_bused.
    struct vnode covered = { .v_flag = VROOT, .v_mount = &root };
    struct mount overlay = { .mnt_flag = MNT_UNION, .mnt_vnodecovered = &covered, .fsid = 6 };
    a = original;
    a.f_bused = 4ULL * gib / 4096ULL;
    native_marble_storage_getattr(&overlay, &a, NULL);
    assert((uint64_t)a.f_bsize * a.f_blocks == 64ULL * gib);
    assert((uint64_t)a.f_bsize * a.f_bused == 4ULL * gib);

    // Unrelated mount and Data itself are untouched (no recursion).
    a = original;
    native_marble_storage_getattr(&other, &a, NULL);
    assert(memcmp(&a, &original, sizeof a) == 0);
    a = original;
    native_marble_storage_getattr(&data, &a, NULL);
    assert(memcmp(&a, &original, sizeof a) == 0);

    // Busy, error, and inconsistent free/avail stats fall back cleanly.
    busy_error = 1; a = original;
    native_marble_storage_getattr(&root, &a, NULL);
    assert(memcmp(&a, &original, sizeof a) == 0);
    busy_error = 0;

    attr_error = 1; a = original;
    native_marble_storage_getattr(&root, &a, NULL);
    assert(memcmp(&a, &original, sizeof a) == 0);
    attr_error = 0;

    data_stats.f_bavail = data_stats.f_blocks + 1; a = original;
    native_marble_storage_getattr(&root, &a, NULL);
    assert(memcmp(&a, &original, sizeof a) == 0);

    // Derived f_bused (when root only reports f_blocks/f_bfree) and differing block size rescale cleanly.
    data_stats.f_bavail = data_avail;
    data_stats.f_bsize = 1024;
    data_stats.f_blocks *= 4;
    data_stats.f_bfree *= 4;
    data_stats.f_bavail *= 4;
    a = original;
    a.f_supported &= ~VFSATTR_f_bused;
    native_marble_storage_getattr(&root, &a, NULL);
    assert(a.f_bsize == 1024);
    assert((uint64_t)a.f_bsize * a.f_blocks == 64ULL * gib);
    assert((uint64_t)a.f_bsize * a.f_bused == 7ULL * gib);

    puts("PASS: marble root/union capacity alias preserves root used space and mirrors 64 GiB Data capacity");
    return 0;
}
'''
(out / 'marble_storage_capacity_test.c').write_text(cap_harness)
subprocess.run([
    'xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
    '-fsanitize=address,undefined', '-g',
    str(out / 'marble_storage_capacity_test.c'), '-o', str(out / 'marble_storage_capacity_test')
], check=True)
subprocess.run([str(out / 'marble_storage_capacity_test')], check=True)

print('PASS: all marble UFS transport, block layer, capacity alias, and static contract checks passed')
