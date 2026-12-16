/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>

/*!
 \ingroup guilib
 \brief GUI utility functions
 */
class CGUIUtils
{
public:
  /*!
   * \brief Get a localized string, with support for skin strings
   * \param id The string ID to look up
   * \return The localized string, or empty string if not found
   *
   * This function handles both core strings and skin-specific strings (range 31000-31999).
   * For skin strings, it retrieves them from the active skin's string map.
   * For core strings, it retrieves them from the main localization map.
   */
  static std::string GetLocalizedString(uint32_t id);

  /*!
   * \brief Get a string of Hades: its English core string, or its translation in Estuary
   * \param coreId The core string (English)
   * \param estuaryId The Estuary string that carries the translations (31000-31999)
   * \return The Estuary string when Estuary is the skin and has it, the core string otherwise
   *
   * Hades cannot add to Kodi's core translations (language add-ons downloaded from Kodi's
   * repository), so they live in Estuary; another skin may give that number another meaning.
   */
  static std::string GetHadesString(uint32_t coreId, uint32_t estuaryId);
};
