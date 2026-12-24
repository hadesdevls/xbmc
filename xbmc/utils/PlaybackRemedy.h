/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <string_view>
#include <utility>

namespace KODI::UTILS::REMEDY
{

//! What the button of the player information opens
enum class Kind
{
  NONE,
  SETTING, //!< the setting named, over the video
  OUTPUT, //!< the outputs of this video (PlayerControl(HadesDVOutput))
  UPSCALER //!< the upscaler of the videos of this kind (PlayerControl(HadesUpscaler))
};

struct Remedy
{
  Kind kind = Kind::NONE;
  std::string setting;
};

/*!
 * \brief What can be changed, without leaving the video, about what the overview of the player
 *        information says (Summary of HadesPlayerInfo.h)
 *
 * Only what one setting of Kodi decides. The other advice stays a sentence: what is set on the TV,
 * a cable, a converter, and the mode of the display, whose settings leave the video.
 * \param code what it says (hades.sum.code)
 * \param reason its reason (hades.sum.arg)
 * \param todo its advice (hades.sum.todo)
 * \param codec the codec of the sound
 * \param upscaling an upscaler is chosen for this video
 */
inline Remedy For(std::string_view code,
                  std::string_view reason,
                  std::string_view todo,
                  std::string_view codec,
                  bool upscaling)
{
  const auto setting = [](std::string id) { return Remedy{Kind::SETTING, std::move(id)}; };
  if (code == "dv_not_native")
  {
    if (reason == "settings")
      return setting("videoscreen.hadesdvnative");
    if (reason == "lloff")
      return setting("videoscreen.hadesdvlowlatency");
    if (reason == "legacy")
      return setting("videoscreen.hadesdvhdmi14b");
  }
  if (todo == "converteron" || todo == "convertertry")
    return setting("videoscreen.hadesdvconverter");
  if (todo == "hdrgmp")
    return setting("videoscreen.hadeshdrgmp");
  if (todo == "hdrassdr")
    return setting("videoscreen.hadeshdrassdr");
  if (todo == "hdr10plusmode" || todo == "hdr10plusdv")
    return setting("videoscreen.hadesdvfromhdr10plusmode");
  if (todo == "rate")
    return setting("videoplayer.adjustrefreshrate");
  if (todo == "sync")
    return setting("videoplayer.usedisplayasclock");
  if (todo == "passthrough")
    return setting("audiooutput.passthrough");
  if (todo == "codec")
  {
    if (codec == "ac3")
      return setting("audiooutput.ac3passthrough");
    if (codec.starts_with("eac3"))
      return setting("audiooutput.eac3passthrough");
    if (codec.starts_with("truehd"))
      return setting("audiooutput.truehdpassthrough");
    if (codec.starts_with("dtshd"))
      return setting("audiooutput.dtshdpassthrough");
    if (codec == "dts")
      return setting("audiooutput.dtspassthrough");
  }
  if ((todo == "choice" && reason != "view") || todo == "dvthisvideo")
    return {Kind::OUTPUT, {}};
  // (the graphics card is what holds the pictures back, and the upscaler is work that they can do
  // without)
  if (upscaling && (code == "frames_gpu" || code == "step_down" ||
                    (code == "second_view" && (reason == "draw" || reason == "paced"))))
    return {Kind::UPSCALER, {}};
  return {};
}

} // namespace KODI::UTILS::REMEDY
