/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include <libavutil/avutil.h>
#include <libavutil/frame.h>
}

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

/*!
 * \brief Hades: the times by which the pictures of the two Dolby Vision layers are paired
 *
 * The enhancement picture of a base picture is found by its time (tools/dvbridge/dvbridge_fel.h), and it may
 * come in another packet than its base picture. The times that a packet has when it comes to the decoder are the
 * player's, not the stream's: where the times of the stream jump (the next clip of a Blu-ray title starts at
 * times of its own), CVideoPlayer::CheckContinuity() moves the times of all packets from there on, so that its
 * clock goes on; and while it is not sure of the jump, until the other stream has it too, the packets have no
 * time at all. Paired by those times, the layer had to start again at every such place, the base pictures
 * that were still in the decoder went out without it, and so did every picture of the new clip up to its second
 * random-access picture when its first one came without a time: up to a second of the video at each join.
 *
 * Here every packet keeps the time that the demuxer gave it. Where those go back, a new run of the stream starts:
 * its times are put after every one of the run before it, so that no time is that of two pictures, and a later
 * picture always has a later time. Nothing starts again: the layers go on through the join as the stream has
 * them.
 *
 * The times of a packet are in microseconds, as FFmpeg gets them (AV_TIME_BASE). One thread.
 */
class CDVPairingTime
{
public:
  //! How far the times go back at least where a new run starts. The decoding times of a stream only go forward;
  //! a packet whose time is a little less than that of the one before it (a damaged stream) starts none.
  static constexpr int64_t BACK = AV_TIME_BASE / 2;
  //! From the last time of a run to the first one of the next: more than two pictures of one packet are apart
  //! (CDVLayerMerge::MAX_LAYER_APART, 10 s)
  static constexpr int64_t GAP = 30 * int64_t{AV_TIME_BASE};
  //! Packets whose times are known: more than a decoder holds, with what waits for its enhancement pictures
  static constexpr size_t PACKETS = 512;
  //! A number has this many bits
  static constexpr unsigned int NUMBER_BITS = 31;

  /*!
   * \brief The next packet for the decoder
   * \param pts, dts as the demuxer gave them; AV_NOPTS_VALUE when it gave none
   *
   * A packet that the decoder did not take is given again, with the same result, until Taken().
   */
  void Next(int64_t pts, int64_t dts)
  {
    int64_t shift = m_shift;
    // (a container without decoding times has no jumps to look for: Matroska)
    if (dts != AV_NOPTS_VALUE && m_lastDts != AV_NOPTS_VALUE && dts < m_lastDts &&
        m_lastDts - dts >= BACK && m_latest != AV_NOPTS_VALUE)
      shift = m_latest + GAP - dts;
    m_next.shift = shift;
    m_next.dts = dts;
    m_next.number = (m_count + 1) & NUMBER_MASK;
    m_next.time = pts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : pts + shift;
    Entry& entry = m_entries[m_next.number % PACKETS];
    entry.number = m_next.number;
    entry.time = m_next.time;
  }

  //! The time that its picture is paired by; AV_NOPTS_VALUE when the demuxer gave it none
  int64_t Time() const { return m_next.time; }
  //! What of it goes through the decoder to its picture (never 0)
  uint64_t Number() const { return m_next.number; }
  //! What the demuxer's time 0 is in this run
  int64_t Zero() const { return m_next.shift; }

  //! The decoder took it
  void Taken()
  {
    if (m_next.shift != m_shift)
      ++m_joins;
    m_shift = m_next.shift;
    ++m_count;
    // (the numbers start again after 1, so that none is 0)
    if ((m_count & NUMBER_MASK) == NUMBER_MASK)
      ++m_count;
    if (m_next.dts != AV_NOPTS_VALUE)
      m_lastDts = m_next.dts;
    for (const int64_t time :
         {m_next.time, m_next.dts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : m_next.dts + m_shift})
      if (time != AV_NOPTS_VALUE)
        m_latest = m_latest == AV_NOPTS_VALUE ? time : std::max(m_latest, time);
  }

  //! The time of the packet of a picture, by its number; AV_NOPTS_VALUE when it had none, and for a packet from
  //! before the last Flush()
  int64_t TimeOf(uint64_t number) const
  {
    const Entry& entry = m_entries[number % PACKETS];
    return number && entry.number == number ? entry.time : AV_NOPTS_VALUE;
  }

  /*!
   * \brief The enhancement picture that was found by those times goes on with the time of its base picture
   * \param layer the enhancement picture
   * \param picture the time that the base picture has for the renderer (VideoPicture::doviSourcePts)
   *
   * The bridge adds a layer only to the picture of the same time (dvbridge_render_rgb()), so that one left from
   * another picture is never added, and it has the player's times. Those are not the times above: they are moved
   * where the times of the stream jump, and Kodi cuts them to whole microseconds where these are rounded, so that
   * one picture in fifty of a Matroska film was a microsecond off, and went out without its layer.
   */
  static void Paired(AVFrame& layer, int64_t picture) { layer.pts = picture; }

  //! The decoder is flushed: a seek, whose times may be any
  void Flush()
  {
    m_entries.fill({});
    m_next = {};
    m_shift = 0;
    m_lastDts = m_latest = AV_NOPTS_VALUE;
  }

  //! Runs that started where the times went back, since the stream opened
  unsigned int Joins() const { return m_joins; }

private:
  static constexpr uint64_t NUMBER_MASK = (uint64_t{1} << NUMBER_BITS) - 1;
  struct Entry
  {
    uint64_t number = 0;
    int64_t time = AV_NOPTS_VALUE;
  };
  struct Given
  {
    uint64_t number = 0;
    int64_t time = AV_NOPTS_VALUE;
    int64_t dts = AV_NOPTS_VALUE;
    int64_t shift = 0;
  };
  std::array<Entry, PACKETS> m_entries{};
  Given m_next;
  uint64_t m_count = 0;
  int64_t m_shift = 0;
  int64_t m_lastDts = AV_NOPTS_VALUE;
  int64_t m_latest = AV_NOPTS_VALUE; //!< the latest time given, of any run
  unsigned int m_joins = 0;
};
