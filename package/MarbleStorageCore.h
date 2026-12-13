// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared concurrency, staging pool, 4 KiB alignment planner, and write-cache
// synchronization logic for marble UFS storage. Header-only so host tests and
// the arm64e kernel compile the exact same code.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Pool of fixed-size staging buffers guarded by an external lock/sleep/wakeup adapter.
// Ops must provide:
//   void lock();
//   void unlock();
//   void sleep(void *event);
//   void wakeupOne(void *event);
//   uint64_t now();
template <unsigned kMaxBuffers>
struct MarbleBufferPool {
  static_assert(kMaxBuffers >= 1 && kMaxBuffers <= 32, "buffer pool fits in 32-bit mask");
  uint8_t *buffers[kMaxBuffers] = {};
  uint32_t freeMask = 0;
  unsigned count = 0;
  volatile uint64_t waits = 0;
  volatile uint64_t waitTicks = 0;

  bool add(uint8_t *buffer) {
    if (!buffer || count >= kMaxBuffers) return false;
    buffers[count] = buffer;
    freeMask |= (1U << count);
    ++count;
    return true;
  }

  template <class Ops>
  uint8_t *take(Ops &ops) {
    ops.lock();
    if (!freeMask) {
      const uint64_t t0 = ops.now();
      while (!freeMask) ops.sleep(&freeMask);
      __atomic_fetch_add(&waits, 1, __ATOMIC_RELAXED);
      __atomic_fetch_add(&waitTicks, ops.now() - t0, __ATOMIC_RELAXED);
    }
    const unsigned slot = static_cast<unsigned>(__builtin_ctz(freeMask));
    freeMask &= ~(1U << slot);
    ops.unlock();
    return buffers[slot];
  }

  template <class Ops>
  void give(Ops &ops, uint8_t *buffer) {
    ops.lock();
    for (unsigned i = 0; i < count; ++i) {
      if (buffers[i] == buffer) {
        freeMask |= (1U << i);
        break;
      }
    }
    ops.wakeupOne(&freeMask);
    ops.unlock();
  }
};

// Block-range concurrency lock for 4 KiB blocks [first, last] (inclusive).
// Concurrent reads on overlapping blocks proceed in parallel; a write conflicts
// with any overlapping read or write so partial-block read-modify-write and
// same-block write ordering remain strictly serialized.
// Ops must provide:
//   void lock();
//   void unlock();
//   void sleep(void *event);
//   void wakeupAll(void *event);
//   uint64_t now();
template <unsigned kMaxRanges>
struct MarbleRangeLock {
  struct Entry {
    uint64_t first = 0;
    uint64_t last = 0;
    bool used = false;
    bool write = false;
  };
  Entry entries[kMaxRanges] = {};
  unsigned active = 0;
  unsigned peak = 0;
  volatile uint64_t waits = 0;
  volatile uint64_t waitTicks = 0;

  static bool overlaps(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) {
    return a0 <= b1 && b0 <= a1;
  }

  template <class Ops>
  unsigned acquire(Ops &ops, uint64_t first, uint64_t last, bool write) {
    ops.lock();
    bool waited = false;
    uint64_t t0 = 0;
    for (;;) {
      int freeSlot = -1;
      bool conflict = false;
      for (unsigned i = 0; i < kMaxRanges; ++i) {
        if (!entries[i].used) {
          if (freeSlot < 0) freeSlot = static_cast<int>(i);
          continue;
        }
        if ((write || entries[i].write) && overlaps(first, last, entries[i].first, entries[i].last)) {
          conflict = true;
          break;
        }
      }
      if (!conflict && freeSlot >= 0) {
        if (waited) {
          __atomic_fetch_add(&waits, 1, __ATOMIC_RELAXED);
          __atomic_fetch_add(&waitTicks, ops.now() - t0, __ATOMIC_RELAXED);
        }
        Entry &e = entries[freeSlot];
        e.first = first;
        e.last = last;
        e.used = true;
        e.write = write;
        if (++active > peak) peak = active;
        ops.unlock();
        return static_cast<unsigned>(freeSlot);
      }
      if (!waited) {
        waited = true;
        t0 = ops.now();
      }
      ops.sleep(&entries);
    }
  }

  template <class Ops>
  void release(Ops &ops, unsigned token) {
    ops.lock();
    if (token < kMaxRanges && entries[token].used) {
      entries[token].used = false;
      --active;
    }
    ops.wakeupAll(&entries);
    ops.unlock();
  }
};

// Track whether volatile-cached writes occurred since the last successful medium sync.
// FlushOps must provide:
//   void lockFlushMutex();
//   void unlockFlushMutex();
//   void lockShared();
//   void unlockShared();
//   void lockExclusive();
//   void unlockExclusive();
//   bool syncMedium();
struct MarbleWriteCacheState {
  volatile uint32_t dirty = 0;
  volatile uint64_t cachedWrites = 0;
  volatile uint64_t fuaWrites = 0;
  volatile uint64_t syncIssued = 0;
  volatile uint64_t syncSkipped = 0;
  volatile uint64_t syncFailed = 0;

  template <class FlushOps>
  void beginWrite(FlushOps &ops, bool fua) {
    if (fua) {
      __atomic_fetch_add(&fuaWrites, 1, __ATOMIC_RELAXED);
      return;
    }
    ops.lockShared();
    __atomic_store_n(&dirty, 1U, __ATOMIC_RELEASE);
    __atomic_fetch_add(&cachedWrites, 1, __ATOMIC_RELAXED);
  }

  template <class FlushOps>
  void endWrite(FlushOps &ops, bool fua) {
    if (!fua) ops.unlockShared();
  }

  template <class FlushOps>
  bool synchronize(FlushOps &ops) {
    if (!__atomic_load_n(&dirty, __ATOMIC_ACQUIRE)) {
      __atomic_fetch_add(&syncSkipped, 1, __ATOMIC_RELAXED);
      return true;
    }
    ops.lockFlushMutex();
    ops.lockExclusive();
    bool ok = true;
    if (!__atomic_load_n(&dirty, __ATOMIC_ACQUIRE)) {
      __atomic_fetch_add(&syncSkipped, 1, __ATOMIC_RELAXED);
    } else {
      __atomic_fetch_add(&syncIssued, 1, __ATOMIC_RELAXED);
      ok = ops.syncMedium();
      if (ok) {
        __atomic_store_n(&dirty, 0U, __ATOMIC_RELEASE);
      } else {
        __atomic_fetch_add(&syncFailed, 1, __ATOMIC_RELAXED);
      }
    }
    ops.unlockExclusive();
    ops.unlockFlushMutex();
    return ok;
  }
};

// Split a byte-range read or write on a 4 KiB-backed store into aligned whole-block
// transfers (no pre-read on aligned middle writes) and single-block read-modify-write
// only for unaligned leading or trailing edges.
// Store must provide:
//   bool read(uint64_t block, uint32_t count, void *dst);
//   bool write(uint64_t block, uint32_t count, const void *src, bool fua);
// Buffer must provide:
//   uint64_t readFromCaller(uint64_t offset, void *dst, uint64_t bytes);
//   uint64_t writeToCaller(uint64_t offset, const void *src, uint64_t bytes);
template <class Store, class Buffer>
inline uint64_t marbleAlignedStoreIO(Store &store, Buffer &buffer, uint8_t *stage, uint32_t stageBytes,
                                     bool write, bool fua, uint64_t offset, uint64_t bytes,
                                     uint64_t *commandsOut = nullptr) {
  if (!stage || stageBytes < 4096 || (stageBytes & 4095) || !bytes) return 0;
  uint64_t done = 0;
  uint64_t commands = 0;
  while (done < bytes) {
    const uint64_t at = offset + done;
    const uint64_t left = bytes - done;
    const uint32_t within = static_cast<uint32_t>(at & 4095U);
    if (!write) {
      const uint64_t maxTake = static_cast<uint64_t>(stageBytes) - within;
      const uint64_t length = left < maxTake ? left : maxTake;
      const uint32_t blocks = static_cast<uint32_t>((within + length + 4095U) / 4096U);
      if (!store.read(at / 4096U, blocks, stage)) break;
      ++commands;
      const uint64_t copied = buffer.writeToCaller(done, stage + within, length);
      done += copied;
      if (copied != length) break;
      continue;
    }
    if (within == 0 && left >= 4096U) {
      const uint32_t maxBlocks = stageBytes / 4096U;
      const uint64_t wholeBlocks = left / 4096U;
      const uint32_t blocks = wholeBlocks > maxBlocks ? maxBlocks : static_cast<uint32_t>(wholeBlocks);
      const uint64_t length = static_cast<uint64_t>(blocks) * 4096U;
      if (buffer.readFromCaller(done, stage, length) != length) break;
      if (!store.write(at / 4096U, blocks, stage, fua)) break;
      ++commands;
      done += length;
      continue;
    }
    const uint64_t tailRoom = 4096U - within;
    const uint64_t piece = left < tailRoom ? left : tailRoom;
    if (!store.read(at / 4096U, 1, stage)) break;
    ++commands;
    if (buffer.readFromCaller(done, stage + within, piece) != piece) break;
    if (!store.write(at / 4096U, 1, stage, fua)) break;
    ++commands;
    done += piece;
  }
  if (commandsOut) *commandsOut = commands;
  return done;
}

// Encode UFSHCI 3.0 AHIT (Auto-Hibernate Idle Timer, offset 0x18) from milliseconds.
// Bits [12:10] Timer Scale (3 = 1 ms, 4 = 10 ms), bits [9:0] Timer Value (0..1023).
// Returns 0 when disabled (ms == 0).
static inline uint32_t marbleEncodeAhitMs(uint32_t ms) {
  if (ms == 0) return 0;
  if (ms <= 1023U) return (3U << 10) | ms;
  uint32_t scaled = (ms + 9U) / 10U;
  if (scaled > 1023U) scaled = 1023U;
  return (4U << 10) | scaled;
}
