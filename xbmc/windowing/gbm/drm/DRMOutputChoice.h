/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Which output Kodi shows itself on
 *
 * Kodi drives one output of one graphics device. Of the outputs of a device it used to take
 * the one named in the settings, or else the first that is connected; and of several devices,
 * the first that had any such output, without a look at the others. A PC with a display on
 * each of two graphics cards, or a laptop whose own panel hangs from the integrated graphics
 * and whose HDMI socket from the other card, then showed Kodi wherever the first device had
 * a display: on the panel of the laptop, with the TV connected.
 *
 * The outputs are ranked here instead, those of every device alike, and the best one is
 * used: the one named in the settings; then an HDMI output whose display takes Dolby Vision
 * Standard (two cables to one TV, an input set up for games and another for films), then any
 * HDMI output, where the TV normally is; then any other output; and last the panel of the
 * machine itself and a head-mounted display. Of outputs that rank the same the first one is
 * taken, in the order of the devices and, within a device, of its driver: with one device, or
 * with one display, nothing changes.
 *
 * Only what is decided is here, with nothing of DRM in it, so that it can be tested by itself.
 */
struct DRMOutput
{
  std::string name; //!< as Kodi names it: "HDMI-A-1"
  std::string type; //!< "HDMI-A", "DP", "eDP"...
  //! what tells its device from the others: the driver ("i915", "amdgpu", "nvidia-drm"), with
  //! the place of the device on its bus when two devices have the same driver
  std::string device;
  bool connected{false};
  //! connected and driven already: Kodi takes over an output that is on (CDRMUtils::FindCrtc)
  bool usable{false};
  bool nonDesktop{false}; //!< a head-mounted display
  bool dolbyVision{false}; //!< its display says that it takes Dolby Vision Standard
};

inline constexpr int OUTPUT_RANK_NONE = 0; //!< cannot be used
inline constexpr int OUTPUT_RANK_OWN_PANEL = 1;
inline constexpr int OUTPUT_RANK_OTHER = 2;
inline constexpr int OUTPUT_RANK_HDMI = 3;
inline constexpr int OUTPUT_RANK_HDMI_DOLBY_VISION = 4;
inline constexpr int OUTPUT_RANK_ASKED = 5;

/*!
 * \brief The name of an output with its device: "HDMI-A-1 (nvidia-drm)"
 *
 * Two devices can each have an output of the same name.
 */
inline std::string QualifiedOutputName(const DRMOutput& output)
{
  return output.name + " (" + output.device + ")";
}

/*!
 * \brief Whether an output is the one named in the settings, by its name or by its name with
 * its device. "Default", which asks for none, is the name of no output.
 */
inline bool IsAskedOutput(const DRMOutput& output, const std::string& asked)
{
  return asked == output.name || (!output.device.empty() && asked == QualifiedOutputName(output));
}

inline int RankOutput(const DRMOutput& output, const std::string& asked)
{
  if (!output.usable)
    return OUTPUT_RANK_NONE;
  if (IsAskedOutput(output, asked))
    return OUTPUT_RANK_ASKED;
  if (output.nonDesktop || output.type == "eDP" || output.type == "LVDS" ||
      output.type == "DSI" || output.type == "DPI")
    return OUTPUT_RANK_OWN_PANEL;
  if (output.type == "HDMI-A")
    return output.dolbyVision ? OUTPUT_RANK_HDMI_DOLBY_VISION : OUTPUT_RANK_HDMI;
  return OUTPUT_RANK_OTHER;
}

/*!
 * \brief The output to use of those of one device: the first of those of the highest rank
 * \return its index, or -1 when none of them can be used
 */
inline int BestOutput(const std::vector<DRMOutput>& outputs, const std::string& asked)
{
  int best = -1;
  int bestRank = OUTPUT_RANK_NONE;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    const int rank = RankOutput(outputs[i], asked);
    if (rank > bestRank)
    {
      bestRank = rank;
      best = static_cast<int>(i);
    }
  }
  return best;
}

/*!
 * \brief The device to use: the first of those whose best output ranks highest
 * \param devices the outputs of each device, in the order of the devices; those of a device
 * that Kodi cannot drive are left out by the caller
 * \return its index, or -1 when no device has an output that can be used
 */
inline int BestDevice(const std::vector<std::vector<DRMOutput>>& devices, const std::string& asked)
{
  int best = -1;
  int bestRank = OUTPUT_RANK_NONE;
  for (std::size_t i = 0; i < devices.size(); ++i)
  {
    const int output = BestOutput(devices[i], asked);
    const int rank = output < 0 ? OUTPUT_RANK_NONE : RankOutput(devices[i][output], asked);
    if (rank > bestRank)
    {
      bestRank = rank;
      best = static_cast<int>(i);
    }
  }
  return best;
}

/*!
 * \brief Whether a display is connected to an output that nothing drives
 *
 * The kernel's console drives the displays of one device only. Those of another are connected
 * and off until that device is closed by its last user, which makes the kernel turn them on:
 * the caller, who has just opened and closed every device to look at it, looks once more.
 */
inline bool AnyOutputOff(const std::vector<std::vector<DRMOutput>>& devices)
{
  for (const auto& outputs : devices)
  {
    for (const DRMOutput& output : outputs)
    {
      if (output.connected && !output.usable)
        return true;
    }
  }
  return false;
}

/*!
 * \brief Whether Kodi would show itself on another output when it is started again
 * \param devices the outputs of each device, in the order of the devices
 * \param device the device in use, and \param output its output in use
 * \param asked the output that the settings name now
 *
 * By then every display that is connected is on (see AnyOutputOff()), also one that Kodi
 * itself turned off since it started: a connected output counts as one that can be used.
 */
inline bool WouldChooseAnother(std::vector<std::vector<DRMOutput>> devices,
                               int device,
                               int output,
                               const std::string& asked)
{
  for (auto& outputs : devices)
  {
    for (DRMOutput& one : outputs)
      one.usable = one.connected;
  }

  const int best = BestDevice(devices, asked);
  if (best < 0)
    return false;

  return best != device || BestOutput(devices[best], asked) != output;
}

/*!
 * \brief What tells each device from the others: its driver, and where two of them have the
 * same driver, the driver and the place of the device (its address on the bus)
 * \param drivers the driver of each device
 * \param places the place of each device
 */
inline std::vector<std::string> DeviceNames(const std::vector<std::string>& drivers,
                                            const std::vector<std::string>& places)
{
  std::vector<std::string> names;
  for (std::size_t i = 0; i < drivers.size(); ++i)
  {
    bool shared = false;
    for (std::size_t j = 0; j < drivers.size(); ++j)
      shared = shared || (j != i && drivers[j] == drivers[i]);
    names.emplace_back(shared && i < places.size() && !places[i].empty()
                           ? drivers[i] + " " + places[i]
                           : drivers[i]);
  }
  return names;
}

/*!
 * \brief The names under which the connected outputs of all the devices are offered in the
 * settings: the name of each and, where another device has a connected output of that name
 * too, the name with its device
 */
inline std::vector<std::string> OfferedOutputNames(
    const std::vector<std::vector<DRMOutput>>& devices)
{
  std::vector<std::string> names;
  for (std::size_t i = 0; i < devices.size(); ++i)
  {
    for (const DRMOutput& output : devices[i])
    {
      if (!output.connected)
        continue;
      bool shared = false;
      for (std::size_t j = 0; j < devices.size() && !shared; ++j)
      {
        if (j == i)
          continue;
        for (const DRMOutput& other : devices[j])
          shared = shared || (other.connected && other.name == output.name);
      }
      names.emplace_back(shared ? QualifiedOutputName(output) : output.name);
    }
  }
  return names;
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
