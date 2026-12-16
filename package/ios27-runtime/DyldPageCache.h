// SPDX-License-Identifier: BSD-2-Clause-Patent
// Cached page hashes are mutable on Data. Authenticate the entire table against
// its build-time digest before publishing it to the VM fault path.
static const struct {
    uint8_t cdhash[CS_CDHASH_LEN];
    uint8_t digest[32];
} marble_dyld_tables[] = {
#include "DyldPageDigests.h"
};

static const uint8_t *
marble_dyld_pin(const struct cs_blob *blob)
{
    if (blob->csb_hashtype->cs_type != CS_HASHTYPE_SHA256 ||
        blob->csb_hashtype->cs_size != 32) return NULL;
    for (size_t i = 0; i < sizeof(marble_dyld_tables) / sizeof(marble_dyld_tables[0]); i++) {
        if (!bcmp(blob->csb_cdhash, marble_dyld_tables[i].cdhash, CS_CDHASH_LEN))
            return marble_dyld_tables[i].digest;
    }
    return NULL;
}

static int
marble_dyld_match(const struct cs_hash *md, const uint8_t *pin, vm_offset_t storage, vm_size_t bytes)
{
    union cs_hash_union ctx;
    uint8_t digest[CS_HASH_MAX_SIZE];
    md->cs_init(&ctx);
    md->cs_update(&ctx, (const void *)storage, bytes);
    md->cs_final(digest, &ctx);
    return bcmp(pin, digest, 32) == 0;
}
