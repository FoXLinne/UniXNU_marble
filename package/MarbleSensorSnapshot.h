// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MARBLE_SENSOR_SNAPSHOT_H
#define MARBLE_SENSOR_SNAPSHOT_H
// Sensor-only ABI. The firmware allocates one 4 KiB configuration page.
// Preserve the RootStage v3 table and its reported size exactly. XNU owns
// the last 512 bytes exclusively after the initial 'MSN1' handshake.
// ROOTLOG1 +4096 belongs to MARBLE_SCANOUT. The DSP descriptor is
// deliberately outside both the scanout object and the RTC cache lines.
#define MARBLE_SLPI_DESCRIPTOR 16384u
#define MARBLE_SENSOR_OFFSET 3584u
#define MARBLE_SENSOR_MAGIC 0x314e534du
#define MARBLE_SENSOR_BYTES 512u
typedef struct {
    unsigned int magic, version, sequence, bytes;
    unsigned int adsp[16], slpi[16], ssc[16], suids[16];
    unsigned int samples[28], services[16];
    unsigned long long ufs_reads, ufs_writes, uptime;
    unsigned int requested, service_count;
    unsigned int rates_millihz[4], stream_types, ufs_stage, reserved[2];
} MARBLE_SENSOR_SNAPSHOT;
typedef char MarbleSnapshotSize[sizeof(MARBLE_SENSOR_SNAPSHOT)==MARBLE_SENSOR_BYTES ? 1 : -1];
typedef char MarbleStageSize[sizeof(ROOT_STAGE_TABLE)<=MARBLE_SENSOR_OFFSET ? 1 : -1];
#endif
