/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/SkinGUIInfo.h"

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "guilib/GUIComponent.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/guiinfo/GUIInfoWindowsLock.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/SkinSettings.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

using namespace KODI::GUILIB::GUIINFO;

namespace
{
/*!
 * Hades: what an info of the skin's timers holds while it reads them: on a thread other than the
 * application's, the frame move guard (CGUIInfoWindowsLock). The application's thread starts, stops
 * and resets the timers each frame (CSkinInfo::ProcessTimers()), and builtins start and stop them,
 * with the guard held; a skin loaded is set before its timers are loaded (LoadTimers(), with the
 * guard held all along), and the skin let go clears its own (Unload()). Without it, an add-on's
 * xbmc.getInfoLabel() read a timer while the application's thread changed it, or a skin that had no
 * timers yet.
 */
using CSkinTimersLock = CGUIInfoWindowsLock;
} // namespace

bool CSkinGUIInfo::InitCurrentItem(CFileItem* item)
{
  return false;
}

bool CSkinGUIInfo::GetLabel(std::string& value,
                            const CFileItem* item,
                            int contextWindow,
                            const CGUIInfo& info,
                            std::string* fallback) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SKIN_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SKIN_BOOL:
    {
      bool bInfo = CSkinSettings::GetInstance().GetBool(info.GetData1());
      if (bInfo)
      {
        value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20122); // True
        return true;
      }
      break;
    }
    case SKIN_STRING:
    {
      value = CSkinSettings::GetInstance().GetString(info.GetData1());
      return true;
    }
    case SKIN_THEME:
    {
      value = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_LOOKANDFEEL_SKINTHEME);
      return true;
    }
    case SKIN_COLOUR_THEME:
    {
      value = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_LOOKANDFEEL_SKINCOLORS);
      return true;
    }
    case SKIN_ASPECT_RATIO:
    {
      auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      if (skin)
      {
        value = skin->GetCurrentAspect();
        return true;
      }
      break;
    }
    case SKIN_FONT:
    {
      value = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_LOOKANDFEEL_FONT);
      return true;
    }
    case SKIN_TIMER_ELAPSEDSECS:
    {
      const CSkinTimersLock timersLock;
      auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      value = std::to_string(skin ? skin->GetTimerElapsedSeconds(info.GetData3()) : 0.0f);
      return true;
    }
    default:
      break;
  }

  return false;
}

bool CSkinGUIInfo::GetInt(int& value,
                          const CGUIListItem* gitem,
                          int contextWindow,
                          const CGUIInfo& info) const
{
  switch (info.GetInfo())
  {
    case SKIN_INTEGER:
    {
      value = CSkinSettings::GetInstance().GetInt(info.GetData1());
      return true;
    }
    case SKIN_TIMER_ELAPSEDSECS:
    {
      const CSkinTimersLock timersLock;
      auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      value = skin ? skin->GetTimerElapsedSeconds(info.GetData3()) : 0;
      return true;
    }
    default:
      break;
  }
  return false;
}

bool CSkinGUIInfo::GetBool(bool& value,
                           const CGUIListItem* gitem,
                           int contextWindow,
                           const CGUIInfo& info) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SKIN_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SKIN_BOOL:
    {
      value = CSkinSettings::GetInstance().GetBool(info.GetData1());
      return true;
    }
    case SKIN_STRING_IS_EQUAL:
    {
      value = StringUtils::EqualsNoCase(CSkinSettings::GetInstance().GetString(info.GetData1()),
                                        info.GetData3());
      return true;
    }
    case SKIN_STRING:
    {
      value = !CSkinSettings::GetInstance().GetString(info.GetData1()).empty();
      return true;
    }
    case SKIN_HAS_THEME:
    {
      std::string theme = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_LOOKANDFEEL_SKINTHEME);
      URIUtils::RemoveExtension(theme);
      value = StringUtils::EqualsNoCase(theme, info.GetData3());
      return true;
    }
    case SKIN_TIMER_IS_RUNNING:
    {
      const CSkinTimersLock timersLock;
      auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      value = skin ? skin->TimerIsRunning(info.GetData3()) : false;
      return true;
    }
    default:
      break;
  }

  return false;
}
