/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/lib/ISettingCallback.h"

namespace AE::PEQ
{
inline constexpr auto SETTING = "audiooutput.hadesequalizer";
void ShowEqualizer();

class CEqualizerSettings final : public ISettingCallback
{
public:
  static CEqualizerSettings& GetInstance();
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;
};
} // namespace AE::PEQ
