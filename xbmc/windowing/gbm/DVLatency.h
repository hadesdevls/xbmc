/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: how much later than for the ordinary output the render manager chooses a frame of
 *        native Dolby Vision output (GetFrameLatencyAdjustment(), in ms)
 *
 * The render manager chooses a frame for the display latency that Kodi takes, the same for every
 * way of presenting it: the buffers plus one, three refresh periods. The ordinary output draws the
 * frame chosen in a pass, waits for the flip of the frame before it and commits without waiting:
 * the frame flips two periods after it was chosen. Native Dolby Vision presented the way that waits
 * commits and returns with the flip: one period after it was chosen, one period earlier against
 * the sound than the ordinary output of Kodi. A frame presented a frame ahead commits without
 * waiting and flips two periods after it was chosen, as the ordinary output. Measured in the
 * hardware test of 1.0 RC4 (the flips against the player's clock): the two ways of native output
 * within 4 ms of each other (CDVAhead had them chosen a period apart), and on the AMD integrated
 * graphics 50 to 77 ms before the ordinary output of the same title at 23.976 Hz, one period of
 * 41.7 ms by the code plus where in its period each playback starts.
 *
 * So a frame of native output presented the way that waits is chosen one period later than Kodi's
 * latency says, and one presented a frame ahead as the ordinary output: what is seen against what
 * is heard is the same with and without native output, and with and without frames ahead. Nothing
 * changes which frames are shown at which refresh rate (the cadence): only which refresh a frame
 * starts at, by one, as the way of presenting changes.
 *
 * The latency that Kodi takes is itself a period longer than the flip of the ordinary output (three
 * periods for two): all three ways put the picture a period before its sound. That is measured,
 * with this adjustment in it, and corrected in whole periods on top of it (MeasuredLatency.h).
 */
inline double DVFrameLatencyAdjustmentMs(bool nativeOutput, bool ahead, double periodMs)
{
  if (!nativeOutput || !(periodMs > 0.0))
    return 0.0;
  return ahead ? 0.0 : periodMs;
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
