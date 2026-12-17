/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIUtils.h"

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "guilib/GUIComponent.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"

std::string CGUIUtils::GetLocalizedString(uint32_t id)
{
  if (ADDON::IsSkinStringId(id))
  {
    auto gui = CServiceBroker::GetGUI();
    if (gui)
    {
      auto skin = gui->GetSkinInfo();
      if (skin)
        return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetAddonString(
            skin->ID(), id);
    }
  }
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string CGUIUtils::GetHadesString(uint32_t coreId, uint32_t estuaryId)
{
  // Estuary's strings are loaded under its own id whichever skin is in use
  // (CApplicationSkinHandling::LoadSkin()), so its translation is read by that id: another skin's
  // number never stands for it
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  std::string text = strings.GetAddonString("skin.estuary", estuaryId);
  return text.empty() ? strings.Get(coreId) : text;
}
