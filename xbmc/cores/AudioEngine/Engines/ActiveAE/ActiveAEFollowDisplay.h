/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace ActiveAE::INTERNAL
{
//! An output of the driver of a configured one, as FollowedDisplayOutput() needs to know it
struct FollowCandidate
{
  //! As CAEDeviceInfo::Display: what the driver says of a display on the output
  enum class Display
  {
    UNKNOWN,
    ABSENT,
    PRESENT,
  };

  std::string name; //!< the driver's name of the output (CAEDeviceInfo::m_deviceName)
  Display display{Display::UNKNOWN};
  bool usable{false}; //!< it can be used for this kind of output (PCM, or passthrough)
  std::string family; //!< OutputFamily() of the output; empty when not known
};

/*!
 * \brief Hades: the outputs of the same kind on the same card as an output, to tell an output that
 * could not be opened when the outputs were listed from one whose card is not there
 * \param name the driver's name of the output
 * \param friendlyName its friendly name (CAEDeviceInfo::GetFriendlyName(): the name of its card)
 * \return for an ALSA name with a card ("hdmi:CARD=NVidia,DEV=0"), its kind and its card
 *         ("hdmi:NVidia"); else the friendly name; empty when there is neither
 *
 * The four HDMI outputs of an NVIDIA card are "hdmi:NVidia" all four; the analog output of the
 * sound chip of a laptop ("@:CARD=PCH,DEV=0") is not of the family of the HDMI output of its
 * integrated graphics ("hdmi:CARD=PCH,DEV=0"), which is gone when the laptop starts with its
 * dedicated graphics only.
 */
inline std::string OutputFamily(const std::string& name, const std::string& friendlyName)
{
  const size_t colon = name.find(':');
  if (colon != std::string::npos)
  {
    size_t at = name.find("CARD=", colon + 1);
    while (at != std::string::npos && name[at - 1] != ':' && name[at - 1] != ',')
      at = name.find("CARD=", at + 1);
    if (at != std::string::npos)
    {
      const size_t start = at + 5;
      const size_t end = name.find(',', start);
      const std::string card =
          name.substr(start, end == std::string::npos ? std::string::npos : end - start);
      if (!card.empty())
        return name.substr(0, colon) + ':' + card;
    }
  }
  return friendlyName;
}

//! Whether an output of a family (OutputFamily()) is among the outputs; never for an empty one
inline bool FamilyListed(const std::vector<FollowCandidate>& outputs, const std::string& family)
{
  if (family.empty())
    return false;
  for (const auto& output : outputs)
  {
    if (output.family == family)
      return true;
  }
  return false;
}

/*!
 * \brief Hades: the output that the engine uses for a configured one (CActiveAESink::FollowDisplay())
 * \param outputs the outputs of the driver of the configured output
 * \param configured the name of the configured output
 * \param configuredIsDisplayOutput the configured output is an HDMI or DisplayPort one by its name;
 *        asked only when it is not among the outputs
 * \param followed the name of the output of that driver that this setting followed before; empty
 *        when none
 * \return the index in outputs of the output to use in place of the configured one; -1: the
 *         configured one
 *
 * An HDMI or DisplayPort output without a display plays to nothing. When the driver says that the
 * configured output has no display, and exactly one output of the driver that can be used for this
 * kind of output has one, that one is used. The same goes for a configured HDMI or DisplayPort
 * output that is not there at all in this start: the output of a graphics chip that is turned off
 * (a laptop switched to its dedicated graphics, where the output of the integrated one was
 * chosen before). With several displays the choice stays with the user. With none, the output
 * that was followed to stays in use while it is there, has no display either and is not the
 * configured one (a TV that is switched off, and an instant of every change of the display mode).
 * An output whose driver cannot tell (UNKNOWN), and a configured output that is not there and is
 * no HDMI or DisplayPort one, are not followed away from. Nor is a configured output that is not
 * there while other outputs of its family are (configuredFamily: OutputFamily()): that is a port
 * of a card that is there, which could not be opened when the outputs were listed (in use, or the
 * instant of a change of the display), not a graphics chip that is off; another output of that
 * card is another display.
 */
inline int FollowedDisplayOutput(const std::vector<FollowCandidate>& outputs,
                                 const std::string& configured,
                                 bool configuredIsDisplayOutput,
                                 const std::string& followed,
                                 const std::string& configuredFamily = std::string())
{
  int at = -1;
  for (size_t i = 0; i < outputs.size(); ++i)
  {
    if (outputs[i].name == configured)
    {
      at = static_cast<int>(i);
      break;
    }
  }

  if (at >= 0 ? outputs[at].display != FollowCandidate::Display::ABSENT
              : !configuredIsDisplayOutput || FamilyListed(outputs, configuredFamily))
    return -1;

  int first = -1;
  unsigned int displays = 0;
  for (size_t i = 0; i < outputs.size(); ++i)
  {
    if (outputs[i].display != FollowCandidate::Display::PRESENT || !outputs[i].usable)
      continue;

    if (displays++ == 0)
      first = static_cast<int>(i);
  }

  if (displays == 1)
    return first;

  // several displays: the choice stays with the user
  if (displays > 1 || followed.empty() || followed == configured)
    return -1;

  for (size_t i = 0; i < outputs.size(); ++i)
  {
    if (outputs[i].name == followed)
      return outputs[i].display == FollowCandidate::Display::ABSENT && outputs[i].usable
                 ? static_cast<int>(i)
                 : -1;
  }
  return -1;
}

/*!
 * \brief Hades: the device that the engine uses for a configured output, once it is known whether
 * it is followed away from (CActiveAE::FollowDisplay())
 * \param configured the device of the setting
 * \param followed the device that CActiveAESink::FollowDisplay() gives for it
 * \param missing the outputs that the engine listed in this start do not include the configured one
 * \param familyListed ... but they include other outputs of its family (OutputFamily())
 * \param fallback the output that the sink opens when the one asked for cannot be opened
 *        (CActiveAESink::FallbackOutput()); empty when none
 * \return the device to use
 *
 * Every stream loads the settings again, and took a configured output that is not there again: it
 * tried to open it, and the sink fell back to the first output of the list (or the one with the
 * display in its place); but the formats that may pass through, and how many channels of PCM the
 * display takes, were asked of the configured output, whose formats are not known, so nothing passed
 * through (Dolby TrueHD decoded in every stream of a session of 2026-10-17, until the output was
 * chosen again in the settings). That output is now chosen before, so that all of it is about the
 * output in use: where the streams went is not changed. When the output is there again (a change of
 * the outputs lists them again), it is used again.
 *
 * Only an output whose family is not there at all is replaced so. One that is missing beside the
 * other outputs of its family (the HDMI output of the TV on an NVIDIA card, which could not be
 * opened when the outputs were listed) stays the output, and is tried as before: another output of
 * its card would be another display, and it is most likely there again at the next listing.
 */
inline std::string OutputForSetting(const std::string& configured,
                                    const std::string& followed,
                                    bool missing,
                                    bool familyListed,
                                    const std::string& fallback)
{
  if (followed != configured || !missing || familyListed)
    return followed;
  if (!fallback.empty())
    return fallback;
  return configured;
}
} // namespace ActiveAE::INTERNAL
