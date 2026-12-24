/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDInputStreams/BlurayPip.h"
#include "DVDInputStreams/BlurayPipClip.h"
#include "DVDStreamInfo.h"
#include "DiscPipSound.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVCodecParserContext;
class CDVDInputStream;

namespace KODI::DISCPIP
{
//! What a commentary needs of the disc that plays. From any thread, until it is gone
struct Disc
{
  //! A clip, decrypted; nothing where it cannot be opened
  std::function<std::shared_ptr<CDVDInputStream>(const std::string& clip)> open;
  //! The bytes of its CLIPINF/nnnnn.clpi
  std::function<std::vector<uint8_t>(const std::string& clip)> index;
  //! Where a commentary with a clock of its own is, from its beginning; nothing: it does not play
  std::function<void(std::optional<double>)> tell;
};
} // namespace KODI::DISCPIP

/*!
 * \brief Hades: reads the streams of a disc's commentary that are in a file of their own (a
 *        sub-path of type 5 or 6), beside the film.
 *
 * On a thread of its own, some seconds ahead of what is asked for and in one go, so that the disc
 * is not made to go back and forth between the two files at each packet. The film does not wait
 * for it: what is not read yet is not there yet.
 *
 * Its times are those of the segments (KODI::BLURAYPIP::Segment::at), as DVD_TIME_BASE: of the
 * playlist, or of the commentary's own clock.
 */
class CDiscPipFile : private CThread
{
public:
  struct Stream
  {
    StreamType type{StreamType::NONE};
    uint16_t pid{0};
    uint8_t coding{0}; //!< as the playlist has them
    uint8_t format{0};

    bool operator==(const Stream&) const = default;
  };

  struct Part
  {
    std::unique_ptr<DemuxPacket, KODI::DISCPIP::FreePacket> data;
    std::shared_ptr<const CDVDStreamInfo> hints;
    int pid{0};
    double time{0.0}; //!< when it is to be decoded
    // the segment that it is of
    double from{0.0};
    double to{0.0};
    double clip{0.0}; //!< the time on the clock of its clip at `from`
  };

  /*!
   * \param segments one at least, in the order of their times
   * \param repeat after the last one comes the first one again (on a clock of its own)
   */
  CDiscPipFile(KODI::DISCPIP::Disc disc,
               std::vector<KODI::BLURAYPIP::Segment> segments,
               bool repeat,
               std::vector<Stream> streams);
  ~CDiscPipFile() override;

  //! From this time on; what was read before is void. A picture may need others before it: those
  //! are given too
  void Begin(double from);
  //! The next part, if it is one up to a time. It reads ahead of the last time asked for
  bool Take(double until, Part& part);
  //! Whether enough is read to begin to show it, or there is no more
  bool Ready() const;
  //! Whether all of it was read and taken
  bool Over() const;
  //! Once: no clip of it could be read
  bool TakeFailed() { return m_failed.exchange(false); }

private:
  struct FreeParser
  {
    void operator()(AVCodecParserContext* parser) const;
  };
  //! A stream that is read
  struct Reader
  {
    Stream stream;
    std::unique_ptr<AVCodecParserContext, FreeParser> parser; //!< none for subtitles
    KODI::DISCPIP::Decoder context; //!< of the parser
    std::shared_ptr<const CDVDStreamInfo> hints;
    std::optional<double> next; //!< of sound: when the last packet ends
    bool past{false}; //!< the segment has no more of it
  };
  //! The segment that is read, its times on the clock of the parts
  struct Current
  {
    const KODI::BLURAYPIP::Segment* segment;
    double at;
    double wanted; //!< sound before this is not
  };

  void Process() override;
  bool Goes() const { return !m_bStop && m_begins == m_begun; }
  void ReadFrom(double from);
  bool Open(const std::string& clip);
  bool ReadSegment(const Current& current, uint32_t from);
  bool WaitForRoom();
  void Parse(Reader& reader, const Current& current, KODI::BLURAYPIP::CUnits::Unit* unit);
  void Give(Reader& reader,
            const Current& current,
            const uint8_t* data,
            size_t size,
            std::optional<double> pts,
            std::optional<double> dts);
  static void Prepare(Reader& reader);

  const KODI::DISCPIP::Disc m_disc;
  const std::vector<KODI::BLURAYPIP::Segment> m_segments;
  const bool m_repeat;

  mutable CCriticalSection m_section;
  std::deque<Part> m_parts;
  size_t m_bytes{0};
  double m_from{0.0};
  double m_wanted{0.0}; //!< the last time asked for
  double m_read{0.0}; //!< until where it is read
  bool m_over{false};
  std::atomic<unsigned int> m_begins{0};
  std::atomic<bool> m_failed{false};
  CEvent m_wake;

  // of its thread
  std::vector<Reader> m_readers;
  unsigned int m_begun{0};
  bool m_filling{true};
  uint64_t m_given{0};
  std::string m_clip;
  std::shared_ptr<CDVDInputStream> m_input;
  KODI::BLURAYPIP::CIndex m_index;
};
