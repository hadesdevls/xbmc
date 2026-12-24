/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/HadesPlayerInfo.h"

#include <cstdint>
#include <optional>
#include <string>

//! Hades: the badges of a video that starts (videoscreen.hadesstartbadges, off by default): the formats of the
//! picture and of the sound that go out, over the video for a few seconds (CGUIDialogHadesBadges). They say what the
//! display and the sound output are sent, never what the file is: a film in Dolby Vision that goes out in HDR10 says
//! HDR10, and Dolby Atmos that is decoded here says PCM. What is not known is left out.
namespace KODI::UTILS::START_BADGES
{

struct Badge
{
  std::string name; //!< "Dolby Vision"; empty: no badge
  std::string detail; //!< "FEL"

  bool operator==(const Badge&) const = default;
};

struct Badges
{
  Badge picture;
  Badge sound;

  bool Empty() const { return picture.name.empty() && sound.name.empty(); }
  bool operator==(const Badges&) const = default;
};

/*!
 * \brief The picture
 * \param output what the display is sent (hades.out.hdrtype); empty: not known
 * \param native it is Dolby Vision that Kodi composes and sends itself (hades.dv.state)
 * \param layers what that is composed of (hades.dv.layers): FEL and MEL only where the enhancement layer is in the
 *        picture; a layer that is missing (FELGAP) or not decoded (MELSKIP) is not named
 * \param source what the video is (hades.src.hdrtype): SDR is only said of a video that is not
 */
inline Badge PictureOf(const std::string& output,
                       bool native,
                       const std::string& layers,
                       const std::string& source)
{
  if (output == "dolbyvision")
    return {"Dolby Vision", native && (layers == "FEL" || layers == "MEL") ? layers : ""};
  if (output == "hdr10plus")
    return {"HDR10+", ""};
  if (output == "hdr10")
    return {"HDR10", ""};
  if (output == "hlg")
    return {"HLG", ""};
  if (output == "sdr" && !source.empty() && source != "sdr")
    return {"SDR", ""};
  return {};
}

/*!
 * \brief The sound that is passed through to the display or receiver
 * \param sent the kind of bitstream that the sink of the audio engine was opened with (BitstreamName())
 * \param codec the codec of the stream that plays (VideoPlayer.AudioCodec): its objects are in what is sent only where
 *        that is this same stream, not one that Kodi encodes again
 */
inline Badge PassedThrough(const std::string& sent, const std::string& codec)
{
  if (sent == "truehd")
    return codec == "truehd_atmos" ? Badge{"Dolby Atmos", "TrueHD"} : Badge{"Dolby TrueHD", ""};
  if (sent == "eac3")
    return codec == "eac3_ddp_atmos" ? Badge{"Dolby Atmos", "Dolby Digital+"}
                                     : Badge{"Dolby Digital+", ""};
  if (sent == "ac3")
    return {"Dolby Digital", ""};
  if (sent == "dtshd_ma")
    return codec == "dtshd_ma_x" || codec == "dtshd_ma_x_imax" ? Badge{"DTS:X", "DTS-HD MA"}
                                                               : Badge{"DTS-HD MA", ""};
  if (sent == "dtshd")
    return {"DTS-HD", ""};
  if (sent == "dts")
    return {"DTS", ""};
  if (sent == "mlp")
    return {"MLP", ""};
  return {};
}

//! The sound that is decoded here, by the channels that the sink was opened with
inline Badge Decoded(int channels)
{
  const std::string layout = PLAYERINFO::ChannelsName(channels);
  return layout.empty() ? Badge{} : Badge{"PCM", layout};
}

/*!
 * \brief When they are shown: once for each video, from when what goes out has settled (the playback summary is ready,
 *        PlaybackSummary.h) and for SHOWN_MS in all; not while something else is over the video, nor while what goes
 *        out changes. Never later than GIVE_UP_MS after it settled: by then the video has not just started.
 */
class CShow
{
public:
  static constexpr uint32_t SHOWN_MS = 6000;
  static constexpr uint32_t GIVE_UP_MS = 20000;

  /*!
   * \brief What the playback summary says, each time it is looked at
   * \param on the setting; turned on during a video it waits for the next one
   * \param video the number of the video that plays; nothing where none does
   * \param ready what goes out has settled
   */
  void Update(
      uint32_t now, bool on, std::optional<unsigned int> video, bool ready, const Badges& badges)
  {
    if (video != m_video)
    {
      m_video = video;
      m_settled.reset();
      m_done = !on;
      m_shownMs = 0;
    }
    m_ready = video && ready;
    m_badges = badges;
    if (m_ready && !m_settled)
      m_settled = now;
    m_done = m_done || !on;
  }
  /*!
   * \brief Whether they are on the screen now, each frame
   * \param free nothing else is over the video (its controls, a dialog, the player information)
   */
  bool Visible(uint32_t now, bool free)
  {
    if (m_was && !m_done)
      m_shownMs += now - m_last;
    m_last = now;
    if (m_settled && (m_shownMs >= SHOWN_MS || now - *m_settled >= GIVE_UP_MS))
      m_done = true;
    m_was = m_ready && !m_done && free && !m_badges.Empty();
    return m_was;
  }
  const Badges& Shown() const { return m_badges; }

private:
  std::optional<unsigned int> m_video;
  std::optional<uint32_t> m_settled; //!< when this video first settled
  bool m_ready{false};
  bool m_done{true};
  bool m_was{false};
  uint32_t m_last{0};
  uint32_t m_shownMs{0};
  Badges m_badges;
};

} // namespace KODI::UTILS::START_BADGES
