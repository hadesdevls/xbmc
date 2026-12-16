/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_MEASURE_H
#define DVBRIDGE_MEASURE_H
/* Hades: the measurement on the GPU of an HDR10 picture for HDR10 measured as Dolby Vision (dvbridge_measured.h):
 * two passes over the reduced pixel set of ST 2094-10:2021 6.1 (2x2 means of R'G'B', from the 10-bit 4:2:0 BT.2020
 * picture as decoded, limited range), into two small float targets that are read back without waiting: the read
 * back of a picture is taken when its fence has passed (dvbridge_measure_collect()), a frame or more later, which
 * is why Kodi measures the pictures queued ahead of their presentation. Nothing waits for the GPU here. The GL
 * state of the caller is kept. */
#include <stdbool.h>
#include <stdint.h>

#include "dvbridge_measured.h"

#ifdef __cplusplus
extern "C" {
#endif

struct dvbridge_measure;
/* (a GL ES 3 context with float render targets current, as the bridge's) */
struct dvbridge_measure *dvbridge_measure_create(void);
void dvbridge_measure_destroy(struct dvbridge_measure *m);
/* Queues the measurement of a picture: the GL textures of its luma (R16, the 10 bits at the top) and chroma (RG16,
 * half size), width x height, over the block columns window (dvbridge_measured_window()); tag is given back with it.
 * false: not queued (every slot is in flight, or GL failed: the picture is not measured). */
bool dvbridge_measure_submit(struct dvbridge_measure *m, unsigned luma, unsigned chroma, int width, int height,
                             const int window[2], double pts, uint64_t tag);
/* Hades: the same for the picture of an HLG video that is sent as Dolby Vision (hlg:
   DVBRIDGE_BASE_HLG_TO_PQ of
 * dvbridge_render.h). It is measured as the picture that goes out is: each pixel's R'G'B' (BT.2020,
 * from the
 * limited range YCbCr) taken from HLG to ST 2084 through the HLG system of BT.2100 for a display of
 * 1000 cd/m2
 * (the inverse OETF, then the OOTF with the system gamma 1.2 and the BT.2020 luma of the scene
 * light), as
 * libplacebo draws it (dvbridge_render.c: hlg_to_pq()), before the 2x2 means. hlg false: as above.
 *  */
bool dvbridge_measure_submit_ex(struct dvbridge_measure *m, unsigned luma, unsigned chroma, int width, int height,
                                const int window[2], double pts, uint64_t tag, bool hlg);
/* The measurements that the GPU has finished, in the order they were queued, each to done(); one not finished stops
 * it (so that they come in order). Returns how many are still in flight. */
unsigned dvbridge_measure_collect(struct dvbridge_measure *m,
                                  void (*done)(const struct dvbridge_measured_raw *raw, uint64_t tag, void *context),
                                  void *context);
/* What is in flight is dropped (a seek, a new stream) */
void dvbridge_measure_reset(struct dvbridge_measure *m);

#ifdef __cplusplus
}
#endif
#endif
