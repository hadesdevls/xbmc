/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <mutex>
#include <string>

/*!
 * Hades: "Multichannel PCM whatever the display declares" (audiooutput.hadesbeyondeld, issue #41).
 *
 * A display, or an adaptor in front of a receiver, may declare fewer channels of PCM than the
 * chain takes (#41: an EDID that a converter cut to LPCM 2.0 in front of a 5.1 receiver). There are
 * two limits: Kodi's own (CActiveAE::LimitChannelsToDisplay()) and the kernel's, which opens an
 * HDMI PCM device for no more channels than the ELD declares. The HDA HDMI codec of LibreELEC Hades
 * has a control for that, per PCM device (linux-9871): "Playback Channels Beyond ELD", 0 (as the ELD
 * says) or 3 to 8, read when the device is opened. The engine asks for it for the output that the
 * user chose (CActiveAE::ChannelsBeyondDisplay()), and the ALSA sink writes it just before it opens
 * that output and sets it back to 0 once it is open: the control is 0 whenever Kodi is not opening
 * the output, and nothing else that opens it is given more channels.
 */
namespace AE::PCM
{
//! The name of the control of the HDA HDMI codec (interface PCM, the number of the PCM device)
constexpr const char* BEYOND_ELD_CONTROL = "Playback Channels Beyond ELD";

//! The value of the control for the channels that the engine asks for: 3 to 8, else 0 (the kernel
//! takes nothing else; 1 and 2 are what every display takes)
constexpr unsigned int BeyondEldValue(unsigned int asked)
{
  return asked >= 3 && asked <= 8 ? asked : 0;
}

//! What the sink does around an open of an output with the control
struct BeyondEldSteps
{
  //! write this value and open the output again (the kernel read the one it held at the first
  //! open)
  bool writeBefore{false};
  unsigned int before{0};
  //! once open, write 0 back
  bool writeAfter{false};

  constexpr bool operator==(const BeyondEldSteps&) const = default;
};

/*!
 * \brief The steps for an open of an output
 * \param controlThere the device has the control (an HDMI PCM device of LibreELEC Hades' kernel)
 * \param held what the control held at the first open
 * \param asked the channels that the engine asks for this output (CChannelsBeyondEld)
 */
constexpr BeyondEldSteps StepsForOpen(bool controlThere, unsigned int held, unsigned int asked)
{
  if (!controlThere)
    return {};
  const unsigned int want = BeyondEldValue(asked);
  BeyondEldSteps steps;
  steps.writeBefore = held != want;
  steps.before = want;
  steps.writeAfter = want != 0;
  return steps;
}

//! The channels beyond its display that the engine asks for the PCM of each output, by the name the
//! sink opens it with; read by the sink when it opens an output (another thread)
class CChannelsBeyondEld
{
public:
  static void Set(const std::string& device, unsigned int channels)
  {
    std::unique_lock lock(Lock());
    if (channels == 0)
      Asked().erase(device);
    else
      Asked()[device] = channels;
  }
  //! 0 when none is asked
  static unsigned int Get(const std::string& device)
  {
    std::unique_lock lock(Lock());
    const auto it = Asked().find(device);
    return it != Asked().end() ? it->second : 0;
  }
  static void Clear()
  {
    std::unique_lock lock(Lock());
    Asked().clear();
  }

private:
  static std::mutex& Lock()
  {
    static std::mutex lock;
    return lock;
  }
  static std::map<std::string, unsigned int>& Asked()
  {
    static std::map<std::string, unsigned int> asked;
    return asked;
  }
};
} // namespace AE::PCM
