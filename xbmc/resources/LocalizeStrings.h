/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file LocalizeStrings.h
\brief
*/

#include "threads/SharedSection.h"
#include "utils/ILocalizer.h"

#include <stdint.h>
#include <string>
#include <unordered_map>

/*!
 \ingroup strings
 \brief
 */

struct LocStr
{
  std::string strTranslated; // string to be used in xbmc GUI
  std::string strOriginal; // the original English string the translation is based on
};

// The default fallback language is fixed to be English
inline const std::string LANGUAGE_DEFAULT = "resource.language.en_gb";
inline const std::string LANGUAGE_OLD_DEFAULT = "English";

// Hades: the translations that the build brings, which fill what a language add-on leaves
// untranslated (system/language-overlay/README.txt)
inline const std::string LANGUAGE_OVERLAY_FOLDER = "special://xbmc/system/language-overlay/";

// Hades: what each language of the interface calls the languages of a film
// (system/language-names/README.txt)
inline const std::string LANGUAGE_NAMES_FOLDER = "special://xbmc/system/language-names/";

class CLocalizeStrings : public ILocalizer
{
public:
  CLocalizeStrings(void);
  ~CLocalizeStrings(void) override;
  bool Load(const std::string& strPathName, const std::string& strLanguage);
  bool LoadAddonStrings(const std::string& path,
                        const std::string& language,
                        const std::string& addonId);
  const std::string& Get(uint32_t code) const;
  // Hades: a copy: the strings of an add-on are read again when it is updated, while a script of it,
  // or a window, can still use one of the old ones
  std::string GetAddonString(const std::string& addonId, uint32_t code) const;
  /*! \brief Hades: what the language of the interface calls another language
   *  \param tag The BCP 47 tag of the other language, in any case.
   *  \return Its name; where only the first part of the tag has one, that name and the rest of the
   *          tag between brackets: "Alemán (LU)". An empty text where there is none, and always in
   *          English, whose names CLanguageTag has.
   */
  std::string GetLanguageName(const std::string& tag) const;

  /*! \brief Clear all strings for a specific addon
   *  \param addonId the addon ID whose strings should be cleared
   */
  void ClearAddonStrings(const std::string& addonId);

  void Clear();

  // implementation of ILocalizer
  std::string Localize(std::uint32_t code) const override { return Get(code); }

protected:
  std::unordered_map<uint32_t, LocStr> m_strings;
  std::unordered_map<std::string, std::unordered_map<uint32_t, LocStr>> m_addonStrings;
  std::unordered_map<std::string, std::string> m_languageNames; // Hades: by the tag, in lower case

  mutable CSharedSection m_stringsMutex;
  mutable CSharedSection m_addonStringsMutex;
};
