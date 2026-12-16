/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Own frame metadata and commit serializer state only after a successful presentation. */
#include "dvbridge_core.h"
#include "dvbridge_metadata.h"

struct dvbridge_context {
    struct dvbridge_dv state;
    uint64_t revision;
};

struct dvbridge_candidate {
    struct dvbridge_dv state;
    unsigned margins[4];
    const struct dvbridge_context *owner;
    uint64_t revision;
};

struct dvbridge_context *dvbridge_create(void)
{
    return calloc(1, sizeof(struct dvbridge_context));
}

void dvbridge_destroy(struct dvbridge_context *context)
{
    free(context);
}

void dvbridge_reset(struct dvbridge_context *context)
{
    if (!context) return;
    memset(&context->state, 0, sizeof(context->state));
    ++context->revision;
}

struct dvbridge_candidate *dvbridge_prepare(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed)
{
    if (!context || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata)) return NULL;
    if (geometry.source_width <= 0 || geometry.source_width > 3840 ||
        geometry.source_height <= 0 || geometry.source_height > 2160 ||
        geometry.x < 0 || geometry.x > 3840 || geometry.y < 0 || geometry.y > 2160 ||
        geometry.width <= 0 || geometry.width > 3840 ||
        geometry.height <= 0 || geometry.height > 2160) return NULL;
    const AVDOVIMetadata *m = metadata;
    if (!dvbridge_dv_bounds(m, bytes)) return NULL;
    struct dvbridge_candidate *candidate = calloc(1, sizeof(*candidate));
    if (!candidate) return NULL;
    candidate->state = context->state;
    candidate->owner = context;
    candidate->revision = context->revision;
    candidate->state.fel_verified = fel_reconstructed;
    if (!dvbridge_dv_geometry(&candidate->state, geometry.source_width, geometry.source_height,
            geometry.x, geometry.y, geometry.width, geometry.height) ||
        !dvbridge_dv_metadata(&candidate->state, m, pts)) {
        free(candidate);
        return NULL;
    }
    unsigned offsets[4] = {0};
    unsigned levels = 0;
    for (int i = 0; i < m->num_ext_blocks; ++i) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level != 5)
            continue;
        if (++levels > 1) {
            free(candidate);
            return NULL;
        }
        offsets[0] = e->l5.left_offset;
        offsets[1] = e->l5.right_offset;
        offsets[2] = e->l5.top_offset;
        offsets[3] = e->l5.bottom_offset;
    }
    if (!dvbridge_dv_area(&candidate->state, offsets[0], offsets[1], offsets[2], offsets[3],
                         candidate->margins)) {
        free(candidate);
        return NULL;
    }
    return candidate;
}

void dvbridge_candidate_destroy(struct dvbridge_candidate *candidate)
{
    free(candidate);
}

bool dvbridge_commit(struct dvbridge_context *context, const struct dvbridge_candidate *candidate)
{
    if (!context || !candidate || candidate->owner != context ||
        candidate->revision != context->revision) return false;
    context->state = candidate->state;
    ++context->revision;
    return true;
}

const uint32_t *dvbridge_packets(const struct dvbridge_candidate *candidate, unsigned *count)
{
    if (count) *count = candidate ? candidate->state.count : 0;
    return candidate ? candidate->state.packets : NULL;
}

bool dvbridge_active_area(const struct dvbridge_candidate *candidate, unsigned margins[4])
{
    if (!candidate || !margins)
        return false;
    memcpy(margins, candidate->margins, sizeof(candidate->margins));
    return true;
}

int dvbridge_sent_blocks(const struct dvbridge_candidate *candidate, uint8_t *levels,
                         unsigned max, unsigned l5[4])
{
    if (!candidate || !l5)
        return -1;
    const struct dvbridge_dv *d = &candidate->state;
    unsigned pos = d->blocks_at;
    if (!pos || pos >= d->size || d->size > sizeof(d->payload))
        return -1;
    /* As dvbridge_dv_metadata() writes each block: its length (32 bits), its level, its data.
     * Every payload has one level 5 block, from the metadata or made for the raster. */
    const unsigned count = d->payload[pos++];
    bool area = false;
    for (unsigned i = 0; i < count; ++i) {
        if (d->size - pos < 5)
            return -1;
        const uint32_t length = (uint32_t)d->payload[pos] << 24 | (uint32_t)d->payload[pos + 1] << 16 |
                                (uint32_t)d->payload[pos + 2] << 8 | (uint32_t)d->payload[pos + 3];
        const uint8_t level = d->payload[pos + 4];
        pos += 5;
        if (length > d->size - pos)
            return -1;
        if (level == 5) {
            if (length != 8 || area)
                return -1;
            for (unsigned j = 0; j < 4; ++j)
                l5[j] = (unsigned)d->payload[pos + 2 * j] << 8 | d->payload[pos + 2 * j + 1];
            area = true;
        }
        if (levels && i < max)
            levels[i] = level;
        pos += length;
    }
    return pos == d->size && area ? (int)count : -1;
}
