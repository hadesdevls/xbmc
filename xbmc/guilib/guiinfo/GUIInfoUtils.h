/*
 *  Copyright (C) 2005-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>
#include <string>

namespace KODI::UTILS
{
class CLanguageTag;
}

namespace KODI::GUILIB::GUIINFO
{

class CGUIInfoUtils
{
public:
  CGUIInfoUtils() = delete;

  static std::optional<std::string> FormatAudioChannels(const std::string& format, int channels);

  /*!
   * \brief Hades: the name of a language as the interface says it, for a code, a tag or an English
   *        name: what a file or an add-on says of a stream.
   * \param[in] text The language in any notation.
   * \return Its name in the language of the interface, or in English where that has none for it; the
   *         text itself where it names no language.
   */
  static std::string LanguageName(const std::string& text);

  /*!
   * \brief The display name of a language, always non-empty.
   * \note CLanguageTag::GetEnglishName serves the callers where an unnamed language should
   *       display as nothing.
   * \note Not suitable for a value that leaves Kodi, as the fallback is localized.
   * \param[in] language The language of a stream.
   * \return The name of the language in that of the interface (Hades), its English name where that
   *         has none for it, or a localized "Unknown" when it has no name.
   */
  static std::string FormatLanguage(const UTILS::CLanguageTag& language);
};

} // namespace KODI::GUILIB::GUIINFO
