/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/DisplayIdentity.h"
#include "utils/SoundOutputs.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace KODI::UTILS
{
/*!
 * \brief Hades: the latencies that a display declares in its EDID, in ms; -1 where it declares none
 *
 * The HDMI Vendor-Specific Data Block (IEEE OUI 00-0C-03) of a CTA-861 extension may carry them
 * (HDMI 1.4b, 8.3.2): byte 8 of the block says whether they are there (bit 7,
 * Latency_Fields_Present; bit 6, I_Latency_Fields_Present, which counts only with bit 7), bytes 9
 * and 10 are the video and the audio latency of progressive modes, 11 and 12 those of interlaced
 * ones. A value is the latency in ms divided by 2, plus 1 (1 to 251: 0 to 500 ms); 0 says that the
 * latency is not known, 255 that the display takes no video (or no audio), and 252 to 254 are not
 * defined. Where the interlaced latencies are not there, those of progressive modes hold for
 * interlaced ones too.
 */
struct DeclaredLatency
{
  int videoMs{-1};
  int audioMs{-1};
  int interlacedVideoMs{-1};
  int interlacedAudioMs{-1};

  bool operator==(const DeclaredLatency&) const = default;

  //! The video latency for a mode: the interlaced one where it is declared, else the progressive
  int VideoMs(bool interlaced) const
  {
    return interlaced && interlacedVideoMs >= 0 ? interlacedVideoMs : videoMs;
  }
};

namespace LIP_SYNC
{
//! A latency field of the HDMI VSDB in ms; -1 where it says nothing (0, and 252 to 255)
inline int LatencyMs(uint8_t value)
{
  if (value == 0 || value > 251)
    return -1;
  return (value - 1) * 2;
}

inline bool ValidBlock(const std::vector<uint8_t>& edid, std::size_t at)
{
  unsigned int sum = 0;
  for (std::size_t i = 0; i < 128; ++i)
    sum += edid[at + i];
  return sum % 256 == 0;
}

inline char Lower(char c)
{
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool SameNameCaseAside(const std::string& a, const std::string& b)
{
  return !a.empty() && a.size() == b.size() &&
         std::equal(a.begin(), a.end(), b.begin(),
                    [](char x, char y) { return Lower(x) == Lower(y); });
}

//! A device of a sound server (PulseAudio, PipeWire) that is a Bluetooth output: "bluez_sink.*",
//! "bluez_output.*", as the bluetooth modules of both name their sinks
inline bool BluetoothOutput(const std::string& device)
{
  std::string lower;
  for (const char c : device)
    lower += Lower(c);
  return lower.find("bluez_") != std::string::npos;
}
} // namespace LIP_SYNC

/*!
 * \brief The latencies that the display of an EDID declares (DeclaredLatency): from the first HDMI
 *        VSDB of its CTA-861 extensions
 *
 * Nothing is read from an EDID whose base block is not valid (its header or its checksum), nor from
 * an extension whose checksum is not valid, nor from a data block that runs past the data block
 * collection of its extension (CTA-861 revision 3 or later: from byte 4 to the byte that byte 2
 * names), nor beyond the length of the block itself.
 */
inline DeclaredLatency DeclaredLatencyOfEdid(const std::vector<uint8_t>& edid)
{
  constexpr std::size_t BLOCK = 128;
  constexpr uint8_t HEADER[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  DeclaredLatency latency;
  if (edid.size() < BLOCK || !std::equal(std::begin(HEADER), std::end(HEADER), edid.begin()) ||
      !LIP_SYNC::ValidBlock(edid, 0))
    return latency;

  const std::size_t extensions = edid[126];
  for (std::size_t e = 1; e <= extensions && (e + 1) * BLOCK <= edid.size(); ++e)
  {
    const std::size_t at = e * BLOCK;
    if (edid[at] != 0x02 || edid[at + 1] < 3 || !LIP_SYNC::ValidBlock(edid, at))
      continue;
    const std::size_t end = std::min<std::size_t>(edid[at + 2], BLOCK - 1);
    for (std::size_t db = 4; db < end;)
    {
      const uint8_t* block = &edid[at + db];
      const unsigned int tag = block[0] >> 5;
      const std::size_t length = block[0] & 0x1F;
      if (db + 1 + length > end)
        break;
      if (tag == 3 && length >= 3 && block[1] == 0x03 && block[2] == 0x0C && block[3] == 0x00)
      {
        const bool fields = length >= 8 && (block[8] & 0x80) != 0;
        if (fields && length >= 10)
        {
          latency.videoMs = LIP_SYNC::LatencyMs(block[9]);
          latency.audioMs = LIP_SYNC::LatencyMs(block[10]);
        }
        if (fields && (block[8] & 0x40) != 0 && length >= 12)
        {
          latency.interlacedVideoMs = LIP_SYNC::LatencyMs(block[11]);
          latency.interlacedAudioMs = LIP_SYNC::LatencyMs(block[12]);
        }
        return latency;
      }
      db += 1 + length;
    }
  }
  return latency;
}

/*!
 * \brief Hades: the latencies that the display Kodi shows its picture on declares, as the windowing
 *        system last read them from its EDID (CWinSystemGbm, with KODI::UTILS::CDrivenDisplay),
 *        for the render manager (CRenderManager::UpdateLatencyTweak())
 */
class CDrivenDisplayLatency
{
public:
  static void Set(const DeclaredLatency& latency)
  {
    std::unique_lock lock(Lock());
    State& state = Value();
    if (state.generation.load() != 0 && state.latency == latency)
      return;
    state.latency = latency;
    state.generation.fetch_add(1);
  }

  static DeclaredLatency Get()
  {
    std::unique_lock lock(Lock());
    return Value().latency;
  }

  //! 0 while the windowing system has said nothing; it goes up each time what it says changes
  static uint64_t Generation() { return Value().generation.load(); }

private:
  struct State
  {
    std::atomic<uint64_t> generation{0};
    DeclaredLatency latency;
  };
  static std::mutex& Lock()
  {
    static std::mutex lock;
    return lock;
  }
  static State& Value()
  {
    static State value;
    return value;
  }
};

/*!
 * \brief Hades: why the sound is delayed by the video latency of the display, or why not
 *        (ChooseLipSync())
 */
enum class LipSyncWhy
{
  APPLIES, //!< the sound plays elsewhere: it is delayed by the display's video latency
  OFF, //!< the setting is off
  MANUAL, //!< a display latency of advancedsettings.xml is set for this mode: it is used instead
  NOT_DECLARED, //!< the display declares no video latency for the mode (or no display is known)
  NO_SOUND, //!< no audio output is open
  SOUND_ON_DISPLAY, //!< the display plays the sound itself
  SOUND_NOT_KNOWN, //!< where the sound goes is not known
};

struct LipSyncChoice
{
  int ms{0}; //!< added to the display latency of the render manager
  LipSyncWhy why{LipSyncWhy::OFF};
  std::string detail; //!< in words, for the log
};

/*!
 * \brief Hades: "Lip sync with the sound on another output" (audiooutput.hadeslipsync, System >
 *        Audio, expert level, off by default): how much the render manager adds to its display
 *        latency, in ms, so that the sound comes out with a picture that the display shows that much
 *        late
 * \param on the setting
 * \param manualMs the display latency of advancedsettings.xml for this mode
 *        (CAdvancedSettings::GetLatencyTweak())
 * \param interlaced the mode is interlaced (D3DPRESENTFLAG_INTERLACED)
 * \param declared what the display of the picture declares (CDrivenDisplayLatency)
 * \param driven who that display is (CDrivenDisplay)
 * \param outputs the audio outputs in use (CSoundOutputsInUse): the one that is open plays the sound
 *
 * A display that plays the sound itself syncs it with its picture; a sound that plays elsewhere
 * (an analogue, S/PDIF or USB sound card, a Bluetooth output, or the HDMI or DisplayPort output of
 * another display such as an AV receiver) comes out as soon as Kodi plays it, and the picture as
 * late as the display's processing makes it. Kodi delays the sound by the video latency that the
 * display declares for the mode (interlaced or progressive), with the display latency of the render
 * manager, as advancedsettings.xml does (frames chosen that much earlier against the sound).
 *
 * Nothing is added:
 * - where a display latency of advancedsettings.xml is set for the mode: it says the same thing (how
 *   late this display shows the picture), measured by the user, and the two would count it twice;
 * - where the display declares no video latency for the mode;
 * - where the sound may be on the display: an HDMI or DisplayPort output whose display is the same
 *   one or is not known, a USB sound card named as the display names itself (AR glasses), an output
 *   of a sound server other than a Bluetooth one (PulseAudio gives an HDMI output no type of its
 *   own), and an output whose kind the audio engine does not know.
 * The audio offset of each video (Audio offset, in the settings of the video) is added to it as it
 * is to any display latency. The display's audio latency (bytes 10 and 12) is the delay of its own
 * sound, which does not play here; the latency of the device that plays it (a receiver's
 * processing) is not declared to Kodi, and stays the audio offset's.
 */
inline LipSyncChoice ChooseLipSync(bool on,
                                   float manualMs,
                                   bool interlaced,
                                   const DeclaredLatency& declared,
                                   const DisplayIdentity& driven,
                                   const std::vector<SoundOutput>& outputs)
{
  LipSyncChoice choice;
  if (!on)
  {
    choice.why = LipSyncWhy::OFF;
    choice.detail = "off";
    return choice;
  }
  if (manualMs != 0.0f)
  {
    choice.why = LipSyncWhy::MANUAL;
    choice.detail = "a display latency of advancedsettings.xml is set for this mode (" +
                    std::to_string(static_cast<int>(manualMs)) +
                    " ms): it is used in place of the one that the display declares";
    return choice;
  }
  const int video = declared.VideoMs(interlaced);
  const std::string mode = interlaced ? "interlaced" : "progressive";
  if (!driven.Known() || video < 0)
  {
    choice.why = LipSyncWhy::NOT_DECLARED;
    choice.detail = "the display (" + driven.Describe() + ") declares no video latency for " + mode +
                    " modes in its EDID: nothing is added";
    return choice;
  }
  const auto open =
      std::find_if(outputs.begin(), outputs.end(), [](const SoundOutput& o) { return o.open; });
  if (open == outputs.end())
  {
    choice.why = LipSyncWhy::NO_SOUND;
    choice.detail = "no audio output is open: nothing is added";
    return choice;
  }

  const SoundOutput& sound = *open;
  std::string where;
  switch (sound.kind)
  {
    case SoundOutput::Kind::DISPLAY:
      if (!sound.identity.Known())
      {
        choice.why = LipSyncWhy::SOUND_NOT_KNOWN;
        where = "an HDMI or DisplayPort output whose display is not known";
      }
      else if (SameDisplay(sound.identity, driven))
      {
        choice.why = LipSyncWhy::SOUND_ON_DISPLAY;
        where = "the display itself, which syncs it with its picture";
      }
      else
      {
        choice.why = LipSyncWhy::APPLIES;
        where = "another display, " + sound.identity.Describe();
      }
      break;
    case SoundOutput::Kind::OTHER:
      if (sound.device.starts_with("ALSA:"))
      {
        if (sound.usbCard && LIP_SYNC::SameNameCaseAside(sound.cardName, driven.model))
        {
          choice.why = LipSyncWhy::SOUND_ON_DISPLAY;
          where = "the USB sound card of the display itself";
        }
        else
        {
          choice.why = LipSyncWhy::APPLIES;
          where = "no graphics output" + (sound.why.empty() ? "" : " (" + sound.why + ")");
        }
      }
      else if (LIP_SYNC::BluetoothOutput(sound.device))
      {
        choice.why = LipSyncWhy::APPLIES;
        where = "a Bluetooth output";
      }
      else
      {
        choice.why = LipSyncWhy::SOUND_NOT_KNOWN;
        where = "an output of a sound server, which may be the display's";
      }
      break;
    case SoundOutput::Kind::UNKNOWN:
      choice.why = LipSyncWhy::SOUND_NOT_KNOWN;
      where = "an output whose kind is not known" + (sound.why.empty() ? "" : " (" + sound.why + ")");
      break;
  }

  choice.detail = "the sound plays on '" + sound.device + "', " + where + "; the picture on " +
                  driven.Describe() + ", which declares a video latency of " +
                  std::to_string(video) + " ms for " + mode + " modes: ";
  if (choice.why == LipSyncWhy::APPLIES)
  {
    choice.ms = video;
    choice.detail += "the sound is delayed by " + std::to_string(video) + " ms";
  }
  else
    choice.detail += "nothing is added";
  return choice;
}
} // namespace KODI::UTILS
