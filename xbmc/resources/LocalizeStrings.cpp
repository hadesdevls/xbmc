/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LocalizeStrings.h"

#include "addons/LanguageResource.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "threads/SharedSection.h"
#include "utils/POUtils.h"
#include "utils/ProductName.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <mutex>
#include <shared_mutex>

/*! \brief Tries to load ids and strings from a strings.po file to the `strings` map.
 * It should only be called from the LoadStr2Mem function to have a fallback.
 \param pathname The directory name, where we look for the strings file.
 \param strings [out] The resulting strings map.
 \param encoding Encoding of the strings. For PO files we only use utf-8.
 \param offset An offset value to place strings from the id value.
 \param bSourceLanguage If we are loading the source English strings.po.
 \param overlay With the source strings: the translations that the build brings for this language
 (LoadOverlay()), each taken where `strings` has no current translation and its msgid is this
 English string, byte for byte.
 \return false if no strings.po file was loaded.
 */
static bool LoadPO(const std::string& filename,
                   std::unordered_map<uint32_t, LocStr>& strings,
                   std::string& encoding,
                   uint32_t offset = 0,
                   bool bSourceLanguage = false,
                   const std::unordered_map<uint32_t, LocStr>* overlay = nullptr)
{
  CPODocument PODoc;
  if (!PODoc.LoadFile(filename))
    return false;

  int counter = 0;
  size_t overlaid = 0;

  while ((PODoc.GetNextEntry()))
  {
    if (PODoc.GetEntryType() == ID_FOUND)
    {
      const uint32_t id = PODoc.GetEntryID();
      bool bStrInMem = strings.contains(id + offset);
      PODoc.ParseEntry(bSourceLanguage);

      if (bSourceLanguage && !PODoc.GetMsgid().empty())
      {
        if (bStrInMem && (strings[id + offset].strOriginal.empty() ||
                          PODoc.GetMsgid() == strings[id + offset].strOriginal))
          continue;
        // Hades: what the language add-on does not translate (or translates from an English
        // text that has changed since), the build's translations may: only one made from this
        // very English text
        if (overlay)
        {
          if (const auto taken = overlay->find(id + offset); taken != overlay->end())
          {
            if (taken->second.strOriginal == PODoc.GetMsgid())
            {
              strings[id + offset] = taken->second;
              overlaid++;
              continue;
            }
            CLog::Log(LOGDEBUG,
                      "POParser: id:{} of the translations of the build was made from another "
                      "English text. Using the English string instead",
                      id);
          }
        }
        if (bStrInMem)
          CLog::Log(
              LOGDEBUG,
              "POParser: id:{} was recently re-used in the English string file, which is not yet "
              "changed in the translated file. Using the English string instead",
              id);
        strings[id + offset].strTranslated = PODoc.GetMsgid();
        counter++;
      }
      else if (!bSourceLanguage && !bStrInMem && !PODoc.GetMsgstr().empty())
      {
        strings[id + offset].strTranslated = PODoc.GetMsgstr();
        strings[id + offset].strOriginal = PODoc.GetMsgid();
        counter++;
      }
    }
    else if (PODoc.GetEntryType() == MSGID_FOUND)
    {
      //! @todo implement reading of non-id based string entries from the PO files.
      //! These entries would go into a separate memory map, using hash codes for fast look-up.
      //! With this memory map we can implement using gettext(), ngettext(), pgettext() calls,
      //! so that we don't have to use new IDs for new strings. Even we can start converting
      //! the ID based calls to normal gettext calls.
    }
    else if (PODoc.GetEntryType() == MSGID_PLURAL_FOUND)
    {
      //! @todo implement reading of non-id based pluralized string entries from the PO files.
      //! We can store the pluralforms for each language, in the langinfo.xml files.
    }
  }

  CLog::Log(LOGDEBUG, "LocalizeStrings: loaded {} strings from file {}", counter, filename);
  if (overlay)
    CLog::Log(LOGINFO,
              "LocalizeStrings: {} of the {} translations of the build were used with {} (the "
              "others are translated by the language add-on, or were made from another English "
              "text)",
              overlaid, overlay->size(), filename);
  return true;
}

/*! \brief Hades: the translations that the build brings, which fill what the language add-on of
 Kodi's repository leaves untranslated: special://xbmc/system/language-overlay/<language>/ holds
 strings.po for the core strings and <add-on id>.po for the strings of an add-on (a skin, for
 one). Only entries with a numeric id and a msgstr count, each with the English text it was made
 from as its msgid (LoadPO() takes it only while that is the English of this build).
 \param language The language add-on, resource.language.xx_yy.
 \param part "strings" for the core, or the id of the add-on.
 \param overlay [out] The translations, with their English texts.
 \return false if there is no such file.
 */
static bool LoadOverlay(const std::string& language,
                        const std::string& part,
                        std::unordered_map<uint32_t, LocStr>& overlay)
{
  const std::string file = CSpecialProtocol::TranslatePath(URIUtils::AddFileToFolder(
      LANGUAGE_OVERLAY_FOLDER, StringUtils::ToLower(language), part + ".po"));
  if (!XFILE::CFile::Exists(file))
    return false;

  std::string encoding;
  return LoadPO(file, overlay, encoding);
}

/*! \brief Loads language ids and strings to memory map `strings`.
 \param pathname The directory name, where we look for the strings file.
 \param language We load the strings for this language. Fallback language is always English.
 \param strings [out] The resulting strings map.
 \param encoding Encoding of the strings. For PO files we only use utf-8.
 \param offset An offset value to place strings from the id value.
 \param overlay With the English strings: the translations that the build brings (LoadPO()).
 \return false if no strings.po file was loaded.
 */
static bool LoadStr2Mem(const std::string& pathname_in,
                        const std::string& language,
                        std::unordered_map<uint32_t, LocStr>& strings,
                        std::string& encoding,
                        uint32_t offset = 0,
                        const std::unordered_map<uint32_t, LocStr>* overlay = nullptr)
{
  std::string pathname = CSpecialProtocol::TranslatePathConvertCase(pathname_in + language);
  if (!XFILE::CDirectory::Exists(pathname))
  {
    bool exists = false;
    std::string lang;
    // check if there's a language addon using the old language naming convention
    if (ADDON::CLanguageResource::FindLegacyLanguage(language, lang))
    {
      pathname = CSpecialProtocol::TranslatePathConvertCase(pathname_in + lang);
      exists = XFILE::CDirectory::Exists(pathname);
    }

    if (!exists)
      return false;
  }

  bool useSourceLang = StringUtils::EqualsNoCase(language, LANGUAGE_DEFAULT) ||
                       StringUtils::EqualsNoCase(language, LANGUAGE_OLD_DEFAULT);

  return LoadPO(URIUtils::AddFileToFolder(pathname, "strings.po"), strings, encoding, offset,
                useSourceLang, useSourceLang ? overlay : nullptr);
}

/*!
 \param part Hades: what the strings are of, for the translations that the build brings
 (LoadOverlay()): "strings" for the core, or the id of an add-on.
 */
static bool LoadWithFallback(const std::string& path,
                             const std::string& language,
                             std::unordered_map<uint32_t, LocStr>& strings,
                             const std::string& part)
{
  std::string encoding;
  if (!LoadStr2Mem(path, language, strings, encoding))
  {
    if (StringUtils::EqualsNoCase(language, LANGUAGE_DEFAULT)) // no fallback, nothing to do
      return false;
  }

  // load the fallback
  if (!StringUtils::EqualsNoCase(language, LANGUAGE_DEFAULT))
  {
    std::unordered_map<uint32_t, LocStr> overlay;
    const bool withOverlay = LoadOverlay(language, part, overlay);
    LoadStr2Mem(path, LANGUAGE_DEFAULT, strings, encoding, 0, withOverlay ? &overlay : nullptr);
  }

  return true;
}

/*! \brief Hades: what a language of the interface calls the others, of
 special://xbmc/system/language-names/<language>.txt: a line for each, its BCP 47 tag, a tab and its
 name.
 \param language The language add-on, resource.language.xx_yy.
 \return The names by the tag in lower case; none where the build has none for that language.
 */
static std::unordered_map<std::string, std::string> LoadLanguageNames(const std::string& language)
{
  std::unordered_map<std::string, std::string> names;
  const std::string file = CSpecialProtocol::TranslatePath(
      URIUtils::AddFileToFolder(LANGUAGE_NAMES_FOLDER, StringUtils::ToLower(language) + ".txt"));
  std::vector<uint8_t> content;
  if (!XFILE::CFile::Exists(file) || XFILE::CFile().LoadFile(file, content) <= 0)
    return names;

  for (const auto& line : StringUtils::Split(std::string(content.begin(), content.end()), '\n'))
  {
    const size_t tab = line.find('\t');
    if (tab != std::string::npos && tab > 0 && tab + 1 < line.size())
      names.try_emplace(StringUtils::ToLower(line.substr(0, tab)), line.substr(tab + 1));
  }
  CLog::Log(LOGDEBUG, "LocalizeStrings: {} names of languages from {}", names.size(), file);
  return names;
}

CLocalizeStrings::CLocalizeStrings(void) = default;

CLocalizeStrings::~CLocalizeStrings(void) = default;

bool CLocalizeStrings::Load(const std::string& strPathName, const std::string& strLanguage)
{
  std::unordered_map<uint32_t, LocStr> strings;
  if (!LoadWithFallback(strPathName, strLanguage, strings, "strings"))
    return false;

  // fill in the constant strings
  strings[20022].strTranslated = "";
  strings[20027].strTranslated = "°F";
  strings[20028].strTranslated = "K";
  strings[20029].strTranslated = "°C";
  strings[20030].strTranslated = "°Ré";
  strings[20031].strTranslated = "°Ra";
  strings[20032].strTranslated = "°Rø";
  strings[20033].strTranslated = "°De";
  strings[20034].strTranslated = "°N";

  strings[20200].strTranslated = "km/h";
  strings[20201].strTranslated = "m/min";
  strings[20202].strTranslated = "m/s";
  strings[20203].strTranslated = "ft/h";
  strings[20204].strTranslated = "ft/min";
  strings[20205].strTranslated = "ft/s";
  strings[20206].strTranslated = "mph";
  strings[20207].strTranslated = "kts";
  strings[20208].strTranslated = "Beaufort";
  strings[20209].strTranslated = "inch/s";
  strings[20210].strTranslated = "yard/s";
  strings[20211].strTranslated = "Furlong/Fortnight";

  // Hades: the build shows itself under its own name (utils/ProductName.h). The texts of the core
  // that name the program are the ones of Kodi, in whatever language was loaded, with the name
  // exchanged; and where Kodi thanks its users in the name of its makers, a skin gets the text
  // that says what this build is.
  for (const uint32_t id : KODI::PRODUCT::TEXTS_THAT_NAME_THE_PROGRAM)
  {
    const auto text = strings.find(id);
    if (text != strings.end())
      text->second.strTranslated = KODI::PRODUCT::WithOwnName(text->second.strTranslated);
  }
  if (const auto about = strings.find(KODI::PRODUCT::TEXT_ABOUT_THIS_BUILD); about != strings.end())
    strings[KODI::PRODUCT::TEXT_OF_KODIS_MAKERS].strTranslated = about->second.strTranslated;

  auto languageNames = LoadLanguageNames(strLanguage);

  std::unique_lock<CSharedSection> lock(m_stringsMutex);
  Clear();
  m_strings = std::move(strings);
  m_languageNames = std::move(languageNames);
  return true;
}

const std::string& CLocalizeStrings::Get(uint32_t dwCode) const
{
  std::shared_lock<CSharedSection> lock(m_stringsMutex);
  const auto i = m_strings.find(dwCode);
  return i == m_strings.end() ? StringUtils::Empty : i->second.strTranslated;
}

std::string CLocalizeStrings::GetLanguageName(const std::string& tag) const
{
  const std::string whole = StringUtils::ToLower(tag);
  std::shared_lock<CSharedSection> lock(m_stringsMutex);
  if (m_languageNames.empty())
    return {};

  // es-MX; and zh-Hant-SG as zh-Hant, with the rest between brackets
  for (size_t end = whole.size(); end != std::string::npos && end > 0;
       end = whole.rfind('-', end - 1))
  {
    if (const auto name = m_languageNames.find(whole.substr(0, end)); name != m_languageNames.end())
      return end == whole.size() ? name->second : name->second + " (" + tag.substr(end + 1) + ")";
  }
  return {};
}

void CLocalizeStrings::Clear()
{
  std::unique_lock<CSharedSection> lock(m_stringsMutex);
  m_strings.clear();
  m_languageNames.clear();
}

bool CLocalizeStrings::LoadAddonStrings(const std::string& path,
                                        const std::string& language,
                                        const std::string& addonId)
{
  std::unordered_map<uint32_t, LocStr> strings;
  if (!LoadWithFallback(path, language, strings, addonId))
    return false;

  std::unique_lock<CSharedSection> lock(m_addonStringsMutex);
  m_addonStrings.erase(addonId);

  return m_addonStrings.insert_or_assign(addonId, std::move(strings)).second;
}

std::string CLocalizeStrings::GetAddonString(const std::string& addonId, uint32_t code) const
{
  std::shared_lock<CSharedSection> lock(m_addonStringsMutex);
  const auto i = m_addonStrings.find(addonId);
  if (i == m_addonStrings.end())
    return StringUtils::Empty;

  const auto j = i->second.find(code);
  return j == i->second.end() ? StringUtils::Empty : j->second.strTranslated;
}

void CLocalizeStrings::ClearAddonStrings(const std::string& addonId)
{
  std::unique_lock<CSharedSection> lock(m_addonStringsMutex);
  m_addonStrings.erase(addonId);
}
