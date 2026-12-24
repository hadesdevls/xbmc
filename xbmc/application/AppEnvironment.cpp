/*
 *  Copyright (C) 2005-2022 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AppEnvironment.h"

#include "ServiceBroker.h"
#include "resources/ResourcesComponent.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif

void CAppEnvironment::SetUp(const std::shared_ptr<CAppParams>& appParams)
{
  CServiceBroker::RegisterAppParams(appParams);
  CServiceBroker::CreateLogging();
#if defined(HAS_UDFREAD)
  XFILE::CUDFContext::Start();
#endif
  CServiceBroker::RegisterResourcesComponent(std::make_unique<CResourcesComponent>());

  const auto settingsComponent = std::make_shared<CSettingsComponent>();
  settingsComponent->Initialize();
  CServiceBroker::RegisterSettingsComponent(settingsComponent);
}

void CAppEnvironment::TearDown()
{
#if defined(HAS_UDFREAD)
  XFILE::CUDFContext::Shutdown();
#endif
  CServiceBroker::GetLogging().UnregisterFromSettings();
  CServiceBroker::GetSettingsComponent()->Deinitialize();
  CServiceBroker::UnregisterSettingsComponent();
  CServiceBroker::GetLogging().Deinitialize();
  CServiceBroker::DestroyLogging();

  CServiceBroker::UnregisterResourcesComponent();

  CServiceBroker::UnregisterAppParams();
}
