/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <initializer_list>

class CDVDStreamInfo;
class VideoPicture;

namespace DVBRIDGE
{
// Keep software metadata probes and ordinary HDR/SDR playback on Kodi's path.
constexpr bool Eligible(bool standardDVDisplay, bool transportAvailable,
                        bool dolbySource, bool softwareProbe, bool interlaced, bool stereo)
{
  return standardDVDisplay && transportAvailable && dolbySource &&
         !softwareProbe && !interlaced && !stereo;
}

/*!
 * \brief Hades: whether the Dolby Vision metadata that FFmpeg attached to a picture may be that
 *        of an earlier picture, because the access unit of this one carried none
 * \param hevc the stream is HEVC
 * \param codedRpu the picture also came with its RPU as coded (AV_FRAME_DATA_DOVI_RPU_BUFFER)
 *
 * FFmpeg's HEVC decoder attaches the last RPU it parsed to every picture, and the RPU as coded
 * only to the picture whose access unit carried one. Its AV1 decoders attach what they parsed
 * from the metadata OBU of the picture's own temporal unit and nothing to a picture without
 * one, and no decoder but the HEVC one attaches the RPU as coded: there the metadata of a
 * picture is its own. (But for a payload of a kind that FFmpeg does not parse: either decoder
 * then attaches what it has from before, the HEVC one with the RPU as coded.)
 */
constexpr bool RpuRepeated(bool hevc, bool codedRpu)
{
  return hevc && !codedRpu;
}

// Native Dolby Vision Standard output is sent as 3840x2160 progressive at a CTA rate from 23.976
// to 60 Hz (VICs 93 to 97 and their 1000/1001 variants): Dolby Vision Standard over HDMI goes up
// to 60 Hz, and the kernel backends accept only these timings.
inline bool IsTransportMode(int width, int height, double refresh, bool interlaced)
{
  if (width != 3840 || height != 2160 || interlaced)
    return false;
  for (const double rate :
       {24000.0 / 1001, 24.0, 25.0, 30000.0 / 1001, 30.0, 50.0, 60000.0 / 1001, 60.0})
    if (refresh > rate - 0.012 && refresh < rate + 0.012)
      return true;
  return false;
}

// Above 30 Hz, the transport needs a display that takes Dolby Vision at 2160p60 (VICs 96 and 97):
// every version 2 Dolby VSVDB, and the version 1 blocks that advertise it.
inline bool TransportRateNeeds2160p60(double refresh)
{
  return refresh > 30.5;
}

//! The display takes native output at this refresh rate (see TransportRateNeeds2160p60).
bool DisplayTakesRate(double refresh);

//! Native output now, in the current output mode (the renderer's question).
bool WantsNativeOutput(const CDVDStreamInfo& stream);
bool WantsNativeOutput(const VideoPicture* picture);
//! Native output in a transport mode, whatever the current mode: the stream and the decoder set
//! up for it (dual-layer decoding, mode selection) before the output switches to that mode.
bool WantsNativeOutputMode(const CDVDStreamInfo& stream);
bool WantsNativeOutputMode(const VideoPicture* picture);
//! A new video starts (VideoPlayer, once per file, before its input and streams open): the display
//! is looked at again and, when it changed, native output disabled by a failure is tried with it.
void NewVideo();
//! The video opened (its input and demuxer): after a failure, it counts towards trying native
//! output again.
void VideoOpened();
//! A Dolby Vision video opened without native output (VideoPlayer, once per file): when the display
//! offers Dolby Vision Low-Latency only (a TV input in its game mode), the user is told how to get
//! native output, once for that state of the display.
void DolbyVisionWithoutNativeOutput();
} // namespace DVBRIDGE
