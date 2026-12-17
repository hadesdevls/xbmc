/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/DisplayIdentity.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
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
  //! Hades: the display on it, by its ELD (CAEDeviceInfo::m_displayIdentity); maker 0: not known
  KODI::UTILS::DisplayIdentity identity;
  //! Hades: its card is a USB sound card (CAEDeviceInfo::m_cardOnUsb), and the name of the card
  //! (CAEDeviceInfo::m_displayName), for UsbOutputOfDisplay()
  bool usbCard{false};
  std::string cardName;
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

//! An output of any driver, as OutputOfTheDisplay() needs to know it
struct DisplayOutputCandidate
{
  FollowCandidate::Display display{FollowCandidate::Display::UNKNOWN};
  bool usable{false}; //!< it can be used for this kind of output (PCM, or passthrough)
  KODI::UTILS::DisplayIdentity identity; //!< of the display on it, by its ELD; maker 0: not known
};

//! What OutputOfTheDisplay() found
enum class DisplayOutputFound
{
  ONE, //!< the output of the display Kodi uses, or the only output with a display
  NONE, //!< no output that can be used has a display
  SEVERAL, //!< several outputs have a display, and none of them is known to be Kodi's alone
  NOT_THIS_DISPLAY, //!< outputs have displays, none of them the display Kodi uses
};

/*!
 * \brief Hades: the audio output of the display that Kodi shows its picture on, for a device
 *        setting that the user has not chosen (CActiveAE::ChooseOutputsForTheDisplay())
 * \param outputs the outputs of every driver, as the settings list them
 * \param driven the display that Kodi uses (KODI::UTILS::CDrivenDisplay); maker 0: not known
 * \param found set to what was found
 * \return the index in outputs of that output; -1: none
 *
 * Kodi's own default is the first output of the list, which on a PC is the analog output of its
 * sound chip: with the TV on the HDMI output of the graphics card, and a sound bar on the TV, there
 * was no sound until the output was found in the settings (issue #6, 2026-10-25). The audio data
 * of an HDMI or DisplayPort output names its display with the same codes as the EDID that Kodi
 * reads, so the output of that display is known, not guessed. Where Kodi's display is not known
 * (another windowing system), only an output that is the one with a display at all is taken.
 * Nothing is taken from several displays of which none is known to be Kodi's (two TVs of one
 * model), and no other display's output is taken when Kodi's own has no audio (a monitor without
 * speakers): Kodi's default stays.
 */
inline int OutputOfTheDisplay(const std::vector<DisplayOutputCandidate>& outputs,
                              const KODI::UTILS::DisplayIdentity& driven,
                              DisplayOutputFound& found)
{
  int first = -1;
  unsigned int displays = 0;
  int matched = -1;
  unsigned int matches = 0;
  for (size_t i = 0; i < outputs.size(); ++i)
  {
    const DisplayOutputCandidate& output = outputs[i];
    if (output.display != FollowCandidate::Display::PRESENT || !output.usable)
      continue;
    if (displays++ == 0)
      first = static_cast<int>(i);
    if (driven.Known() && KODI::UTILS::SameDisplay(driven, output.identity) && matches++ == 0)
      matched = static_cast<int>(i);
  }

  if (displays == 0)
  {
    found = DisplayOutputFound::NONE;
    return -1;
  }
  if (driven.Known())
  {
    found = matches == 1   ? DisplayOutputFound::ONE
            : matches == 0 ? DisplayOutputFound::NOT_THIS_DISPLAY
                           : DisplayOutputFound::SEVERAL;
    return matches == 1 ? matched : -1;
  }
  found = displays == 1 ? DisplayOutputFound::ONE : DisplayOutputFound::SEVERAL;
  return displays == 1 ? first : -1;
}

/*!
 * \brief Hades: whether a device setting holds the user's choice
 * \param value the value of the setting
 * \param automatic the value that was put in it without the user (by
 *        CActiveAE::ChooseOutputsForTheDisplay(), or by the list of the settings when the value
 *        was not among the outputs); empty when the user changed the setting after that
 *
 * Kodi's default ("Default", which is no output: Kodi takes the first one for it) is no choice.
 * A value that was in the setting before Hades kept what it put there (from an earlier version,
 * where the list of the settings also put the first output there by itself) counts as the user's:
 * what may be the user's choice is never changed.
 */
inline bool ChosenByUser(const std::string& value, const std::string& automatic)
{
  const auto lower = [](std::string text)
  {
    for (char& c : text)
      c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
  };
  if (value.empty() || lower(value) == "default")
    return false;
  return automatic.empty() || value != automatic;
}

/*!
 * \brief Hades: the display that a device setting was chosen with (CActiveAE::RememberDisplays()),
 *        kept in a setting of its own (audiooutput.hadesdevicedisplay,
 *        audiooutput.hadespassthroughdisplay)
 */
struct RememberedDisplay
{
  //! the output it was read from, as "driver:name" (without the friendly name, which can change)
  std::string device;
  KODI::UTILS::DisplayIdentity identity; //!< maker, product and name; its output is not kept
  //! Hades: it was kept when the user chose the output in the settings (the setting changed from
  //! an output kept before to this one), or as the device of the port that the user chose
  //! (RelearnedDisplay()); not the display that the output had when a setting from before this
  //! was kept was first seen, which can be another display than the one the user chose: the
  //! NVIDIA and Intel drivers give the numbers of their outputs in the order the displays came
  //! (the session of 2026-11-12: the setting kept with the Odyssey, chosen for the TV)
  bool chosen{false};
};

//! The text of a RememberedDisplay: "<maker> <product> <length of the name> <name><device>", the
//! maker and the product as four hex digits each, after a "+" where it was chosen
inline std::string RememberedText(const RememberedDisplay& remembered)
{
  char head[32];
  std::snprintf(head, sizeof(head), "%s%04X %04X %zu ", remembered.chosen ? "+" : "",
                static_cast<unsigned int>(remembered.identity.maker),
                static_cast<unsigned int>(remembered.identity.product),
                remembered.identity.model.size());
  return head + remembered.identity.model + remembered.device;
}

//! A RememberedDisplay from its text (RememberedText()); none for an empty text, one that is not
//! of that form, or one without a maker or a device
inline std::optional<RememberedDisplay> ParseRemembered(const std::string& whole)
{
  // (a "+" first: it was chosen)
  const bool chosen = whole.starts_with('+');
  const std::string text = chosen ? whole.substr(1) : whole;
  unsigned int maker = 0;
  unsigned int product = 0;
  std::size_t length = 0;
  int used = -1;
  // (exactly one space before the name, which may begin with one)
  if (std::sscanf(text.c_str(), "%4X %4X %zu%n", &maker, &product, &length, &used) != 3 ||
      used < 0 || static_cast<std::size_t>(used) >= text.size() || text[used] != ' ' ||
      maker == 0 || maker > 0xFFFF || product > 0xFFFF)
    return std::nullopt;
  ++used;
  if (length > text.size() - static_cast<std::size_t>(used))
    return std::nullopt;
  RememberedDisplay remembered;
  remembered.chosen = chosen;
  remembered.identity.maker = static_cast<uint16_t>(maker);
  remembered.identity.product = static_cast<uint16_t>(product);
  remembered.identity.model = text.substr(used, length);
  remembered.device = text.substr(used + length);
  if (remembered.device.empty())
    return std::nullopt;
  return remembered;
}

//! What OutputForDisplayInUse() is asked with, besides the outputs
struct SoundDisplays
{
  KODI::UTILS::DisplayIdentity remembered; //!< RememberedDisplay of the setting; maker 0: none
  //! Hades: remembered was kept when the user chose the output (RememberedDisplay::chosen)
  bool rememberedChosen{false};
  KODI::UTILS::DisplayIdentity driven; //!< KODI::UTILS::CDrivenDisplay; maker 0: not known
  bool lightOthers{false}; //!< audiooutput.hadeslightforsound
  //! Hades: the setting holds the user's own choice (ChosenByUser()), not an output put there for
  //! the display in use
  bool chosenByUser{false};
};

//! What OutputForDisplayInUse() decided
enum class DisplayInUseChoice
{
  NONE, //!< nothing: the configured output, or what FollowedDisplayOutput() decides
  //! Hades: the configured output, chosen by the user and kept lit for its sound, while its display
  //! is away: not followed away from (KeptWhileItsDisplayIsAway(), issue #43)
  KEPT_WHILE_AWAY,
  REMEMBERED, //!< the output of the display that the setting was chosen with, under another name
  DISPLAY_IN_USE, //!< the output of the display in use, in place of one of another display
  //! the configured output, which the user chose: its own device is on it, and is not the display
  //! in use (an AV receiver on its own output); the windowing system keeps it lit for its sound
  USER_OUTPUT,
};

//! Hades: the only output that can be used and has a display now; -1 for none, and for several
inline int OnlyOutputWith(const std::vector<FollowCandidate>& outputs,
                          const KODI::UTILS::DisplayIdentity& display)
{
  int found = -1;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    const FollowCandidate& output = outputs[i];
    if (output.display != FollowCandidate::Display::PRESENT || !output.usable ||
        !KODI::UTILS::SameDisplay(display, output.identity))
      continue;
    if (found >= 0)
      return -1;
    found = static_cast<int>(i);
  }
  return found;
}

/*!
 * \brief Hades: the output of a display that plays its sound over USB, not over its HDMI or
 *        DisplayPort output: AR glasses on USB-C, whose EDID declares no audio and whose sound card
 *        is a USB one named as the glasses name themselves (an Xreal Air: "Air" both)
 * \return the index of the default output ("@:CARD=...") of the one USB sound card whose name is
 *         the name that the display gives itself (DisplayIdentity::model), case aside; -1 where an
 *         output has the display by its ELD (its sound is there), where the display gives itself
 *         no name, and where no such card is there, or more than one
 */
inline int UsbOutputOfDisplay(const std::vector<FollowCandidate>& outputs,
                              const KODI::UTILS::DisplayIdentity& display)
{
  if (!display.Known() || display.model.empty())
    return -1;
  const auto lower = [](char c)
  { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  const auto named = [&lower, &display](const std::string& name)
  {
    if (name.size() != display.model.size())
      return false;
    for (std::size_t i = 0; i < name.size(); ++i)
    {
      if (lower(name[i]) != lower(display.model[i]))
        return false;
    }
    return true;
  };
  int found = -1;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    const FollowCandidate& output = outputs[i];
    if (output.display == FollowCandidate::Display::PRESENT &&
        KODI::UTILS::SameDisplay(display, output.identity))
      return -1;
    if (!output.usbCard || !output.usable || !output.name.starts_with("@:") ||
        !named(output.cardName))
      continue;
    if (found >= 0)
      return -1;
    found = static_cast<int>(i);
  }
  return found;
}

/*!
 * \brief Hades: whether the display that a setting was chosen with has gone to an output of another
 *        card, while the output of the setting has a display of its own now: a device on the port
 *        that the user chose (issue #24)
 * \param at the index of the configured output in outputs; -1 when it is not there
 * \param there the index of the only output with the display it was chosen with (OnlyOutputWith())
 *
 * The number of an HDMI output is not its port: both the NVIDIA and the Intel drivers give the
 * numbers in the order in which the displays came, so another number on the same card is the same
 * port as often as not, and the display is followed to it (REMEMBERED). A card is a port that does
 * not move: the setting names the Intel output, the TV that it was chosen with went to the NVIDIA
 * card, and an AV receiver is on the Intel output now. The receiver is what the user's choice
 * plays to; the TV on another card is another output that the user did not choose. An output whose
 * family is not known is not judged so.
 */
inline bool ChosenPortHasItsOwnDevice(const std::vector<FollowCandidate>& outputs,
                                      int at,
                                      int there)
{
  if (at < 0 || there < 0 || at == there)
    return false;
  const FollowCandidate& own = outputs[at];
  return own.display == FollowCandidate::Display::PRESENT && own.usable && own.identity.Known() &&
         !own.family.empty() && !outputs[there].family.empty() &&
         own.family != outputs[there].family;
}

/*!
 * \brief Hades: the display that a setting the user chose is kept with from now on, in place of the
 *        one it was chosen with (CActiveAE::RememberDisplays())
 * \return the display of the configured output, where ChosenPortHasItsOwnDevice(); none otherwise
 */
inline std::optional<KODI::UTILS::DisplayIdentity> RelearnedDisplay(
    const std::vector<FollowCandidate>& outputs,
    const std::string& configured,
    const KODI::UTILS::DisplayIdentity& remembered)
{
  if (!remembered.Known())
    return std::nullopt;
  int at = -1;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    if (outputs[i].name == configured)
    {
      at = static_cast<int>(i);
      break;
    }
  }
  if (at < 0 || KODI::UTILS::SameDisplay(remembered, outputs[at].identity) ||
      !ChosenPortHasItsOwnDevice(outputs, at, OnlyOutputWith(outputs, remembered)))
    return std::nullopt;
  return outputs[at].identity;
}

/*!
 * \brief Hades: the output that the sound of a configured HDMI or DisplayPort output goes to, by
 *        the displays (CActiveAESink::FollowDisplay(), before FollowedDisplayOutput())
 * \param outputs the outputs of the driver of the configured output, with their displays
 * \param configured the name of the configured output
 * \param configuredIsDisplayOutput it is an HDMI or DisplayPort output by its name
 * \param remembered the display that the setting was chosen with (RememberedDisplay); maker 0: none
 * \param driven the display that Kodi shows its picture on (KODI::UTILS::CDrivenDisplay); maker 0:
 *        not known
 * \param lightOthers the expert setting that keeps the display of the audio output lit for its
 *        sound (audiooutput.hadeslightforsound)
 * \param choice set to what was decided
 * \return the index in outputs of the output to use; -1: nothing is decided here
 *
 * The driver of an NVIDIA card numbers its HDMI outputs ("hdmi:CARD=NVidia,DEV=0") by the order in
 * which their displays came, not by the connector: the number chosen in the settings can be
 * another display from one start to the next (a session with three displays on an RTX
 * 4080 SUPER: the number in the settings was the monitor's, and the sound went to the monitor for
 * a moment whenever the monitor was lit). So the display that the setting was chosen with is what
 * counts, and its output is the one that has that display now, whatever its number.
 *
 * Only the display in use is lit (the windowing system turns the others off, and lights none for
 * its sound unless lightOthers is on): an output whose display is not the one in use plays to a
 * display that is off, or about to go off. Its sound goes to the output of the display in use
 * instead, where exactly one output has that display. With lightOthers on, the output of the
 * remembered display stays the output, and the windowing system keeps that display lit for it.
 * Nothing is decided where the display in use is not known, where no output has its display (a
 * monitor without audio: the sound of another display is not taken for it; or the instant of a
 * change of the display mode, when FollowedDisplayOutput() keeps the output followed to), or for
 * an output that is no HDMI or DisplayPort one. (Hades) A display that has no output by its ELD
 * and plays its sound over a USB sound card of its own name, AR glasses on USB-C, has the output
 * of that card (UsbOutputOfDisplay()).
 *
 * \param chosenByUser (Hades) the setting is the user's own choice (ChosenByUser()). What the user
 *        chose wins while its device is there (issue #24: the AV receiver on the Intel output, the
 *        TV on the NVIDIA card, and the sound went to the TV). A device of its own on the
 *        configured output, with the display it was chosen with on another card
 *        (ChosenPortHasItsOwnDevice()), keeps the configured output.
 * \param rememberedChosen (Hades) remembered was kept when the user chose the output
 *        (RememberedDisplay::chosen). With chosenByUser, the output of that display is used
 *        wherever it is now, lit for its sound even when it is not the display in use
 *        (USER_OUTPUT where it is the configured output itself). A display kept for a setting from
 *        before (the display its number had when it was first seen) is not known to be the user's
 *        choice, and is decided as before: the session of 2026-11-12 kept the Odyssey for a
 *        setting chosen for the TV. Only where the user's device is on no output does the sound go
 *        to the display in use, as for a setting the user did not choose.
 */
inline int OutputForDisplayInUse(const std::vector<FollowCandidate>& outputs,
                                 const std::string& configured,
                                 bool configuredIsDisplayOutput,
                                 const KODI::UTILS::DisplayIdentity& remembered,
                                 const KODI::UTILS::DisplayIdentity& driven,
                                 bool lightOthers,
                                 DisplayInUseChoice& choice,
                                 bool chosenByUser = false,
                                 bool rememberedChosen = false)
{
  choice = DisplayInUseChoice::NONE;
  if (!configuredIsDisplayOutput)
    return -1;

  int at = -1;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    if (outputs[i].name == configured)
    {
      at = static_cast<int>(i);
      break;
    }
  }
  const auto only = [&outputs](const KODI::UTILS::DisplayIdentity& display)
  { return OnlyOutputWith(outputs, display); };

  KODI::UTILS::DisplayIdentity own = remembered;
  if (!own.Known() && at >= 0 && outputs[at].display == FollowCandidate::Display::PRESENT)
    own = outputs[at].identity;

  // (the user's choice, kept as the user chose it)
  const bool deliberate = chosenByUser && rememberedChosen && remembered.Known();
  // (the user's port with a device of its own, the display it was chosen with on another card)
  const bool ownDevice =
      chosenByUser && own.Known() && ChosenPortHasItsOwnDevice(outputs, at, only(own));
  if (own.Known() &&
      (lightOthers || deliberate || ownDevice || KODI::UTILS::SameDisplay(own, driven)))
  {
    const int there = only(own);
    if (there >= 0)
    {
      if (there == at || ownDevice)
      {
        const KODI::UTILS::DisplayIdentity& here = outputs[at].identity;
        if ((deliberate || ownDevice) && !lightOthers && !KODI::UTILS::SameDisplay(here, driven))
          choice = DisplayInUseChoice::USER_OUTPUT;
        return -1;
      }
      choice = DisplayInUseChoice::REMEMBERED;
      return there;
    }
    // (lit by the windowing system for its sound: its output has it then)
    if (lightOthers)
      return -1;
  }
  if (lightOthers || !driven.Known())
    return -1;

  int inUse = only(driven);
  // (Hades: ... or its USB sound card, where no output has it by its ELD: AR glasses on USB-C)
  if (inUse < 0)
    inUse = UsbOutputOfDisplay(outputs, driven);
  if (inUse < 0 || inUse == at)
    return -1;
  choice = DisplayInUseChoice::DISPLAY_IN_USE;
  return inUse;
}
/*!
 * rief Hades: the display of a setting taken from the other device setting, where both name the
 *        same output and only the other was chosen by the user with its display (issue #43)
 * \param displays of this setting (CActiveAE::DisplaysFor()); changed where it takes the other's
 * \param device "driver:name" of the output that this setting names
 * \param other what the other setting keeps (its RememberedDisplay); none when nothing
 * \param otherNamesIt the other setting names the same output
 * \param otherChosenByUser the other setting is the user's own choice (ChosenByUser())
 * eturn whether it took it
 *
 * The audio output and the passthrough output keep each the display that they were chosen with
 * (RememberedDisplay), and a setting whose value does not change keeps what it had: choosing in
 * the settings the output that a setting already names changes nothing. Issue #43, an RX 7800 XT
 * with an AV receiver on DEV=1 and a projector, the display in use, on DEV=3, both settings on
 * DEV=1 and "Keep the display of the audio output on": the audio output was kept with the
 * receiver, chosen by the user ("the device of an output that the user chose: kept lit"), and PCM
 * went to it; the passthrough output went to DEV=3, the projector. With both displays there, the
 * code reaches that only where the passthrough setting keeps the projector, not as the user's
 * choice (OutputForDisplayInUse(): the display kept is followed to its output while the setting
 * keeps the display of the audio output on). The same output is the same device for both
 * settings: where this setting's display was not chosen by the user and the other setting names
 * the same output with a display that the user chose, that one is this setting's too.
 */
inline bool TakeTheOtherSettingsChoice(SoundDisplays& displays,
                                       const std::string& device,
                                       const std::optional<RememberedDisplay>& other,
                                       bool otherNamesIt,
                                       bool otherChosenByUser)
{
  if (displays.rememberedChosen || !otherNamesIt || !otherChosenByUser || !other ||
      !other->chosen || other->device != device || !other->identity.Known())
    return false;
  displays.remembered = other->identity;
  displays.rememberedChosen = true;
  displays.chosenByUser = true;
  return true;
}

/*!
 * rief Hades: whether a configured output keeps the sound while its display is away, rather than
 *        FollowedDisplayOutput() taking the only other output with a display (issue #43)
 * \param outputs the outputs of its driver
 * \param configured the name of the configured output
 *
 * FollowedDisplayOutput() takes the only output with a display for a configured one whose display
 * is away, for a TV that is switched off and for the outputs of a laptop's graphics. An output that
 * the user chose and keeps lit for its sound ("Keep the display of the audio output on", or
 * hades-keep-outputs) is the user's: an AV receiver whose ELD is gone for a moment (a change of its
 * input, of the display mode, or its standby) kept its sound on the projector, the only other
 * display. It stays the output while it is listed; one that is not there at all (a graphics chip
 * that is off) is followed away from as before.
 */
inline bool KeptWhileItsDisplayIsAway(const std::vector<FollowCandidate>& outputs,
                                      const std::string& configured,
                                      const SoundDisplays& displays)
{
  if (!displays.lightOthers || !displays.chosenByUser)
    return false;
  for (const FollowCandidate& output : outputs)
  {
    if (output.name == configured)
      return output.display == FollowCandidate::Display::ABSENT;
  }
  return false;
}
} // namespace ActiveAE::INTERNAL
