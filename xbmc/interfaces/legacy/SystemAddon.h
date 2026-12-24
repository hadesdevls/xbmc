/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "LanguageHook.h"
#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "network/hadesweb/InputLevel.h"

namespace XBMCAddon
{

//! Hades: whether the add-on that runs on this thread came with the system, which it sets up: what it asks is not for
//! a phone that may only use the add-ons (HADESWEB::CInputLevel). To be called while the thread holds the interpreter:
//! before a DelayedCallGuard.
inline bool IsOfSystem(LanguageHook* languageHook)
{
  return languageHook && CServiceBroker::GetAddonMgr().IsSystemAddon(languageHook->GetAddonId());
}

} // namespace XBMCAddon
