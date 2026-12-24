/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "LanguageHook.h"
#include "interfaces/generic/ScriptText.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace XBMCAddon
{
/*!
 \brief Hades: whether a script only fills a list in the background, so that nothing of it may come up
 on the screen: nobody asked for it, and the user can be doing something else.

 What it wants to show is answered as if the user had closed it at once. Call it while the thread
 holds the interpreter, before a DelayedCallGuard.
 \param asks whether it is something that the user has to see or answer. It is noted for the list,
        that can then offer to open the add-on.
 */
inline bool IsQuietRun(LanguageHook* hook, bool asks = true)
{
  if (!hook || !CScriptText::Waiting())
    return false;
  const String addonId = hook->GetAddonId();
  const long scriptId = hook->GetInvokerId();
  DelayedCallGuard guard(hook);
  return CScriptText::IsQuiet(addonId, scriptId, asks);
}

//! \brief Built-in functions that change what is on the screen or what is played, in small letters.
inline bool ChangesScreen(std::string_view function)
{
  static constexpr std::array WHOLE{
      std::string_view{"action"},        std::string_view{"alarmclock"},
      std::string_view{"notification"},  std::string_view{"playmedia"},
      std::string_view{"playdisc"},      std::string_view{"playercontrol"},
      std::string_view{"playwith"},      std::string_view{"page"},
      std::string_view{"pagedown"},      std::string_view{"pageup"},
      std::string_view{"queuemedia"},    std::string_view{"recursiveslideshow"},
      std::string_view{"reloadskin"},    std::string_view{"runaddon"},
      std::string_view{"runplugin"},     std::string_view{"runscript"},
      std::string_view{"sendclick"},     std::string_view{"setfocus"},
      std::string_view{"showpicture"},   std::string_view{"slideshow"},
      std::string_view{"togglewatched"}, std::string_view{"addon.default.opensettings"},
      std::string_view{"addon.opensettings"}};
  static constexpr std::array STARTS{
      std::string_view{"activatewindow"}, std::string_view{"replacewindow"},
      std::string_view{"container."},     std::string_view{"control."},
      std::string_view{"dialog."},        std::string_view{"playlist."},
      std::string_view{"skin."}};
  return std::ranges::find(WHOLE, function) != WHOLE.end() ||
         std::ranges::any_of(STARTS, [function](std::string_view start)
                             { return function.starts_with(start); });
}
} // namespace XBMCAddon
