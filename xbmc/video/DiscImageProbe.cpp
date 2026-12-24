/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscImageProbe.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "jobs/JobManager.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "utils/DiscsUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

#include <map>
#include <mutex>
#include <utility>

using namespace KODI::VIDEO;

namespace
{
constexpr size_t MAX_ANSWERS{1000};

std::optional<bool> ProbeImage(const std::string& path)
{
  if (::UTILS::DISCS::IsBlurayDiscImage(path))
    return true;
  // An image that isn't there now, as when its server is off, may be a Blu-ray
  if (!XFILE::CFile::Exists(path, false))
    return std::nullopt;
  return false;
}

// An image an add-on or the internet serves isn't read for a menu. Asking can look a name up, so it
// is the job's to do.
bool IsReadForMenu(const std::string& path)
{
  return !URIUtils::IsPlugin(path) && (!URIUtils::IsRemote(path) || URIUtils::IsOnLAN(path));
}

struct Answer
{
  CEvent done{true}; // stays set, as several may wait for it
  std::optional<bool> isBluray;
};
} // namespace

struct CDiscImageProbe::Answers
{
  CCriticalSection section;
  std::map<std::string, std::shared_ptr<Answer>, std::less<>> images;
};

CDiscImageProbe::CDiscImageProbe(Probe probe)
  : m_probe(std::move(probe)),
    m_answers(std::make_shared<Answers>())
{
}

CDiscImageProbe::~CDiscImageProbe() = default;

CDiscImageProbe& CDiscImageProbe::GetInstance()
{
  static CDiscImageProbe instance{ProbeImage};
  return instance;
}

bool CDiscImageProbe::IsBluray(const CFileItem& item, std::chrono::milliseconds wait)
{
  const std::string& path{item.GetDynPath()};
  if (!URIUtils::IsDiscImage(path))
    return false;

  const std::string key{StringUtils::Format("{}|{}|{}", path, item.GetSize(),
                                            item.GetDateTime().GetAsDBDateTime())};

  std::shared_ptr<Answer> answer;
  bool isNew{false};
  {
    std::unique_lock lock(m_answers->section);
    if (const auto it{m_answers->images.find(key)}; it != m_answers->images.end())
      answer = it->second;
    else
    {
      if (m_answers->images.size() >= MAX_ANSWERS)
        m_answers->images.clear();
      answer = std::make_shared<Answer>();
      m_answers->images.emplace(key, answer);
      isNew = true;
    }
  }

  if (isNew)
  {
    CServiceBroker::GetJobManager()->Submit(
        [answers = m_answers, probe = m_probe, answer, key, path]
        {
          answer->isBluray = IsReadForMenu(path) ? probe(path) : false;
          if (!answer->isBluray)
          {
            // Ask again next time
            std::unique_lock lock(answers->section);
            if (const auto it{answers->images.find(key)};
                it != answers->images.end() && it->second == answer)
              answers->images.erase(it);
          }
          answer->done.Set();
        },
        CJob::PRIORITY_DEDICATED);
  }

  return answer->done.Wait(wait) && answer->isBluray.value_or(false);
}
