/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AEResample.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodec.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

/*!
 * \brief Hades: the decoded frames of a track as the interleaved samples of one format
 *
 * The format that a player of music is told of a track stays the same until its end. Every frame
 * is checked and taken by its own format: one of the format of the track goes on as it is, and any
 * other is converted to it.
 */
class CPcmFrameConverter
{
public:
  /*!
   * \param output the format of the track: interleaved
   * \param normalize whether a mix of a frame with more channels is kept within full scale
   * \return false if it is not a format of interleaved samples
   */
  bool Open(const AEAudioFormat& output, bool normalize);

  //! \brief Nothing is converted until it is opened again
  void Close();

  //! \brief What follows does not come after what was converted before (a seek)
  void Reset();

  //! \return whether frames of this format can be converted
  bool Accepts(const AEAudioFormat& input);

  /*!
   * \brief Hades: the levels at which a frame with more channels is mixed: its centre and its
   * surround channels, as gains (KODI::AE::DOWNMIX); -3 dB both until said otherwise
   */
  void SetDownmixLevels(double centre, double surround);

  /*!
   * \param data the samples: of the frame, or of this object until the next call
   * \param size their size in bytes
   * \return false if the frame has none, or not in a format that can be converted
   */
  bool Convert(const DVDAudioFrame& frame, const uint8_t*& data, size_t& size);

private:
  bool OpenResampler(const AEAudioFormat& input);

  bool m_open{false};
  bool m_normalize{true};
  AEAudioFormat m_output;
  unsigned int m_frameSize{0};

  std::unique_ptr<ActiveAE::IAEResample> m_resampler;
  double m_centre{M_SQRT1_2}; //!< Hades: SetDownmixLevels()
  double m_surround{M_SQRT1_2};
  AEAudioFormat m_input; //!< of the resampler, or of the one that did not open
  bool m_refused{false};
  std::vector<uint64_t> m_buffer;
};
