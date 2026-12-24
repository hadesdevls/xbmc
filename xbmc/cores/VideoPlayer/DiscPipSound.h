/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDStreamInfo.h"
#include "DiscPipLevels.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwrContext;
struct stDVDAudioFrame;

namespace KODI::DISCPIP
{
struct FreePacket
{
  void operator()(DemuxPacket* packet) const { CDVDDemuxUtils::FreeDemuxPacket(packet); }
};

//! A packet of the commentary, with the times of the player's clock
struct Packet
{
  std::shared_ptr<const DemuxPacket> data;
  std::shared_ptr<const CDVDStreamInfo> hints; //!< the same object while the stream is the same
  int pid{0};
  double titleShift{0.0}; //!< the time of the title less that of the player

  //! Of a commentary that is in a file of its own: the part of it that this is of. What is outside
  //! is there only to decode the rest
  struct Part
  {
    double from; //!< on the player's clock
    double to;
    //! Of one with a clock of its own: the time on the clock of its clip less that of the player
    std::optional<double> clipShift;
  };
  std::optional<Part> part;
};

struct FreeDecoder
{
  void operator()(AVCodecContext* context) const;
};
struct FreeFrame
{
  void operator()(AVFrame* frame) const;
};
using Decoder = std::unique_ptr<AVCodecContext, FreeDecoder>;

//! A decoder of its own for a stream of the commentary, on the thread that calls it
Decoder OpenDecoder(const CDVDStreamInfo& hints);
//! Gives it a copy of a packet (nullptr: there are no more)
bool Decode(AVCodecContext& context, const DemuxPacket* packet);
} // namespace KODI::DISCPIP

/*!
 * \brief Hades: the sound of the picture-in-picture commentary of a disc, added to that of the
 *        film.
 *
 * The thread of the film's sound decodes it and adds it to the film's own samples by their time, so
 * it is one stream for the audio engine, as before. Sound that passes through is not touched:
 * nothing can be added to it (Unheard()).
 *
 * It outlives the commentary a moment: the film comes back to its level little by little.
 */
class CDiscPipSound
{
public:
  //! \param decodeFilm the film's sound is decoded while there is a commentary to hear
  explicit CDiscPipSound(bool decodeFilm) : m_decodeFilm(decodeFilm) {}
  ~CDiscPipSound();

  // ---- of the player's thread

  //! How loud the disc's program wants the film and the commentary, as amplitudes
  void SetGains(float film, float commentary);
  void Add(KODI::DISCPIP::Packet packet);
  //! What was given is not to be heard: a seek
  void Flush();
  //! The commentary is over, or another one comes: what is left of it fades out
  void Leave();
  bool Leaving() const { return m_leaving; }
  //! Once: there was a commentary to hear and the film's sound passes through
  bool TakeUnheard() { return m_unheard.exchange(false); }
  bool Heard() const { return m_heard; }

  // ---- of the thread of the film's sound

  //! Whether the film's sound is to be decoded, until Mix() says that it is over
  bool DecodesFilm() const { return m_decodeFilm; }
  /*!
   * \brief Adds the commentary to decoded sound of the film
   * \param planes where the frame has its samples afterwards, as those of the decoder are not
   *        written to. The caller's: the frame may be played when this is gone
   * \return false: it is over, and the film's sound is as the film has it
   */
  bool Mix(stDVDAudioFrame& frame, std::vector<std::vector<uint8_t>>& planes);

private:
  struct Step
  {
    double pts;
    KODI::DISCPIP::Levels levels;
    bool said{false};
  };

  bool Open(const std::shared_ptr<const CDVDStreamInfo>& hints);
  void DecodeUntil(double until, int rate);
  void Take(const AVFrame& sound, int rate);
  void ReadLevels(const DemuxPacket& packet);
  void Say(const std::vector<AEChannel>& film, const std::vector<KODI::DISCPIP::Gains>& gains);
  void Silence();
  double End(int rate) const;

  const bool m_decodeFilm;
  std::atomic<bool> m_leaving{false};
  std::atomic<bool> m_unheard{false};
  std::atomic<bool> m_heard{false};
  std::atomic<unsigned int> m_flushes{0};
  std::atomic<float> m_filmGain{1.0f};
  std::atomic<float> m_commentaryGain{1.0f};

  CCriticalSection m_section;
  std::deque<KODI::DISCPIP::Packet> m_packets;

  // of the thread of the film's sound
  KODI::DISCPIP::Decoder m_decoder;
  std::unique_ptr<AVFrame, KODI::DISCPIP::FreeFrame> m_sound;
  std::shared_ptr<const CDVDStreamInfo> m_hints;
  SwrContext* m_resample{nullptr};
  int m_fromRate{0};
  int m_fromChannels{0};
  int m_toRate{0};
  unsigned int m_sides{2}; //!< the channels of m_samples
  unsigned int m_flushesSeen{0};
  std::vector<float> m_samples; //!< interleaved, the first one at m_samplesPts
  double m_samplesPts{0.0};
  std::deque<Step> m_steps; //!< from when each level is
  int m_stepsSaid{0};
  KODI::DISCPIP::CMixer m_mixer;
  std::vector<std::vector<double>> m_work;
  std::vector<float> m_added;
  bool m_mixing{false};
  bool m_mixedSaid{false};
  bool m_unmixedSaid{false};
};
