/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

/*!
 * Hades: how many channels of linear PCM a display takes, by its audio data (the ELD that the
 * graphics driver builds from the EDID), and the channel setting of the engine limited to that.
 *
 * A display says in its EDID which audio it takes, as short audio descriptors (CTA-861): for each
 * format the most channels it takes. Kodi read only which formats there are, and took the channels
 * from the speaker allocation, or, where a display has none (the driver of the HDA HDMI codec then
 * assumes every speaker, "to not prohibit multi-channel audio playback"), from what ALSA offers,
 * which is up to the most channels of any descriptor, compressed ones included. So a TV that takes
 * linear PCM in 2 channels and Dolby Digital Plus in 8 got 8 channels of PCM whenever Kodi decoded
 * a multichannel track (DTS where the chain has no DTS, TrueHD without passthrough). Seen with an
 * LG C5 and its sound bar on eARC, with an EDID of 2 channels of PCM (2026-10-15): a DTS-HD Master
 * Audio track decoded to PCM played nothing. With an EDID of 8 channels, which the same TV gave on
 * other days, the same track decoded to 7.1 PCM played.
 */
namespace AE::PCM
{
//! CTA-861 audio format code of linear PCM in a short audio descriptor
constexpr unsigned int FORMAT_LPCM = 1;
//! CTA-861 audio format codes of Dolby Digital (AC-3) and Dolby Digital Plus (E-AC-3)
constexpr unsigned int FORMAT_AC3 = 2;
constexpr unsigned int FORMAT_EAC3 = 10;

/*!
 * \brief The most channels of linear PCM that short audio descriptors (3 bytes each) declare
 * \return the most channels of the LPCM descriptors; 2 when there are descriptors and none is of
 *         LPCM (basic audio, 2 channels of LPCM, is what every display with audio takes); 0 when
 *         there are none (not known)
 */
constexpr unsigned int MaxChannelsOfSads(const uint8_t* sads, size_t count)
{
  if (!sads || count == 0)
    return 0;

  unsigned int most = 0;
  for (size_t i = 0; i < count; ++i)
  {
    const uint8_t first = sads[3 * i];
    if (((first >> 3) & 0xF) == FORMAT_LPCM && (first & 0x7) + 1u > most)
      most = (first & 0x7) + 1u;
  }
  return most > 0 ? most : 2;
}

/*!
 * \brief The most channels that the short audio descriptors of one format declare
 * \return 0 when none is of that format
 */
constexpr unsigned int MaxChannelsOfFormat(const uint8_t* sads, size_t count, unsigned int format)
{
  if (!sads)
    return 0;

  unsigned int most = 0;
  for (size_t i = 0; i < count; ++i)
  {
    const uint8_t first = sads[3 * i];
    if (((first >> 3) & 0xF) == format && (first & 0x7) + 1u > most)
      most = (first & 0x7) + 1u;
  }
  return most;
}

/*!
 * \brief The most bits per sample of linear PCM that short audio descriptors declare, as the HDA
 * HDMI codec of Linux takes them (snd_hdmi_eld_update_pcm_info(), sound/hda/codecs/hdmi/eld.c):
 * 16, which every display with audio takes, raised to 20 or 24 by an LPCM descriptor that declares
 * them (its third byte: bit 0 16 bits, bit 1 20, bit 2 24)
 * \return 16, 20 or 24; 0 when there are no descriptors (not known)
 */
constexpr unsigned int MaxBitsOfSads(const uint8_t* sads, size_t count)
{
  if (!sads || count == 0)
    return 0;

  unsigned int most = 16;
  for (size_t i = 0; i < count; ++i)
  {
    if (((sads[3 * i] >> 3) & 0xF) != FORMAT_LPCM)
      continue;
    const uint8_t sizes = sads[3 * i + 2];
    if ((sizes & 0x4) && most < 24)
      most = 24;
    else if ((sizes & 0x2) && most < 20)
      most = 20;
  }
  return most;
}

//! The sample rates of a short audio descriptor, by the bits of its second byte (CTA-861: bit 0
//! 32 kHz, bit 1 44.1, bit 2 48, bit 3 88.2, bit 4 96, bit 5 176.4, bit 6 192)
constexpr unsigned int SAD_RATES[] = {32000, 44100, 48000, 88200, 96000, 176400, 192000};
//! The rates of basic audio, which every display with audio takes in LPCM (CTA-861): 32, 44.1 and
//! 48 kHz
constexpr unsigned int BASIC_AUDIO_RATES = 0x07;

/*!
 * \brief The sample rates of linear PCM that short audio descriptors declare, as the HDA HDMI codec
 * of Linux takes them for LPCM (snd_hdmi_eld_update_pcm_info(), sound/hda/codecs/hdmi/eld.c): those
 * of basic audio, raised by the LPCM descriptors
 * \return the rates, as the bits of SAD_RATES; 0 when there are no descriptors (not known)
 */
constexpr unsigned int PcmRatesOfSads(const uint8_t* sads, size_t count)
{
  if (!sads || count == 0)
    return 0;

  unsigned int rates = BASIC_AUDIO_RATES;
  for (size_t i = 0; i < count; ++i)
  {
    if (((sads[3 * i] >> 3) & 0xF) == FORMAT_LPCM)
      rates |= sads[3 * i + 1] & 0x7F;
  }
  return rates;
}

/*!
 * \brief The sample rate at which PCM goes out to a display, by the rates of linear PCM that it
 * declares (PcmRatesOfSads())
 *
 * The HDA HDMI codec offers a PCM device the rates of every format that the display declares, not
 * only those of LPCM: a TV that declares LPCM at 48 kHz at most and TrueHD at 96 and 192 kHz is
 * offered 96 and 192 kHz, and a track of 96 kHz went out as PCM at 96 kHz, which that display does
 * not take. The rates of the link of E-AC-3, TrueHD and DTS-HD, 192 kHz (issue #39), are offered
 * the same way. PCM is now asked for at a rate that the display declares for LPCM: its own where it
 * declares it; else the nearest one that it declares (the lower of two as near), as the sink picked
 * among the rates of LPCM before (snd_pcm_hw_params_set_rate_near()).
 * \param rates from PcmRatesOfSads(); 0, not known: the rate as it is
 */
constexpr unsigned int PcmRateForDisplay(unsigned int rate, unsigned int rates)
{
  if (rates == 0 || rate == 0)
    return rate;

  unsigned int nearest = 0;
  unsigned int distance = 0;
  for (size_t i = 0; i < sizeof(SAD_RATES) / sizeof(SAD_RATES[0]); ++i)
  {
    if (!(rates & (1u << i)))
      continue;
    const unsigned int r = SAD_RATES[i];
    if (r == rate)
      return rate;
    const unsigned int d = r > rate ? r - rate : rate - r;
    // (the rates go up: of two as near, the lower is kept)
    if (nearest == 0 || d < distance)
    {
      nearest = r;
      distance = d;
    }
  }
  return nearest > 0 ? nearest : rate;
}

/*!
 * \brief Whether decoded sound goes out as PCM of 16 bits to a display, by the most bits per sample
 * of linear PCM that it declares (MaxBitsOfSads())
 *
 * The HDA HDMI codec offers a 32-bit format (S32_LE) wherever an LPCM descriptor declares 20 or 24
 * bits, and sends the display as many bits of it as the descriptors declare at most: 20 for a
 * display that declares 16 and 20 (snd_hdac_stream_format_bits()). Kodi took the widest format
 * that the output offers. A Philips TV that declares PCM of 16 and 20 bits stayed silent with it,
 * and the controller of the PC logged "stream 7 dma error: 0x28" (FIFO errors) while it played;
 * 16 bits played (issue #23, 2026-11-13: speaker-test with S16_LE sounded, with S32_LE not). A
 * display that declares 24 bits is as before, and so is one whose audio data are not known.
 * \return true for a display that declares 16 or 20 bits at most
 */
constexpr bool PcmIn16Bits(unsigned int displayBits)
{
  return displayBits > 0 && displayBits < 24;
}

/*!
 * \brief Whether an output offers a sample format of PCM to a display (CAESinkALSA::EnumerateDevice())
 * \param formatBits the bits of the format (CAEUtil::DataFormatToBits())
 * \param displayBits the most bits per sample that the display declares (MaxBitsOfSads()); 0, not
 *        known
 */
constexpr bool FormatFitsDisplay(unsigned int formatBits, unsigned int displayBits)
{
  return !PcmIn16Bits(displayBits) || formatBits <= 16;
}

/*!
 * \brief Where the short audio descriptors of an ELD are (version 2, CEA-861-D, as the HDA HDMI
 * codec reads it)
 * \param count set to how many there are
 * \return nullptr when the ELD is not of that version, or its descriptors do not fit in it
 */
constexpr const uint8_t* SadsOfEld(const uint8_t* eld, size_t length, size_t& count)
{
  count = 0;
  // (the fixed part: 20 bytes, then the monitor name, then the descriptors)
  if (!eld || length < 20)
    return nullptr;
  const unsigned int version = (eld[0] & 0xF8) >> 3;
  if (version != 2 && version != 31)
    return nullptr;
  const size_t nameLength = eld[4] & 0x1F;
  const size_t sads = (eld[5] & 0xF0) >> 4;
  if (nameLength > 16 || 20 + nameLength + 3 * sads > length)
    return nullptr;
  count = sads;
  return eld + 20 + nameLength;
}

/*!
 * \brief The most channels of linear PCM, from an ELD
 * \return 0 when the ELD is not of that version, or its descriptors do not fit in it
 */
constexpr unsigned int MaxChannelsOfEld(const uint8_t* eld, size_t length)
{
  size_t count = 0;
  const uint8_t* sads = SadsOfEld(eld, length, count);
  return sads ? MaxChannelsOfSads(sads, count) : 0;
}

//! The number of channels of a channel setting (audiooutput.channels: an AEStdChLayout, 0 is 1.0,
//! 1 is 2.0 ... 10 is 7.1); 0 for a value that is none of them
constexpr unsigned int ChannelsOfLayout(int layout)
{
  constexpr unsigned int channels[] = {1, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8};
  return layout >= 0 && layout < static_cast<int>(sizeof(channels) / sizeof(channels[0]))
             ? channels[layout]
             : 0;
}

/*!
 * \brief A channel setting limited to the channels a display takes
 * \param maxChannels from MaxChannelsOfEld(); 0, not known: the setting as it is
 * \return the setting where its channels fit; else the nearest standard layout below it whose
 *         channels fit (7.1 for 8 channels and more, 5.1 for 6, 2.0 for 2), at least 1.0
 */
constexpr int LimitLayout(int layout, unsigned int maxChannels)
{
  if (maxChannels == 0 || ChannelsOfLayout(layout) == 0 || ChannelsOfLayout(layout) <= maxChannels)
    return layout;

  for (int lower = layout - 1; lower > 0; --lower)
  {
    if (ChannelsOfLayout(lower) <= maxChannels)
      return lower;
  }
  return 0;
}

//! Rates available to the mixer for one channel count, in the bit order of SAD_RATES.
struct PcmOutput
{
  unsigned int rates{0};
  bool in16Bits{false};
  bool fromProfile{false};

  //! A global rate mask alone cannot tell which layouts and depths qualify.
  constexpr unsigned int DividedRate() const
  {
    if (!fromProfile)
      return 0;
    static_assert(SAD_RATES[5] == 176400 && SAD_RATES[3] == 88200);
    if (rates & (1u << 5))
      return 176400;
    if (rates & (1u << 3))
      return 88200;
    return 0;
  }
};

//! Each bit must come from a single LPCM descriptor that covers the channel count
//! and the sample size together. A stereo descriptor can never extend a 5.1 one.
struct PcmProfiles
{
  uint8_t wide[8]{};
  uint8_t narrow[8]{};

  constexpr bool operator==(const PcmProfiles&) const = default;

  constexpr PcmOutput ForChannels(unsigned int channels, PcmOutput fallback) const
  {
    if (channels >= 1 && channels <= 8)
    {
      const auto index = channels - 1;
      // Preserve the precision of the mix where the display takes it. For a
      // layout offered in 16 bits only, ask ALSA for that format explicitly.
      if (!fallback.in16Bits && wide[index])
        return {wide[index], false, true};
      if (narrow[index])
        return {narrow[index], true, true};
    }
    // Missing audio data, a disabled limit or an explicit channel override.
    return fallback;
  }
};

constexpr PcmProfiles PcmProfilesOfEld(const uint8_t* eld,
                                      size_t length,
                                      std::span<const unsigned int> deviceRates)
{
  size_t count = 0;
  const uint8_t* sads = SadsOfEld(eld, length, count);
  if (!sads || !count)
    return {};
  // The control can include zero padding after the baseline block.
  const size_t end = static_cast<size_t>(sads - eld) + 3 * count;
  if (4u + 4u * eld[2] < end)
    return {};

  unsigned int offered = 0;
  for (const auto rate : deviceRates)
    for (size_t i = 0; i < std::size(SAD_RATES); ++i)
      if (rate == SAD_RATES[i])
        offered |= 1u << i;
  if (deviceRates.empty())
    offered = 0x7f;

  PcmProfiles profiles;
  bool hasPcm = false;
  for (size_t i = 0; i < count; ++i)
  {
    const auto* sad = sads + 3 * i;
    if ((sad[0] >> 3) != FORMAT_LPCM)
      continue;
    const unsigned int channels = (sad[0] & 7u) + 1;
    const unsigned int rates = sad[1] & offered;
    if (!rates || !(sad[2] & 5))
      continue;
    hasPcm = true;
    for (unsigned int ch = 0; ch < channels; ++ch)
    {
      if (sad[2] & 4)
        profiles.wide[ch] |= rates;
      if (sad[2] & 1)
        profiles.narrow[ch] |= rates;
    }
  }
  if (!hasPcm)
    return {};
  // Basic audio guarantees 16-bit stereo only. The other layouts have to be
  // listed by a descriptor, even at 48 kHz.
  for (unsigned int ch = 0; ch < 2; ++ch)
  {
    profiles.narrow[ch] |= BASIC_AUDIO_RATES & offered;
    // A display that lists 24-bit stereo at 48 kHz alone still takes 44.1 kHz, and the
    // codec offers it. Music on CD keeps its rate there instead of being resampled.
    if (profiles.wide[ch])
      profiles.wide[ch] |= BASIC_AUDIO_RATES & offered;
  }
  return profiles;
}

//! What the engine takes from the audio data of the display of an output
struct DisplayAudio
{
  //! the most channels of linear PCM (MaxChannelsOfEld()); 0, not known
  unsigned int pcm{0};
  //! the most channels of Dolby Digital, and of Dolby Digital Plus (MaxChannelsOfFormat()); 0, not
  //! declared
  unsigned int ac3{0};
  unsigned int eac3{0};
  //! the most bits per sample of linear PCM (MaxBitsOfSads()); 0, not known
  unsigned int pcmBits{0};
  //! the sample rates of linear PCM (PcmRatesOfSads()); 0, not known
  unsigned int pcmRates{0};
  //! The sink intersects the ELD with its own rates when it supplies these profiles.
  PcmProfiles pcmProfiles{};

  constexpr bool operator==(const DisplayAudio&) const = default;
};

//! What a display takes, from its ELD (all 0 for an ELD that is not of version 2)
constexpr DisplayAudio DisplayAudioOfEld(const uint8_t* eld, size_t length)
{
  size_t count = 0;
  const uint8_t* sads = SadsOfEld(eld, length, count);
  if (!sads)
    return {};
  DisplayAudio audio;
  audio.pcm = MaxChannelsOfSads(sads, count);
  audio.ac3 = MaxChannelsOfFormat(sads, count, FORMAT_AC3);
  audio.eac3 = MaxChannelsOfFormat(sads, count, FORMAT_EAC3);
  audio.pcmBits = MaxBitsOfSads(sads, count);
  audio.pcmRates = PcmRatesOfSads(sads, count);
  return audio;
}

/*!
 * \brief The audio data that the engine takes for an output, at one listing of the outputs
 *
 * A change of display mode takes the audio of an HDMI output away and brings it back: amdgpu
 * tells the HDA HDMI codec that the audio of the output is gone, and that it is back, in a commit
 * that sets a mode (amdgpu_dm_commit_audio()), and in between the codec has no valid ELD. A
 * listing of the outputs that falls there finds no audio data, and the channels of PCM were then
 * not limited: a TV that takes PCM in 2 channels was sent 5.1 for the rest of a film (2026-10-21,
 * a DTS track decoded to 5.1 PCM, an LG C5 on the HDMI output of the integrated graphics). While
 * the display of an output is away, its audio data are the last ones read from a display of that
 * output in this run.
 *
 * \param read what this listing read of the output
 * \param displayThere the driver says that a display is there, with audio data (a valid ELD)
 * \param kept what is kept of this output; updated to read where the display is there
 * \return read where the display is there; else what is kept (nothing when no display of this
 *         output had audio data in this run, as before)
 */
inline DisplayAudio KeepWhileAway(const DisplayAudio& read, bool displayThere, DisplayAudio& kept)
{
  if (displayThere)
    kept = read;
  return kept;
}

/*!
 * \brief Whether Kodi's own "Enable Dolby Digital transcoding" (audiooutput.ac3transcode) acts
 *
 * Kodi shows it, and acts on it, where "Number of channels" is 2.0 (or less, or the output is
 * S/PDIF, which the engine takes as 2.0). Set there once, it stays on, hidden, when the setting is
 * raised to 7.1, where Kodi never transcoded. With the channels limited to the display, the
 * engine's layout became 2.0 again and that hidden setting acted, whatever "Surround as Dolby when
 * the display takes only stereo PCM" said. It now counts only where the user's own setting is 2.0.
 * \param setting "Number of channels" before it is limited to the display (2.0 for S/PDIF)
 */
constexpr bool KodiTranscodeCounts(int setting, bool ac3transcode)
{
  return ac3transcode && ChannelsOfLayout(setting) > 0 && ChannelsOfLayout(setting) <= 2;
}

//! What decoded multichannel sound goes out as, for a display that takes stereo PCM only
enum class DolbyEncode
{
  NONE, //!< PCM, mixed down to the channels the display takes, as Kodi does with "Number of channels" at 2.0
  AC3, //!< encoded to Dolby Digital 5.1 and passed through
  EAC3, //!< encoded to Dolby Digital Plus 5.1 and passed through
};

//! Why (for the log)
enum class DolbyWhy
{
  NOT_THE_CASE, //!< "Number of channels" is 2.0 or less, or the display takes more than 2 channels of PCM
  ENCODED,
  SETTING_OFF, //!< "Surround as Dolby when the display takes only stereo PCM" is off
  NO_PASSTHROUGH, //!< passthrough, or Dolby Digital passthrough, is off
  NO_DOLBY, //!< the display declares no Dolby Digital (Plus) in more than 2 channels
  NO_ENCODER, //!< no encoder of what the display takes opens
  NO_OUTPUT, //!< the passthrough output takes neither at the rate it needs (CActiveAESink::SupportsFormat())
};

struct DolbyChoice
{
  DolbyEncode encode{DolbyEncode::NONE};
  DolbyWhy why{DolbyWhy::NOT_THE_CASE};
};

//! What the choice is made of (CActiveAE::LoadSettings())
struct StereoDisplayCase
{
  bool enabled{true}; //!< the setting audiooutput.hadessurroundtodolby
  int setting{0}; //!< "Number of channels" (an AEStdChLayout)
  int limited{0}; //!< the same, limited to the display (LimitLayout())
  bool passthrough{false};
  bool ac3Passthrough{false};
  bool eac3Passthrough{false};
  DisplayAudio display; //!< of the passthrough output
  //! the passthrough output takes Dolby Digital Plus, and Dolby Digital, as they go out (2.0 at
  //! 48 kHz, packed: E-AC-3 at 192 kHz), as CActiveAESink::SupportsFormat() says; Kodi's own
  //! transcode asks the same of E-AC-3
  bool eac3OutputTakes{true};
  bool ac3OutputTakes{true};
};

/*!
 * \brief Decoded multichannel sound for a display of stereo PCM that takes Dolby in more channels
 *
 * A TV that declares PCM in 2 channels and Dolby Digital (Plus) in 6 or 8, as an LG C5 does when it
 * declares its own audio, while its sound bar on eARC takes what it passes on (2026-10-21: TrueHD
 * Atmos passed through played on the bar, and a DTS track, which the TV does not take, was decoded
 * and mixed down to stereo). Where "Number of channels" asks for more than 2 and the display takes
 * 2 channels of PCM, a multichannel track that Kodi decodes is encoded to Dolby Digital Plus 5.1
 * (where the display declares it in more than 2 channels and its passthrough is on), else to Dolby
 * Digital 5.1 (where the display declares it in more than 2 channels), and passed through, as
 * "Enable Dolby Digital transcoding" does for "Number of channels" at 2.0. Each only where the
 * passthrough output takes it: E-AC-3 is packed at 192 kHz, which an HDMI output limited to the
 * rates of a display that declares less does not open. Fail closed: nothing declared, passthrough
 * or Dolby Digital passthrough off, an output that takes neither, or no encoder that opens, and it is
 * mixed down to stereo PCM as before. A display that takes the channels of the setting in PCM gets
 * PCM.
 *
 * \param eac3Opens, ac3Opens whether the encoder of each opens (CActiveAE::EncoderOpens())
 */
constexpr DolbyChoice DolbyForStereoDisplay(const StereoDisplayCase& c, bool eac3Opens, bool ac3Opens)
{
  const unsigned int limited = ChannelsOfLayout(c.limited);
  if (ChannelsOfLayout(c.setting) <= 2 || limited == 0 || limited > 2)
    return {DolbyEncode::NONE, DolbyWhy::NOT_THE_CASE};
  if (!c.enabled)
    return {DolbyEncode::NONE, DolbyWhy::SETTING_OFF};
  if (!c.passthrough || !c.ac3Passthrough)
    return {DolbyEncode::NONE, DolbyWhy::NO_PASSTHROUGH};

  const bool eac3Declared = c.eac3Passthrough && c.display.eac3 > 2;
  const bool ac3Declared = c.display.ac3 > 2;
  if (!eac3Declared && !ac3Declared)
    return {DolbyEncode::NONE, DolbyWhy::NO_DOLBY};
  const bool eac3 = eac3Declared && c.eac3OutputTakes;
  const bool ac3 = ac3Declared && c.ac3OutputTakes;
  if (!eac3 && !ac3)
    return {DolbyEncode::NONE, DolbyWhy::NO_OUTPUT};
  if (eac3 && eac3Opens)
    return {DolbyEncode::EAC3, DolbyWhy::ENCODED};
  if (ac3 && ac3Opens)
    return {DolbyEncode::AC3, DolbyWhy::ENCODED};
  return {DolbyEncode::NONE, DolbyWhy::NO_ENCODER};
}
} // namespace AE::PCM
