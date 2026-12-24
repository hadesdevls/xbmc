/*
 *  Copyright (C) 2005-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoUtils.h"

#include "ServiceBroker.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/LangCodeExpander.h"
#include "utils/LanguageTag.h"
#include "utils/StreamUtils.h"
#include "utils/StringUtils.h"

using namespace KODI::GUILIB::GUIINFO;

namespace
{
//! Hades: the name of a language in that of the interface, its English one, or an empty text. A name
//! that the user gave to a code (<languagecodes> of advancedsettings.xml) goes before any.
std::string NameOf(const KODI::UTILS::CLanguageTag& language)
{
  if (std::string code; !CLangCodeExpander::LookupUserCode(language.AsBcp47(), code))
  {
    std::string name{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetLanguageName(
        language.AsBcp47())};
    if (!name.empty())
      return name;
  }

  return language.GetEnglishName();
}
} // namespace

std::optional<std::string> CGUIInfoUtils::FormatAudioChannels(const std::string& format,
                                                              int channels)
{
  if (channels > 0)
  {
    if (format.empty())
    {
      return std::to_string(channels);
    }
    else if (StringUtils::EqualsNoCase(format, "defaultlayout"))
    {
      return StreamUtils::GetLayout(static_cast<unsigned int>(channels));
    }
  }

  return std::nullopt;
}

std::string CGUIInfoUtils::LanguageName(const std::string& text)
{
  if (text.empty())
    return {};

  const std::string name{NameOf(KODI::UTILS::CLanguageTag::Parse(text))};
  return name.empty() ? text : name;
}

std::string CGUIInfoUtils::FormatLanguage(const KODI::UTILS::CLanguageTag& language)
{
  const std::string name{NameOf(language)};
  if (!name.empty())
    return name;

  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13205); // Unknown
}
