/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDInputStreams/BlurayPip.h"
#include "DiscPipCope.h"
#include "DiscPipSound.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

struct AVFilterContext;
struct AVFilterGraph;
struct AVFrame;
class CDVDClock;
class CDVDOverlayContainer;

namespace KODI::DISCPIP
{
//! Makes whole pictures of fields, and 4:2:0 of 8 bits of whatever is not
class CPictureFilter
{
public:
  ~CPictureFilter() { Close(); }
  bool Active() const { return m_graph != nullptr; }
  //! Whether a picture has to go through it
  static bool Wanted(const AVFrame& picture);
  /*!
   * \param picture given to it (it is empty after that), or nullptr: there are no more
   * \return false: this one is not to be shown
   */
  bool Give(AVFrame* picture);
  //! \return false: it wants more
  bool Take(AVFrame& picture);
  void Close();

private:
  bool Open(const AVFrame& picture);

  AVFilterGraph* m_graph{nullptr};
  AVFilterContext* m_in{nullptr};
  AVFilterContext* m_out{nullptr};
  int m_width{0};
  int m_height{0};
  int m_format{-1};
  bool m_failed{false}; //!< for pictures like the last one: it is not tried, nor said, again
};
} // namespace KODI::DISCPIP

/*!
 * \brief Hades: the window of the picture-in-picture commentary of a disc.
 *
 * Its video is decoded on a thread of its own, half a second before it is due, and given to the
 * overlay container with its time. A picture of the film takes it as it takes a subtitle: by the
 * time of the picture (OverlaySelection.h). What is shown together was made for the same moment,
 * and a pause, a step or a change of tempo of the film is one of the window too: there is no second
 * clock.
 *
 * Nothing here ever makes the film wait. What comes too late or too much is left out, of the window
 * alone.
 */
class CDiscPipWindow : private CThread
{
public:
  enum class Speed
  {
    NORMAL, //!< and a pause, and a tempo
    FORWARD, //!< only what the disc says that goes on in it
    NONE,
  };

  CDiscPipWindow(CDVDClock& clock, CDVDOverlayContainer& overlays);
  ~CDiscPipWindow() override;

  void Choose(const KODI::BLURAYPIP::State& state);
  void Add(KODI::DISCPIP::Packet packet, int filmWidth, int filmHeight);
  //! What was read is not to be shown: a seek, another playlist
  void Flush();
  //! ... but the picture that is on the screen stays there until another one comes
  void Hold(double now);
  //! \return whether what it was given is left out, as it is of the speed before
  bool SetSpeed(Speed speed);
  //! \param filmDropped the pictures that the film has lost so far
  KODI::DISCPIP::CCope::Verdict Look(const KODI::DISCPIP::CCope::Film& film);
  //! Whether it is on the screen now, more or less
  bool Shown() const;

private:
  void Process() override;
  bool Open(const std::shared_ptr<const CDVDStreamInfo>& hints);
  void DecodePacket(const KODI::DISCPIP::Packet* packet);
  void DecodeTail(double lastPts);
  void Take(AVFrame& picture);
  void Show(const AVFrame& picture);
  bool WaitUntilDue(double pts);
  void Restart();

  CDVDClock& m_clock;
  CDVDOverlayContainer& m_overlays;

  mutable CCriticalSection m_section; //!< what the player's thread gives
  KODI::BLURAYPIP::State m_state;
  std::deque<KODI::DISCPIP::Packet> m_packets;
  size_t m_bytes{0};
  int m_filmWidth{0};
  int m_filmHeight{0};
  KODI::DISCPIP::CCope m_cope;
  double m_lastShown{-1.0};
  std::atomic<unsigned int> m_flushes{0};
  std::atomic<Speed> m_speed{Speed::NORMAL};
  CEvent m_wake;

  // of its thread
  KODI::DISCPIP::Decoder m_decoder;
  std::shared_ptr<const CDVDStreamInfo> m_hints;
  std::unique_ptr<AVFrame, KODI::DISCPIP::FreeFrame> m_picture;
  std::unique_ptr<AVFrame, KODI::DISCPIP::FreeFrame> m_whole;
  KODI::DISCPIP::CPictureFilter m_filter;
  // of the last packet, for DecodeTail(): its bytes and its time
  std::vector<uint8_t> m_last;
  double m_lastTime{0.0};
  int m_pid{0};
  double m_pictureTime{41708.0}; //!< how long a picture lasts
  double m_shift{0.0}; //!< the title's time less the player's
  std::optional<KODI::DISCPIP::Packet::Part> m_part; //!< that is decoded, where it has them
  unsigned int m_flushesSeen{0};
  bool m_wantKey{true};
  bool m_inTime{false}; //!< a picture was in time since it began, or began again
  uint64_t m_shown{0};
  uint64_t m_late{0};
};
