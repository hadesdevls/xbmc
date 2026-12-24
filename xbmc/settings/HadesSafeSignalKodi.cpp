/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesSafeSignalKodi.h"

#include "HadesSafeSignal.h"
#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/SmallFile.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML.h"
#include "utils/log.h"

#include <cstring>

#include <unistd.h>

namespace KODI::SETTINGS::SAFE_SIGNAL
{
namespace
{
constexpr const char* BEFORE = "hades-signal-before-safe.txt";
constexpr const char* SEEN = "special://profile/hades-signal-seen.txt";

//! Somebody went back from the safe picture, or kept it: a profile that is loaded later is not given it
bool g_over = false;

std::string Before()
{
  return std::string("special://profile/") + BEFORE;
}

//! Whole or not at all
bool Write(const std::string& path, const KeptAll& all)
{
  const std::string text = Text(all), next = path + ".new";
  {
    XFILE::CFile file;
    if (!file.OpenForWrite(next, true) || file.Write(text.data(), text.size()) != static_cast<ssize_t>(text.size()))
      return false;
    file.Flush();
  }
  return XFILE::CFile::Rename(next, path);
}

std::optional<KeptAll> Read(const std::string& path)
{
  return Parse(UTILS::ReadSmallFile(path, MOST_BYTES));
}

std::shared_ptr<CSettings> Kodi()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

std::shared_ptr<CSetting> Setting(std::string_view id)
{
  const auto settings = Kodi();
  return settings ? settings->GetSetting(std::string(id)) : nullptr;
}

KeptAll Now()
{
  KeptAll all;
  for (const Value& one : VALUES)
    if (const auto setting = Setting(one.id))
      all.push_back({std::string(one.id), setting->IsDefault() ? std::nullopt : std::optional(setting->ToString())});
  return all;
}

bool Has(const CSetting& setting, const Kept& kept)
{
  return kept.value ? setting.ToString() == *kept.value : setting.IsDefault();
}

void Give(CSetting& setting, const Kept& kept)
{
  if (kept.value)
    setting.FromString(*kept.value);
  else
    setting.Reset();
}

TiXmlElement* Find(TiXmlElement* settings, std::string_view id)
{
  for (auto* one = settings->FirstChildElement("setting"); one; one = one->NextSiblingElement("setting"))
    if (const char* name = one->Attribute("id"); name && name == id)
      return one;
  return nullptr;
}
} // namespace

bool AtLoad(TiXmlElement* settings, const std::string& file)
{
  // (once for a start of Kodi, for every profile that it loads until somebody has said what is to be done with it)
  static const bool asked = unlink(ASKED) == 0;
  if (!asked || g_over || !settings)
    return false;
  const std::string before = URIUtils::AddFileToFolder(URIUtils::GetDirectory(file), BEFORE);
  KeptAll all;
  for (const Value& one : VALUES)
  {
    const TiXmlElement* there = Find(settings, one.id);
    const char* standard = there ? there->Attribute("default") : nullptr;
    const char* text = there ? there->GetText() : nullptr;
    all.push_back({std::string(one.id), !there || (standard && std::strcmp(standard, "true") == 0)
                                            ? std::nullopt
                                            : std::optional<std::string>(text ? text : "")});
  }
  // (asked for twice: what there was before the first time is what counts)
  if (!Read(before) && !Write(before, all))
  {
    CLog::Log(LOGERROR, "Safe picture: what the settings have could not be kept in {}, so they stay", before);
    return false;
  }
  for (const Value& one : VALUES)
  {
    TiXmlElement* there = Find(settings, one.id);
    if (!there)
    {
      there = new TiXmlElement("setting");
      there->SetAttribute("id", std::string(one.id));
      settings->LinkEndChild(there);
    }
    there->Clear();
    there->RemoveAttribute("default");
    if (!one.value.empty())
      there->LinkEndChild(new TiXmlText(std::string(one.value)));
  }
  CLog::Log(LOGINFO, "Safe picture: asked for from a phone before Kodi started; what there was is kept in {}", before);
  return true;
}

bool On()
{
  return XFILE::CFile::Exists(Before(), false);
}

int Put()
{
  if (!Read(Before()) && !Write(Before(), Now()))
  {
    CLog::Log(LOGERROR, "Safe picture: what the settings have could not be kept, so they stay");
    return -1;
  }
  const CDisplaySettings::CConfirmedChange confirmed;
  int others = 0;
  for (const Value& one : VALUES)
    if (const auto setting = Setting(one.id); setting && setting->ToString() != one.value)
    {
      setting->FromString(std::string(one.value));
      ++others;
    }
  if (Kodi())
    Kodi()->Save();
  return others;
}

void PutBack()
{
  const auto all = Read(Before());
  if (!all)
    return;
  const CDisplaySettings::CConfirmedChange confirmed;
  // (the other way round: the mode first, and then what is sent in it)
  for (auto one = all->rbegin(); one != all->rend(); ++one)
  {
    const auto setting = Setting(one->id);
    if (setting && setting->ToString() == SAFE_SIGNAL::Find(one->id)->value)
      Give(*setting, *one);
  }
  if (Kodi())
    Kodi()->Save();
}

void Forget()
{
  g_over = true;
  XFILE::CFile::Delete(Before());
}

std::string Signal()
{
  return Text(Now());
}

void Seen()
{
  const KeptAll now = Now();
  const auto before = Read(SEEN);
  if ((!before || *before != now) && !On() && !Write(SEEN, now))
    CLog::Log(LOGWARNING, "Safe picture: the signal that was seen could not be noted in {}", SEEN);
}

std::optional<int64_t> SeenAnother()
{
  const auto all = Read(SEEN);
  if (!all)
    return std::nullopt;
  bool another = false;
  for (const Kept& one : *all)
    if (const auto setting = Setting(one.id); setting && !Has(*setting, one))
      another = true;
  struct __stat64 info{};
  if (!another || XFILE::CFile::Stat(SEEN, &info) != 0)
    return std::nullopt;
  return static_cast<int64_t>(info.st_mtime);
}

bool PutSeen()
{
  const auto all = Read(SEEN);
  if (!all)
    return false;
  const CDisplaySettings::CConfirmedChange confirmed;
  for (auto one = all->rbegin(); one != all->rend(); ++one)
    if (const auto setting = Setting(one->id); setting && !Has(*setting, *one))
      Give(*setting, *one);
  // (the safe picture is over with it)
  Forget();
  if (Kodi())
    Kodi()->Save();
  return true;
}

} // namespace KODI::SETTINGS::SAFE_SIGNAL
