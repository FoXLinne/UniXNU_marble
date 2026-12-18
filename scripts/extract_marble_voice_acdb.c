// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host utility. Query AudioReach with the primary handset keys from the
// board's usecaseKvManager.xml, keeping persistent and transient data separate.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "acdb.h"

static uint8_t graph_data[65536], props[4096], driver[4096];
static void check(int value) {
    if (!value) {
        fprintf(stderr, "Unexpected ACDB data or I/O failure\n");
        exit(1);
    }
}

static void save(const char *route, const char *field, size_t bytes) {
    char path[80];
    int n = snprintf(path, sizeof path, "%s.%s", route, field);
    check(n > 0 && (size_t)n < sizeof path && bytes && bytes <= sizeof graph_data);
    FILE *f = fopen(path, "wb");
    check(f && fwrite(graph_data, 1, bytes, f) == bytes && !fclose(f));
}

// The device mux is a tagged parameter set. GET_SUBGRAPH_CALIBRATION_DATA
// omits it. Check the real group slot mask before accepting a handset pack.
static void check_slots(uint32_t *sg, uint32_t count) {
    AcdbKeyValuePair mask = {0xe0000000, 7};
    AcdbSgIdModuleTag request = {count, sg, {0xc0000040, {1, &mask}}};
    const uint32_t expected[] = {
        0x4006, 0x080011bd, 52, 0, 3, 2, 0, 1, 0, 2, 1, 1, 1, 4, 0, 1, 2, 0,
        0x4006, 0x080011be, 24, 0, 1, 1, 0x1f0020, 3, 0x20001, 3,
    };
    AcdbBlob response = {0};
    check(!acdb_ioctl(ACDB_CMD_GET_MODULE_TAG_DATA, &request, sizeof request, &response, sizeof response));
    check(response.buf_size == sizeof expected);
    memset(graph_data, 0, sizeof expected);
    response.buf = (void *)graph_data;
    check(!acdb_ioctl(ACDB_CMD_GET_MODULE_TAG_DATA, &request, sizeof request, &response, sizeof response));
    check(response.buf_size == sizeof expected && !memcmp(graph_data, expected, sizeof expected));
}

static void extract(const char *name, const uint32_t *values, uint32_t num_keys) {
    AcdbKeyValuePair keys[8] = {0};
    check(num_keys <= 8);
    for (uint32_t i = 0; i < num_keys; ++i) {
        keys[i].key = values[i] & 0xff000000;
        keys[i].value = values[i];
    }
    AcdbGraphKeyVector gkv = {num_keys, keys};
    AcdbGetGraphRsp graph = {0};
    graph.size = sizeof props;
    graph.subgraphs = (void *)props;
    check(!acdb_ioctl(ACDB_CMD_GET_GRAPH, &gkv, sizeof gkv, &graph, sizeof graph));
    check(graph.num_subgraphs && graph.num_subgraphs <= 8 && graph.size <= sizeof props);
    uint32_t sg[8] = {0};
    size_t at = 0;
    for (uint32_t i = 0; i < graph.num_subgraphs; ++i) {
        check(at + 8 <= graph.size);
        const AcdbSubgraph *s = (const void *)(props + at);
        check(s->num_dst_sgids <= graph.num_subgraphs);
        sg[i] = s->sg_id;
        at += 8 + 4 * s->num_dst_sgids;
    }
    check(at == graph.size);
    AcdbSgIdGraphKeyVector sub = {graph.num_subgraphs, sg, gkv};
    AcdbGetSubgraphDataRsp response = {0};
    response.driver_prop.size = sizeof driver;
    response.driver_prop.sub_graph_prop_data = (void *)driver;
    response.spf_blob.buf_size = sizeof graph_data;
    response.spf_blob.buf = (void *)graph_data;
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_DATA, &sub, sizeof sub, &response, sizeof response));
    size_t n = response.spf_blob.buf_size;
    AcdbSubGraphList links = {graph.num_subgraphs, graph.subgraphs};
    AcdbBlob blob = {0};
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_CONNECTIONS, &links, sizeof links, &blob, sizeof blob));
    check(n && n < sizeof graph_data && blob.buf_size && blob.buf_size <= sizeof graph_data - n);
    blob.buf = (void *)(graph_data + n);
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_CONNECTIONS, &links, sizeof links, &blob, sizeof blob));
    save(name, "open", n + blob.buf_size);

    AcdbSgIdCalKeyVector cal = {.num_sg_ids = graph.num_subgraphs, .sg_ids = sg};
    memset(graph_data, 0, sizeof graph_data);
    memset(&blob, 0, sizeof blob);
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_CALIBRATION_DATA_NONPERSIST, &cal, sizeof cal, &blob, sizeof blob));
    check(blob.buf_size && blob.buf_size <= sizeof graph_data);
    blob.buf = (void *)graph_data;
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_CALIBRATION_DATA_NONPERSIST, &cal, sizeof cal, &blob, sizeof blob));
    save(name, "config", blob.buf_size);

    memset(graph_data, 0, sizeof graph_data);
    AcdbSgIdPersistCalData persistent = {0};
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_CALIBRATION_DATA_PERSIST, &cal, sizeof cal, &persistent, sizeof persistent));
    check(persistent.cal_data_size && persistent.cal_data_size <= sizeof graph_data);
    persistent.cal_data = (void *)graph_data;
    check(!acdb_ioctl(ACDB_CMD_GET_SUBGRAPH_CALIBRATION_DATA_PERSIST, &cal, sizeof cal, &persistent, sizeof persistent));
    save(name, "persistent", persistent.cal_data_size);
    if (!strcmp(name, "rx")) check_slots(sg, graph.num_subgraphs);
}

int main(int argc, char **argv) {
    uint32_t processing = 0xad000008;
    if (argc == 2 && !strcmp(argv[1], "dual")) processing = 0xad000009;
    else if (argc == 2 && !strcmp(argv[1], "rve")) processing = 0xad000013;
    else if (argc != 1 && (argc != 2 || strcmp(argv[1], "single"))) return 2;
    AcdbDataFiles files = {.num_files = 2};
    const char *names[] = {"./Forte_acdb_cal.acdb", "./Forte_workspaceFileXml.qwsp"};
    for (int i = 0; i < 2; ++i) {
        memcpy(files.acdbFiles[i].fileName, names[i], strlen(names[i]) + 1);
        files.acdbFiles[i].fileNameLen = (uint32_t)strlen(names[i]) + 1;
    }
    check(!acdb_init(&files, NULL));
    const uint32_t rx[] = {0xa1000010, 0xa2000004, 0xac000005, 0xaf000001, 0xb3000001};
    const uint32_t tx[] = {0xa3000004, processing, 0xb1000007, 0xb3000001};
    extract("rx", rx, sizeof rx / sizeof *rx);
    extract("tx", tx, sizeof tx / sizeof *tx);
    return acdb_deinit();
}
