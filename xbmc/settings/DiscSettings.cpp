/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscSettings.h"

#include "Settings.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/BlurayJava.h"
#include "lib/Setting.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <string>

#include <libbluray/bluray-version.h>
#include <libbluray/bluray.h>
#include <libbluray/log_control.h>

using namespace KODI::MESSAGING;

CDiscSettings& CDiscSettings::GetInstance()
{
  static CDiscSettings sDiscSettings;
  return sDiscSettings;
}

void CDiscSettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  // Hades: "Delete what BD-Live discs keep"
  if (setting && setting->GetId() == KODI::BLURAYJAVA::BDLIVE_CLEAR_SETTING)
    KODI::BLURAYJAVA::ClearBDLiveKept();
}

void CDiscSettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1,0,1))
  if (!setting)
    return;

  const std::string &settingId = setting->GetId();

  if (settingId == CSettings::SETTING_DISC_PLAYBACK)
  {
    int mode = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    if (mode == BD_PLAYBACK_DISC_MENU)
    {
      // Hades: libbluray's own lines on why (bdj.c) reach kodi.log only through its handler,
      // which nothing had set before a disc was opened: until then they went to stderr.
      bd_set_debug_handler(CBlurayCallback::bluray_logger);
      bd_set_debug_mask(DBG_CRIT | DBG_BLURAY | DBG_NAV);

      BLURAY* bd = bd_init();
      if (!bd)
      {
        CLog::Log(LOGERROR, "DiscSettings - libbluray could not be initialised");
        return;
      }
      const BLURAY_DISC_INFO* info = bd_get_disc_info(bd);
      const bool bdjHandled = info && info->bdj_handled;
      bd_close(bd);

      // Hades: why the Java menus cannot run (the BD-J service that runs them is missing or not
      // running...), where #29804 said "Java" for all of it.
      const KODI::BLURAYJAVA::BdjReport report =
          KODI::BLURAYJAVA::ReportBdj(bdjHandled, "DiscSettings - BD-J");
      if (report.state != KODI::BLURAYJAVA::BdjState::READY)
        HELPERS::ShowOKDialogText(CVariant{29803},
                                  CVariant{KODI::BLURAYJAVA::BdjUserText(report)});
    }
  }
#endif
}
