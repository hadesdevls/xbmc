/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>

/*!
 * \file
 * \brief Hades: HDR10 mapped by its own scene, measured further ahead (videoscreen.hadeshdr10lookahead, an expert
 *        setting, off by default)
 *
 * The scene of an HDR10 picture is measured on the pictures that the render manager has queued after the one it
 * presents (CRenderManager::Render(), CRendererVAAPIGLES::MeasureAhead(), dvbridge_measured.h), and the mapping rises
 * toward a light measured on them before its picture is shown (dvbridge_scene_map.c). With VA-API the queue is the 4
 * pictures that the decoder allows the renderer to keep (CDecoder::GetAllowedReferences()): 2 of them are queued
 * after the one presented. With the setting, the decoder keeps 2 more surfaces and render pictures (VAAPI.cpp,
 * Open()), and the queue is 6 pictures, 4 after the one presented, where the video is mapped by its scene
 * (CRenderInfo::scene_mapped). A light is then measured 4 pictures before it is shown, and the rise toward it is
 * shared over up to 5 pictures instead of 3: over the measurements of two films mapped to 100 cd/m2, the changes of
 * the curve of more than 1 Delta E ITP within a shot went from 5 to 1 on one of them, with or without libplacebo's
 * dynamic target, and from 9 to 7 on the other with it (none without it). Off, or where the video is not so mapped:
 * the queue and the surfaces are those of Kodi, as before.
 *
 * Why 2 and not more:
 * - the queue is at most NUM_BUFFERS (6) pictures (BaseRenderer.h), the buffers that every renderer has and that
 *   software decoding already fills; 8 pictures ahead would take a queue of 10;
 * - the surfaces of a VA-API decoder are made at most 32 at a time (CDecoder::ConfigVAAPI()), and
 *   nvidia-vaapi-driver gives a decoder context 32: AV1 keeps 21 references and 6 for the player, 29 with 2 more,
 *   where 6 more would ask for 33. HEVC and H.264 take at most 24 with them. Dual-layer Dolby Vision takes 6 more
 *   surfaces of its own and is not mapped by scene: it gets none.
 * Each surface of 2160p in P010 is about 24 MB of video memory (with nvidia-vaapi-driver, as it is decoded into).
 *
 * Pure: a host test runs it (scene_ahead_test.cpp).
 */

namespace KODI::RENDERQUEUE::SCENEAHEAD
{
//! the pictures more that the queue holds, and the surfaces and render pictures more that the decoder keeps
constexpr unsigned MORE = 2;
//! the most surfaces that a VA-API decoder makes (CDecoder::ConfigVAAPI())
constexpr unsigned SURFACES_MAX = 32;

/*!
 * \brief The surfaces (and render pictures) that a VA-API decoder adds for the look-ahead
 * \param wanted HDR10 is mapped by scene (videoscreen.hadeshdr10scenes) and the setting is on
 * \param pq the stream is PQ (SMPTE ST 2084)
 * \param dualLayer the stream is dual-layer Dolby Vision (CDVDVideoCodecFFmpeg::NeedsDVEnhancement())
 * \param surfaces the surfaces the decoder has without them
 * \return MORE, or 0 (as before) where any of these is not so or the surfaces would go above SURFACES_MAX
 */
inline unsigned DecoderMore(bool wanted, bool pq, bool dualLayer, unsigned surfaces)
{
  if (!wanted || !pq || dualLayer || surfaces > SURFACES_MAX - MORE)
    return 0;
  return MORE;
}

/*!
 * \brief The render queue of a video
 * \param allowed the pictures the decoder allows the renderer to keep (0: any)
 * \param renderBuffers the renderer's buffers (CRenderInfo::max_buffer_size)
 * \param lookAhead the pictures more that the decoder keeps for the look-ahead (DecoderMore())
 * \param sceneMapped the renderer maps the video by its scene (CRenderInfo::scene_mapped)
 * \return as Kodi sizes it, the allowed pictures within the renderer's buffers (all of them where the decoder
 *         allows any), with the decoder's look-ahead where the video is mapped by its scene; never above the
 *         renderer's buffers. The caller raises a queue under 2 to 2, as before.
 */
inline int Queue(int allowed, int renderBuffers, int lookAhead, bool sceneMapped)
{
  if (allowed <= 0)
    return renderBuffers;
  const int more = sceneMapped && lookAhead > 0 ? lookAhead : 0;
  return std::min(allowed + more, renderBuffers);
}
} // namespace KODI::RENDERQUEUE::SCENEAHEAD
