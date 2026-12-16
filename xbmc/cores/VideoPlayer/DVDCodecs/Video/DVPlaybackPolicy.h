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

//! Native output now, in the current output mode (the renderer's question).
bool WantsNativeOutput(const CDVDStreamInfo& stream);
bool WantsNativeOutput(const VideoPicture* picture);
//! Native output in a transport mode, whatever the current mode: the stream and the decoder set
//! up for it (dual-layer decoding, mode selection) before the output switches to that mode.
bool WantsNativeOutputMode(const CDVDStreamInfo& stream);
bool WantsNativeOutputMode(const VideoPicture* picture);
} // namespace DVBRIDGE
