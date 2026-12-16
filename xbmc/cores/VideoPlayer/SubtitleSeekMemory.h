/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

/*!
 * \brief The text subtitle packets of one stream as they were read, to give back after a seek.
 *
 * A seek of the FFmpeg demuxer lands on the video keyframe at or before the target, and in
 * Matroska it starts reading at the cluster of that keyframe: a subtitle line stored before it
 * (it started earlier) is not read again, even if it is still on screen at the target. The text
 * codecs flush every line they had on a seek, so that line only comes back if it was read again.
 *
 * This memory keeps the packets of one stream as they are read, bounded in bytes and in time
 * around the newest one. After a seek, Recall() gives back the packets whose line is on screen
 * at the target (or ended shortly before it: a seek that is not accurate starts on the keyframe),
 * and remembers them: when the demuxer reads one of them again, TakeRecalled() says so and it is
 * not decoded twice. It holds only packets read from the file, so what it gives back is what a
 * read from the start of the line would have given.
 *
 * Only a packet with a known start and a duration is kept. A packet with a timestamp correction
 * of the player (a discontinuity) empties the memory and is not kept: the seek target and the
 * remembered times could then be on different timelines.
 */
class CSubtitleSeekMemory
{
public:
  struct Packet
  {
    double pts{DVD_NOPTS_VALUE};
    double dts{DVD_NOPTS_VALUE};
    double duration{0.0};
    std::vector<uint8_t> data;
    uint64_t order{0}; //!< insertion order, the oldest is dropped first

    double Start() const { return pts != DVD_NOPTS_VALUE ? pts : dts; }
    double End() const { return Start() + duration; }
    bool Same(double p, double d, double dur, const uint8_t* bytes, size_t size) const
    {
      return pts == p && dts == d && duration == dur && data.size() == size &&
             (size == 0 || std::memcmp(data.data(), bytes, size) == 0);
    }
  };

  static constexpr size_t MAX_BYTES = 2 * 1024 * 1024;
  static constexpr size_t PACKET_OVERHEAD = 64; //!< counted for each packet besides its data
  //! packets further than this from the newest one (film time) are dropped
  static constexpr double MAX_SPAN = 10.0 * 60.0 * DVD_TIME_BASE;
  //! lines that ended up to this long before the target are given back too
  static constexpr double RECALL_LEAD = 20.0 * DVD_TIME_BASE;

  /*!
   * \brief Keep a packet as it was read
   * \return true if it is kept now; false if it has no start or duration, is too big, has a
   *         timestamp correction, or is kept already (read again after a seek back)
   */
  bool Remember(
      double pts, double dts, double duration, double ptsOffset, const uint8_t* data, size_t size)
  {
    if (ptsOffset != 0.0)
    {
      Clear();
      return false;
    }
    const double start = pts != DVD_NOPTS_VALUE ? pts : dts;
    if (start == DVD_NOPTS_VALUE || duration == DVD_NOPTS_VALUE || !(duration > 0.0) ||
        size == 0 || data == nullptr || size + PACKET_OVERHEAD > MAX_BYTES)
      return false;

    auto it = std::lower_bound(m_packets.begin(), m_packets.end(), start,
                               [](const Packet& p, double t) { return p.Start() < t; });
    for (auto same = it; same != m_packets.end() && same->Start() == start; ++same)
    {
      if (same->Same(pts, dts, duration, data, size))
        return false;
    }

    Packet packet;
    packet.pts = pts;
    packet.dts = dts;
    packet.duration = duration;
    packet.data.assign(data, data + size);
    packet.order = m_order++;
    auto at = std::upper_bound(m_packets.begin(), m_packets.end(), start,
                               [](double t, const Packet& p) { return t < p.Start(); });
    m_packets.insert(at, std::move(packet));
    m_bytes += size + PACKET_OVERHEAD;
    Trim(start);
    return true;
  }

  /*!
   * \brief The packets to give back after a seek to target, in time order
   *
   * Those that start at or before target and end after target - RECALL_LEAD. They are kept as
   * given back until EndRecall(), for TakeRecalled().
   */
  std::vector<Packet> Recall(double target)
  {
    m_recalled.clear();
    m_recalledLast = DVD_NOPTS_VALUE;
    if (target == DVD_NOPTS_VALUE)
      return {};
    for (const Packet& p : m_packets)
    {
      if (p.Start() > target)
        break;
      if (p.End() > target - RECALL_LEAD)
        m_recalled.push_back(p);
    }
    if (!m_recalled.empty())
      m_recalledLast = m_recalled.back().Start();
    return m_recalled;
  }

  /*!
   * \brief A packet read after a seek: true if Recall() gave it back already
   *
   * Packets of one stream come in time order: once one starts after the last given back,
   * nothing more is expected.
   */
  bool TakeRecalled(double pts, double dts, double duration, const uint8_t* data, size_t size)
  {
    if (m_recalled.empty())
      return false;
    const double start = pts != DVD_NOPTS_VALUE ? pts : dts;
    for (auto it = m_recalled.begin(); it != m_recalled.end(); ++it)
    {
      if (it->Same(pts, dts, duration, data, size))
      {
        m_recalled.erase(it);
        return true;
      }
    }
    if (start != DVD_NOPTS_VALUE && m_recalledLast != DVD_NOPTS_VALUE && start > m_recalledLast)
      EndRecall();
    return false;
  }

  void EndRecall()
  {
    m_recalled.clear();
    m_recalledLast = DVD_NOPTS_VALUE;
  }

  void Clear()
  {
    m_packets.clear();
    m_bytes = 0;
    EndRecall();
  }

  size_t Size() const { return m_packets.size(); }
  size_t Bytes() const { return m_bytes; }
  size_t Expected() const { return m_recalled.size(); }

private:
  void Trim(double newest)
  {
    // further than MAX_SPAN from the newest packet, on either side (a seek far back starts anew)
    const size_t before = m_packets.size();
    m_packets.erase(std::remove_if(m_packets.begin(), m_packets.end(),
                                   [newest](const Packet& p)
                                   {
                                     return p.Start() < newest - MAX_SPAN ||
                                            p.Start() > newest + MAX_SPAN;
                                   }),
                    m_packets.end());
    if (m_packets.size() != before)
      Recount();

    while (m_bytes > MAX_BYTES && !m_packets.empty())
    {
      auto oldest = std::min_element(m_packets.begin(), m_packets.end(),
                                     [](const Packet& a, const Packet& b)
                                     { return a.order < b.order; });
      m_bytes -= oldest->data.size() + PACKET_OVERHEAD;
      m_packets.erase(oldest);
    }
  }

  void Recount()
  {
    m_bytes = 0;
    for (const Packet& p : m_packets)
      m_bytes += p.data.size() + PACKET_OVERHEAD;
  }

  std::vector<Packet> m_packets; //!< in order of start
  size_t m_bytes{0};
  uint64_t m_order{0};
  std::vector<Packet> m_recalled;
  double m_recalledLast{DVD_NOPTS_VALUE};
};

/*!
 * \brief The subtitle packets of every subtitle stream of a file as the demuxer reads them, to give
 *        the stream the user switches to what it needs without reading the file again.
 *
 * The demuxer reads every stream of the file and the player drops the packets of the streams it
 * does not play. On a switch to another subtitle stream, those of its packets that are on screen
 * now, and the ones read since (the demuxer is ahead of playback), were dropped: the player read
 * them again by taking the demuxer back to the playback time (CVideoPlayer::RereadSubtitleData()),
 * or by a seek. From a streaming service that is a new request to the server for what was read
 * already, and a seek where the server allows one connection to the file.
 *
 * This keeps the packets of every subtitle stream, as they were read, from the last discontinuity
 * of the reading (a seek, a new file: Reset()) on, bounded in bytes and to KEEP_BEHIND before the
 * playback time. Recall() gives a stream what its decoder needs to show what is on screen now and
 * then go on with the demuxer's next packets, or nothing when the memory does not hold it:
 *  - a PGS stream (Blu-ray graphics): from its last display set that starts an epoch or is an
 *    acquisition point at or before now (its composition state is not "normal": everything it
 *    shows is in it, and the decoder drops what came before), or, when it has none since the
 *    memory began at least PGS_QUIET before now, from now on (nothing it showed can be on screen);
 *  - a text stream: its lines that end after now, if the memory began at least TEXT_LEAD before
 *    now (a line that began earlier and is still on screen would be missing).
 * Every packet of the stream after those, up to the last one read, follows in order.
 */
class CSubtitleTrackMemory
{
public:
  struct Packet
  {
    double pts{DVD_NOPTS_VALUE};
    double dts{DVD_NOPTS_VALUE};
    double duration{0.0};
    std::vector<uint8_t> data;
    bool anchor{false}; //!< PGS: a display set whose composition state is not "normal"

    double Start() const { return pts != DVD_NOPTS_VALUE ? pts : dts; }
    double End() const { return Start() + (duration > 0.0 ? duration : 0.0); }
  };

  enum class Kind
  {
    PGS,
    TEXT,
  };

  static constexpr size_t MAX_BYTES_PER_STREAM = 4 * 1024 * 1024;
  static constexpr size_t MAX_BYTES = 24 * 1024 * 1024;
  static constexpr size_t PACKET_OVERHEAD = 64;
  static constexpr double KEEP_BEHIND = 60.0 * DVD_TIME_BASE;
  static constexpr double TEXT_LEAD = 10.0 * DVD_TIME_BASE;
  static constexpr double PGS_QUIET = 10.0 * DVD_TIME_BASE;

  //! Whether a PGS packet holds a presentation composition segment whose state is not "normal"
  static bool IsPgsAnchor(const uint8_t* data, size_t size)
  {
    // segments: type (1 byte), length (2), payload; the PCS (0x16) has its composition state at 7
    size_t pos = 0;
    while (data && pos + 3 <= size)
    {
      const uint8_t type = data[pos];
      const size_t length = (static_cast<size_t>(data[pos + 1]) << 8) | data[pos + 2];
      if (type == 0x16 && length >= 8 && pos + 3 + length <= size)
        return (data[pos + 3 + 7] & 0xC0) != 0;
      pos += 3 + length;
    }
    return false;
  }

  /*!
   * \brief A discontinuity of the reading (a seek, a new file): what is kept goes, and the memory
   *        begins again at the next packet read
   */
  void Reset()
  {
    m_streams.clear();
    m_bytes = 0;
    m_since = DVD_NOPTS_VALUE;
  }

  //! A packet of any stream was read: the memory begins at the first one after Reset()
  void NoteRead(double dts)
  {
    if (m_since == DVD_NOPTS_VALUE && dts != DVD_NOPTS_VALUE)
      m_since = dts;
  }

  /*!
   * \brief Keep a subtitle packet as it was read
   * \param playback the playback time now (DVD_NOPTS_VALUE if not known), for KEEP_BEHIND
   * \return false if it is not kept: no start, empty, too big, or kept already (read again)
   */
  bool Remember(int64_t demuxerId,
                int streamId,
                Kind kind,
                double pts,
                double dts,
                double duration,
                const uint8_t* data,
                size_t size,
                double playback)
  {
    const double start = pts != DVD_NOPTS_VALUE ? pts : dts;
    NoteRead(start);
    if (start == DVD_NOPTS_VALUE || !data || size == 0 ||
        size + PACKET_OVERHEAD > MAX_BYTES_PER_STREAM)
      return false;

    Stream& s = m_streams[{demuxerId, streamId}];
    s.kind = kind;
    // read again (the demuxer went back for the video alone, or to read subtitles again): kept
    auto at = std::upper_bound(s.packets.begin(), s.packets.end(), start,
                               [](double t, const Packet& p) { return t < p.Start(); });
    for (auto it = at; it != s.packets.begin();)
    {
      --it;
      if (it->Start() != start)
        break;
      if (it->data.size() == size && std::memcmp(it->data.data(), data, size) == 0)
        return false;
    }
    if (s.evictedUntil != DVD_NOPTS_VALUE && start < s.evictedUntil)
      return false;

    Packet p;
    p.pts = pts;
    p.dts = dts;
    p.duration = duration == DVD_NOPTS_VALUE ? 0.0 : duration;
    p.data.assign(data, data + size);
    p.anchor = kind == Kind::PGS && IsPgsAnchor(data, size);
    s.packets.insert(at, std::move(p));
    s.bytes += size + PACKET_OVERHEAD;
    m_bytes += size + PACKET_OVERHEAD;
    Trim(s, playback);
    while (m_bytes > MAX_BYTES)
    {
      auto largest =
          std::max_element(m_streams.begin(), m_streams.end(), [](const auto& a, const auto& b)
                           { return a.second.bytes < b.second.bytes; });
      if (largest == m_streams.end() || largest->second.packets.empty())
        break;
      EvictFront(largest->second);
    }
    m_peakBytes = std::max(m_peakBytes, m_bytes);
    return true;
  }

  /*!
   * \brief What a stream's decoder needs to show what is on screen at now and go on from the
   *        demuxer's next packet (see the class), in order
   * \param[out] from the time the packets given back begin at (the display set of a PGS stream)
   * \param[out] why why nothing is given back, for the log
   * \return false if the memory does not hold it: the stream has to be read again from the file
   */
  bool Recall(int64_t demuxerId,
              int streamId,
              Kind kind,
              double now,
              std::vector<Packet>& out,
              double& from,
              std::string& why) const
  {
    out.clear();
    from = DVD_NOPTS_VALUE;
    if (now == DVD_NOPTS_VALUE)
    {
      why = "the playback time is not known";
      return false;
    }
    if (m_since == DVD_NOPTS_VALUE)
    {
      why = "nothing has been read since the reading began again";
      return false;
    }
    const auto it = m_streams.find({demuxerId, streamId});
    const Stream* s = it != m_streams.end() ? &it->second : nullptr;
    // (DVD_NOPTS_VALUE is a large positive number: compared only when it is not that)
    double covered = m_since;
    if (s && s->evictedUntil != DVD_NOPTS_VALUE)
      covered = std::max(covered, s->evictedUntil);

    if (kind == Kind::PGS)
    {
      // the last display set that holds all it shows, at or before now
      std::ptrdiff_t anchor = -1;
      if (s)
      {
        for (std::ptrdiff_t i = 0; i < static_cast<std::ptrdiff_t>(s->packets.size()); i++)
        {
          if (s->packets[i].Start() > now)
            break;
          if (s->packets[i].anchor)
            anchor = i;
        }
      }
      if (anchor >= 0)
      {
        from = s->packets[anchor].Start();
        out.assign(s->packets.begin() + anchor, s->packets.end());
        return true;
      }
      if (covered > now - PGS_QUIET)
      {
        why = "it may show a display set that began before what is kept";
        return false;
      }
      from = now;
      if (s)
      {
        for (const Packet& p : s->packets)
        {
          if (p.Start() > now)
            out.push_back(p);
        }
      }
      return true;
    }

    if (covered > now - TEXT_LEAD)
    {
      why = "a line on screen now may have begun before what is kept";
      return false;
    }
    from = now;
    if (s)
    {
      for (const Packet& p : s->packets)
      {
        if (p.End() > now || p.Start() > now)
          out.push_back(p);
      }
    }
    return true;
  }

  size_t Bytes() const { return m_bytes; }
  size_t PeakBytes() const { return m_peakBytes; }
  void ResetPeak() { m_peakBytes = 0; }
  size_t Streams() const { return m_streams.size(); }
  size_t Packets() const
  {
    size_t n = 0;
    for (const auto& [key, s] : m_streams)
      n += s.packets.size();
    return n;
  }
  double Since() const { return m_since; }

private:
  struct Stream
  {
    Kind kind{Kind::TEXT};
    std::vector<Packet> packets; //!< in order of start
    size_t bytes{0};
    double evictedUntil{DVD_NOPTS_VALUE}; //!< the start of the latest packet that went
  };

  void EvictFront(Stream& s)
  {
    const Packet& p = s.packets.front();
    s.evictedUntil =
        s.evictedUntil == DVD_NOPTS_VALUE ? p.Start() : std::max(s.evictedUntil, p.Start());
    s.bytes -= p.data.size() + PACKET_OVERHEAD;
    m_bytes -= p.data.size() + PACKET_OVERHEAD;
    s.packets.erase(s.packets.begin());
  }

  void Trim(Stream& s, double playback)
  {
    while (!s.packets.empty() &&
           ((playback != DVD_NOPTS_VALUE && s.packets.front().Start() < playback - KEEP_BEHIND) ||
            s.bytes > MAX_BYTES_PER_STREAM))
      EvictFront(s);
  }

  std::map<std::pair<int64_t, int>, Stream> m_streams;
  size_t m_bytes{0};
  size_t m_peakBytes{0};
  double m_since{DVD_NOPTS_VALUE};
};

/*!
 * \brief The text subtitle packets decoded since the last flush, by their times and bytes: a line
 *        that a search after a seek found in the file (SubtitleSeekSearch.h) and that the demuxer
 *        reads too, or that the memory gave back, is decoded once, whichever comes first.
 */
class CSubtitleSeekSeen
{
public:
  static constexpr size_t MAX_PACKETS = 1024; //!< since the flush; the oldest is forgotten first

  //! True if a packet with these times and bytes was decoded since Clear(); if not, it is noted
  bool SeenOrNote(double pts, double duration, const uint8_t* data, size_t size)
  {
    const Key key{pts, duration, size, Hash(data, size)};
    for (const Key& k : m_keys)
    {
      if (k.pts == key.pts && k.duration == key.duration && k.size == key.size &&
          k.hash == key.hash)
        return true;
    }
    m_keys.push_back(key);
    if (m_keys.size() > MAX_PACKETS)
      m_keys.pop_front();
    return false;
  }

  void Clear() { m_keys.clear(); }
  size_t Size() const { return m_keys.size(); }

private:
  struct Key
  {
    double pts;
    double duration;
    size_t size;
    uint64_t hash;
  };

  //! FNV-1a, 64 bits
  static uint64_t Hash(const uint8_t* data, size_t size)
  {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; data && i < size; i++)
    {
      h ^= data[i];
      h *= 0x100000001b3ULL;
    }
    return h;
  }

  std::deque<Key> m_keys;
};
