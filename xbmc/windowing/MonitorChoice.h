/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{

/*!
 * \brief Hades: whether the Monitor setting has something to choose, which is what enables it
 *        (with the window system's moving to another screen; Kodi PR 29073): more than one
 *        monitor, or a value that names one that is not connected. With one monitor, that value
 *        would be kept as it is with the setting greyed: Default, or the one monitor, could not
 *        be chosen again.
 * \param physical the monitors (CWinSystemBase::GetPhysicalOutputCount())
 * \param named the value of the setting; empty, as Default
 * \param outputs the values the setting can take now (CWinSystemBase::GetConnectedOutputs(), which
 *        has Default)
 */
inline bool MonitorChoiceOpen(std::size_t physical,
                              const std::string& named,
                              const std::vector<std::string>& outputs)
{
  if (physical > 1)
    return true;
  return !named.empty() && std::ranges::find(outputs, named) == outputs.end();
}

} // namespace WINDOWING
} // namespace KODI
