/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef QCOM_MODEM_WDS_BEARER_QUERY_H
#define QCOM_MODEM_WDS_BEARER_QUERY_H
#include "QcomModemWdsBearer.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint64_t epoch,last_ms,next_query,deadline,verified_ms;
    uint32_t local,node,port,generation,query_generation,queries,replies;
    uint16_t transaction;
    uint8_t pending,valid,disabled;
    int error;
    QmWdsBearer current;
} QmWdsBearerQuery;
int qm_wds_bearer_query_begin(QmWdsBearerQuery *,uint64_t epoch,uint32_t local,
    uint32_t node,uint32_t port,uint16_t first_transaction,uint64_t now);
size_t qm_wds_bearer_query_next(QmWdsBearerQuery *,uint64_t epoch,
    uint32_t generation,unsigned ready,uint64_t now,uint8_t *,size_t);
size_t qm_wds_bearer_query_next_with_limit(QmWdsBearerQuery *,uint64_t epoch,
    uint32_t generation,unsigned ready,uint64_t now,uint32_t max_queries,uint8_t *,size_t);
void qm_wds_bearer_query_sent(QmWdsBearerQuery *,int queued,uint64_t now);
int qm_wds_bearer_query_receive(QmWdsBearerQuery *,uint64_t epoch,
    uint32_t generation,unsigned ready,uint32_t local,uint32_t node,uint32_t port,
    const uint8_t *,size_t,uint64_t now);
int qm_wds_bearer_query_is_nr(const QmWdsBearerQuery *,uint64_t epoch,
    uint32_t generation,unsigned ready,uint64_t now);
#ifdef __cplusplus
}
#endif
#endif
