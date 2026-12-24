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
#include <libavcodec/packet.h>
#include <libavutil/avutil.h>
}

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

/*!
 * \brief Hades: a stream that goes on after its decoder was drained in the middle of it
 *
 * When no packet has come for ten frame periods, the video thread takes the stream for a still
 * frame and drains the decoder (CVideoPlayerVideo::Process(): DVD_CODEC_CTRL_DRAIN): the decoder is
 * sent its end, so that the pictures it holds come out. A decoder that has been sent its end takes
 * no packet until it is flushed (FFmpeg's avcodec_send_packet() answers AVERROR_EOF), and once it is
 * flushed it has none of the pictures that the next packets refer to. A stream that was not still,
 * but had only run dry for a moment (a slow network, a seek over a network), lost the packets that
 * came while the decoder still gave its pictures, and every picture after them until its next
 * random-access point, which FFmpeg's HEVC decoder does not make without their references: the video
 * stood still for that long. With Dolby Vision FEL, the enhancement layer, which is drained with the
 * base layer, also threw away the pictures it had decoded for the base pictures still to come out:
 * a base packet that came while it was drained started it again.
 *
 * This keeps the packets of an HEVC stream from its last random-access point on (an IRAP picture,
 * which its packets say). A packet that comes once the decoder has been sent its end waits until the
 * decoder has given every picture it held (Arrived(): WAIT; the caller says that it did not take the
 * packet, and the player gives it again). Then the decoder starts again at that random-access point
 * (RESTART): the caller flushes it (Reset()), takes the kept packets (TakeKept()) and gives them back
 * here (GiveAgain()), and gives them to the decoder again, one at a time as it takes them (HasAgain(),
 * Again(), GivenAgain()), before the packet that came. The pictures they make went out before, and
 * are left out (Drop()): each packet given again carries a mark of this restart (its opaque_ref,
 * which the decoder hands on to its picture, AV_CODEC_FLAG_COPY_OPAQUE), the caller tells each
 * picture that the decoder makes (Decoded()), and only a picture made from a packet given again is
 * left out, whatever its time; a picture of a packet that came after the drain goes out, also when the
 * times of the stream went back without a flush. The stream then goes on as if it had not run dry,
 * with both layers of a Dolby Vision
 * stream: the enhancement layer starts again with the base layer, at the same packet, as after a
 * seek to it.
 *
 * Without a random-access point kept, the decoder starts again at the packet that came (TAKE), as
 * before: a stream of another codec (nothing is kept: Configure()), more packets or bytes since the
 * random-access point than are kept (PACKETS_MAX, BYTES_MAX), a packet without a time since then, or
 * a decoder that does not give its end in WAIT_MAX_MS. Why() says which. A stream that is drained at
 * its end and does not go on keeps its packets until it is flushed or closed.
 *
 * One decoder thread.
 */
class CDrainRestart
{
public:
  //! What a packet that comes to the decoder does
  enum class Arrival
  {
    TAKE, //!< it is given to the decoder (after a flush, if the decoder gave its end), as before
    WAIT, //!< it is not taken: the decoder still gives the pictures it held when it was drained
    RESTART //!< the decoder starts again at the random-access point kept, then it is given
  };

  //! What the decoder was given with a packet besides the packet itself: kept with it
  struct Info
  {
    double dts = 0.0; //!< DemuxPacket::dts
    double ptsOffset = 0.0; //!< DemuxPacket::m_ptsOffset
    bool recoveryPoint = false; //!< DemuxPacket::recoveryPoint
    bool decodeOnly = false; //!< DemuxPacket::decodeOnly
    //! the times of the packet as the demuxer gave it, as FFmpeg's (CDVPairingTime)
    int64_t demuxPts = AV_NOPTS_VALUE;
    int64_t demuxDts = AV_NOPTS_VALUE;
  };

  //! A packet kept: a copy of the packet as the decoder was given it (data and side data), what came
  //! with it, and the time that its picture comes out with (as the caller compares it in Drop())
  struct Kept
  {
    AVPacket* packet = nullptr;
    Info info;
    double time = 0.0;
  };

  //! The packets kept since a random-access point, and their bytes, at most: every packet is copied
  //! (the demuxer's packet is not the decoder's to keep). 300 packets are 5 s at 60 frames a second and
  //! 12.5 s at 24; 64 MiB are 5 s at 100 Mbit/s. A group of pictures of an Ultra HD Blu-ray lasts 1 s at
  //! most (about 12 MiB at its highest rate), and streaming services make theirs of 2 to 4 s. Past
  //! either bound nothing is kept until the next random-access point, and a drain in that time is
  //! followed by the decoder starting again at the packet that came, as before, which the log says
  //! (Note()).
  static constexpr size_t PACKETS_MAX = 300;
  static constexpr size_t BYTES_MAX = size_t{64} << 20;
  //! How long a packet waits for the decoder to give the pictures it held, at most
  static constexpr int64_t WAIT_MAX_MS = 3000;
  CDrainRestart() = default;
  CDrainRestart(const CDrainRestart&) = delete;
  CDrainRestart& operator=(const CDrainRestart&) = delete;
  ~CDrainRestart()
  {
    Free(m_kept);
    Free(m_again);
    av_buffer_unref(&m_mark);
  }

  //! keep: the decoder decodes HEVC; extradata: its configuration, which says how its packets are
  //! framed (an hvcC record: a length before each unit; otherwise start codes)
  void Configure(bool keep, const uint8_t* extradata, int size)
  {
    m_keep = keep;
    m_lengthSize = extradata && size >= 23 && extradata[0] == 1 ? (extradata[21] & 3) + 1 : 0;
    Reset();
  }
  bool Keeps() const { return m_keep; }

  //! The decoder took a packet (also one given again); time: the time that its picture comes out with
  void Taken(const AVPacket& packet, const Info& info, double time)
  {
    if (!m_keep)
      return;
    if (RandomAccess(packet.data, packet.size))
    {
      Free(m_kept);
      m_bytes = 0;
      m_valid = true;
      m_why.clear();
      m_accessTime = time;
    }
    if (!m_valid)
      return;
    if (packet.pts == AV_NOPTS_VALUE)
      return Invalidate("a packet without a time came after the last random-access point");
    if (m_kept.size() >= PACKETS_MAX || packet.size < 0 ||
        static_cast<size_t>(packet.size) > BYTES_MAX - m_bytes)
      return Invalidate("more packets came after the last random-access point than are kept");
    AVPacket* copy = av_packet_clone(&packet);
    if (!copy)
      return Invalidate("a packet could not be kept");
    m_kept.push_back({copy, info, time});
    m_bytes += static_cast<size_t>(packet.size);
  }

  //! The decoder was sent its end
  void Drained()
  {
    if (!m_drained)
    {
      m_drained = true;
      m_ended = false;
      m_waitSince = -1;
    }
  }
  //! The decoder has been sent its end, and has not given it yet
  bool Draining() const { return m_drained && !m_ended; }
  //! The decoder gave its end: every picture it held has come out
  void Ended()
  {
    if (m_drained)
      m_ended = true;
  }

  //! A packet comes to the decoder, at nowMs (of a steady clock)
  Arrival Arrived(int64_t nowMs)
  {
    if (!m_keep || !m_drained)
      return Arrival::TAKE;
    if (!m_ended)
    {
      if (m_gaveUp)
        return Arrival::TAKE;
      if (m_waitSince < 0)
        m_waitSince = nowMs;
      if (nowMs - m_waitSince <= WAIT_MAX_MS)
        return Arrival::WAIT;
      // the decoder does not give its end: the packets go to it as before, which loses them
      Invalidate("the decoder did not give the pictures it held within 3 s of being drained");
      m_gaveUp = true;
      m_note = "the decoder did not give the pictures it held within 3 s of being drained: the "
               "packets that come go to it as before, and its pictures until the next "
               "random-access point are lost";
      return Arrival::TAKE;
    }
    if (m_valid && !m_kept.empty())
      return Arrival::RESTART;
    if (!m_gaveUp && !m_noted)
      m_note = "the stream goes on after its decoder was drained, and the decoder starts again at "
               "the packet that came, without the pictures it refers to (" +
               (m_why.empty() ? std::string("no packet was kept") : m_why) +
               "): its pictures until the next random-access point are lost";
    m_noted = true;
    return Arrival::TAKE;
  }

  //! What the last Arrived() did that the log should say, once (empty: nothing)
  std::string Note() { return std::exchange(m_note, {}); }

  //! The packets kept, taken out to be given again; the caller resets the decoder (Reset() resets
  //! this) and gives them back with GiveAgain()
  std::deque<Kept> TakeKept() { return std::exchange(m_kept, {}); }
  //! The time of the picture of the random-access point kept (for the log)
  double AccessTime() const { return m_accessTime; }

  //! The packets to give the decoder again, before anything else, each with the mark of this restart
  void GiveAgain(std::deque<Kept> kept)
  {
    Free(m_again);
    m_again = std::move(kept);
    m_made.clear();
    av_buffer_unref(&m_mark);
    m_mark = av_buffer_allocz(1);
    for (Kept& k : m_again)
    {
      av_buffer_unref(&k.packet->opaque_ref);
      k.packet->opaque_ref = m_mark ? av_buffer_ref(m_mark) : nullptr;
    }
    ++m_restarts;
    m_givenAgain += m_again.size();
  }
  bool HasAgain() const { return !m_again.empty(); }
  //! The next one (HasAgain()); the caller may change its packet's opaque, as for any packet
  Kept& Again() { return m_again.front(); }
  //! ... which the decoder took
  void GivenAgain()
  {
    if (m_again.empty())
      return;
    av_packet_free(&m_again.front().packet);
    m_again.pop_front();
  }

  //! The decoder made a picture (each one, as it makes it: Kodi's GetPictureCommon()), from a packet
  //! whose opaque_ref it hands on (mark), with the time it comes out with
  void Decoded(const AVBufferRef* mark, double time)
  {
    if (mark && m_mark && mark->data == m_mark->data)
      m_made.push_back(time);
  }
  //! A picture comes out of the decoder with this time: whether it is left out, a picture made from a
  //! packet given again (it went out before the drain). Only such a picture is.
  bool Drop(double time)
  {
    for (auto it = m_made.begin(); it != m_made.end(); ++it)
    {
      if (*it == time)
      {
        m_made.erase(it);
        ++m_dropped;
        return true;
      }
    }
    return false;
  }

  //! The decoder was flushed (a seek, a restart): nothing kept is of use
  void Reset()
  {
    Free(m_kept);
    Free(m_again);
    m_bytes = 0;
    m_valid = false;
    m_why = "no random-access point came since the decoder started";
    m_drained = m_ended = m_gaveUp = m_noted = false;
    m_waitSince = -1;
    m_note.clear();
    m_made.clear();
  }

  //! For the log: restarts, packets given again, and pictures left out, since the stream opened
  unsigned Restarts() const { return m_restarts; }
  size_t GivenAgainCount() const { return m_givenAgain; }
  size_t DroppedCount() const { return m_dropped; }
  size_t KeptCount() const { return m_kept.size(); }

  //! Whether a packet is a random-access point of HEVC: the first unit of its video coding layer is of
  //! an IRAP picture (BLA, IDR or CRA, types 16 to 23), with the framing given (0: start codes)
  static bool RandomAccess(const uint8_t* data, int size, int lengthSize)
  {
    if (!data || size <= 0)
      return false;
    const uint8_t* p = data;
    const uint8_t* const end = data + size;
    if (lengthSize)
    {
      while (end - p > lengthSize)
      {
        size_t length = 0;
        for (int i = 0; i < lengthSize; ++i)
          length = length << 8 | *p++;
        if (length < 2 || length > static_cast<size_t>(end - p))
          return false;
        const int type = p[0] >> 1 & 0x3f;
        if (type < 32)
          return type >= 16 && type <= 23;
        p += length;
      }
      return false;
    }
    // (a unit holds no 00 00 01: a start code is the first one found)
    while (end - p >= 4)
    {
      if (p[0] || p[1] || p[2] != 1)
      {
        ++p;
        continue;
      }
      const int type = p[3] >> 1 & 0x3f;
      if (type < 32)
        return type >= 16 && type <= 23;
      p += 3;
    }
    return false;
  }
  bool RandomAccess(const uint8_t* data, int size) const
  {
    return RandomAccess(data, size, m_lengthSize);
  }

private:
  static void Free(std::deque<Kept>& list)
  {
    for (Kept& k : list)
      av_packet_free(&k.packet);
    list.clear();
  }
  void Invalidate(const char* why)
  {
    Free(m_kept);
    m_bytes = 0;
    m_valid = false;
    m_why = why;
  }

  bool m_keep = false;
  int m_lengthSize = 0;
  std::deque<Kept> m_kept; //!< from the last random-access point on
  size_t m_bytes = 0;
  bool m_valid = false; //!< m_kept holds every packet since a random-access point
  std::string m_why = "no random-access point came since the decoder started";
  double m_accessTime = 0.0;
  bool m_drained = false;
  bool m_ended = false;
  bool m_gaveUp = false; //!< it did not end within WAIT_MAX_MS: packets are not kept waiting
  bool m_noted = false;
  std::string m_note;
  int64_t m_waitSince = -1;
  std::deque<Kept> m_again; //!< to give the decoder again
  AVBufferRef* m_mark = nullptr; //!< the mark of the packets given again in the last restart
  std::vector<double> m_made; //!< the times of the pictures made of them, which have not come out yet
  unsigned m_restarts = 0;
  size_t m_givenAgain = 0;
  size_t m_dropped = 0;
};
