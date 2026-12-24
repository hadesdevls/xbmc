/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DVBRIDGE_CORE_H
#define DVBRIDGE_CORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct dvbridge_context;
struct dvbridge_candidate;
/* Render-thread confined. Destroy all candidates before their owning context. */

struct dvbridge_geometry {
    int source_width, source_height;
    int x, y, width, height;
};

struct dvbridge_context *dvbridge_create(void);
void dvbridge_destroy(struct dvbridge_context *context);
void dvbridge_reset(struct dvbridge_context *context);

/* No state advances until presentation succeeds and commit is called. */
struct dvbridge_candidate *dvbridge_prepare(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed);
void dvbridge_candidate_destroy(struct dvbridge_candidate *candidate);
bool dvbridge_commit(struct dvbridge_context *context, const struct dvbridge_candidate *candidate);
const uint32_t *dvbridge_packets(const struct dvbridge_candidate *candidate, unsigned *count);
/* Left, right, top, bottom blanking margins in the final 3840x2160 raster. */
bool dvbridge_active_area(const struct dvbridge_candidate *candidate, unsigned margins[4]);
/* Hades: the extension blocks of the display management metadata that the candidate carries,
 * read back from the payload that the display is sent, for the player information: their levels
 * in the order in which they are sent (the first max of them), and the four values of its level 5
 * block, the active area as left, right, top and bottom offsets on the 3840x2160 raster. Returns
 * how many blocks there are, or -1 when the payload does not read back as it is written. */
int dvbridge_sent_blocks(const struct dvbridge_candidate *candidate, uint8_t *levels,
                         unsigned max, unsigned l5[4]);

#ifdef __cplusplus
}
#endif
#endif
