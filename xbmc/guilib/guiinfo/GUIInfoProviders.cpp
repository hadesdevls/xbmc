/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/GUIInfoProviders.h"

#include "guilib/guiinfo/GUIInfoValue.h"
#include "guilib/guiinfo/IGUIInfoProvider.h"

#include <algorithm>
#include <utility>

using namespace KODI::GUILIB::GUIINFO;

/*!
 * The providers for one walk of the list on the calling thread. The application's thread walks
 * its own reference to the list with nothing else to do, and takes the new list after a change
 * only when it walks none: a provider may ask for another value during a walk, and so walk the
 * list again, while the outer walk goes on with its list. Any other thread holds a reference to
 * the list for the walk.
 */
class CGUIInfoProviders::CWalk
{
public:
  explicit CWalk(const CGUIInfoProviders& owner) : m_owner(owner)
  {
    if (CGUIInfoThread::IsCurrent()) [[likely]]
    {
      m_own = true;
      if (owner.m_ownWalks++ == 0 &&
          owner.m_ownCount != owner.m_publishedCount.load(std::memory_order_acquire)) [[unlikely]]
        owner.TakePublished();
      m_list = owner.m_own.get();
    }
    else
    {
      m_hold = owner.m_published.load(std::memory_order_acquire);
      m_list = m_hold.get();
    }
  }

  ~CWalk()
  {
    if (m_own)
      --m_owner.m_ownWalks;
  }

  CWalk(const CWalk&) = delete;
  CWalk& operator=(const CWalk&) = delete;

  const std::vector<IGUIInfoProvider*>& Providers() const { return m_list->providers; }

private:
  const CGUIInfoProviders& m_owner;
  std::shared_ptr<const CProviderList> m_hold;
  const CProviderList* m_list{nullptr};
  bool m_own{false};
};

CGUIInfoProviders::CGUIInfoProviders()
  : m_published(std::make_shared<const CProviderList>()), m_own(m_published.load())
{
  RegisterProvider(&m_guiControlsGUIInfo);
  RegisterProvider(
      &m_videoGUIInfo); // Note: video info provider must be registered before music info provider,
  // because of music videos having both a video info tag and a music info tag
  // and video info tag always has to be evaluated first.
  RegisterProvider(&m_musicGUIInfo);
  RegisterProvider(&m_picturesGUIInfo);
  RegisterProvider(&m_playerGUIInfo);
  RegisterProvider(&m_libraryGUIInfo);
  RegisterProvider(&m_addonsGUIInfo);
  RegisterProvider(&m_weatherGUIInfo);
  RegisterProvider(&m_gamesGUIInfo);
  RegisterProvider(&m_systemGUIInfo);
  RegisterProvider(&m_visualisationGUIInfo);
  RegisterProvider(&m_skinGUIInfo);
}

CGUIInfoProviders::~CGUIInfoProviders()
{
  UnregisterProvider(&m_skinGUIInfo);
  UnregisterProvider(&m_visualisationGUIInfo);
  UnregisterProvider(&m_systemGUIInfo);
  UnregisterProvider(&m_gamesGUIInfo);
  UnregisterProvider(&m_weatherGUIInfo);
  UnregisterProvider(&m_addonsGUIInfo);
  UnregisterProvider(&m_libraryGUIInfo);
  UnregisterProvider(&m_playerGUIInfo);
  UnregisterProvider(&m_picturesGUIInfo);
  UnregisterProvider(&m_musicGUIInfo);
  UnregisterProvider(&m_videoGUIInfo);
  UnregisterProvider(&m_guiControlsGUIInfo);
}

void CGUIInfoProviders::RegisterProvider(IGUIInfoProvider* provider, bool bAppend /* = true */)
{
  Register(provider, nullptr, bAppend);
}

void CGUIInfoProviders::RegisterProvider(std::shared_ptr<IGUIInfoProvider> provider,
                                         bool bAppend /* = true */)
{
  IGUIInfoProvider* const registered = provider.get();
  Register(registered, std::move(provider), bAppend);
}

void CGUIInfoProviders::Register(IGUIInfoProvider* provider,
                                 std::shared_ptr<IGUIInfoProvider> owner,
                                 bool bAppend)
{
  std::shared_ptr<const CProviderList> previous; // let go of after the lock
  std::unique_lock lock(m_changeMutex);
  previous = m_published.load(std::memory_order_relaxed);
  if (std::ranges::find(previous->providers, provider) != previous->providers.end())
    return;

  auto list = std::make_shared<CProviderList>(*previous);
  if (bAppend)
    list->providers.emplace_back(provider);
  else
    list->providers.insert(list->providers.begin(), provider);
  if (owner)
    list->owners.emplace_back(std::move(owner));
  Publish(std::move(list));
}

void CGUIInfoProviders::UnregisterProvider(const IGUIInfoProvider* provider)
{
  std::shared_ptr<const CProviderList> previous; // let go of after the lock
  std::unique_lock lock(m_changeMutex);
  previous = m_published.load(std::memory_order_relaxed);
  const auto it = std::ranges::find(previous->providers, provider);
  if (it == previous->providers.end())
    return;

  auto list = std::make_shared<CProviderList>(*previous);
  list->providers.erase(list->providers.begin() + (it - previous->providers.begin()));
  std::erase_if(list->owners, [provider](const auto& owner) { return owner.get() == provider; });
  Publish(std::move(list));
}

void CGUIInfoProviders::Publish(std::shared_ptr<const CProviderList> list)
{
  m_published.store(std::move(list), std::memory_order_release);
  // after the list: the application's thread that reads this count takes this list or a newer one
  m_publishedCount.fetch_add(1, std::memory_order_release);
}

void CGUIInfoProviders::TakePublished() const
{
  m_ownCount = m_publishedCount.load(std::memory_order_acquire);
  m_own = m_published.load(std::memory_order_acquire);
}

bool CGUIInfoProviders::InitCurrentItem(CFileItem* item) const
{
  bool bReturn = false;

  const CWalk walk(*this);
  for (const auto& provider : walk.Providers())
  {
    bReturn = provider->InitCurrentItem(item);
  }
  return bReturn;
}

bool CGUIInfoProviders::GetLabel(std::string& value,
                                 const CFileItem* item,
                                 int contextWindow,
                                 const CGUIInfo& info,
                                 std::string* fallback) const
{
  const CWalk walk(*this);
  for (const auto& provider : walk.Providers())
  {
    if (provider->GetLabel(value, item, contextWindow, info, fallback))
      return true;
  }
  for (const auto& provider : walk.Providers())
  {
    if (provider->GetFallbackLabel(value, item, contextWindow, info, fallback))
      return true;
  }
  return false;
}

bool CGUIInfoProviders::GetInt(int& value,
                               const CGUIListItem* item,
                               int contextWindow,
                               const CGUIInfo& info) const
{
  const CWalk walk(*this);
  for (const auto& provider : walk.Providers())
  {
    if (provider->GetInt(value, item, contextWindow, info))
      return true;
  }
  return false;
}

bool CGUIInfoProviders::GetBool(bool& value,
                                const CGUIListItem* item,
                                int contextWindow,
                                const CGUIInfo& info) const
{
  const CWalk walk(*this);
  for (const auto& provider : walk.Providers())
  {
    if (provider->GetBool(value, item, contextWindow, info))
      return true;
  }
  return false;
}

void CGUIInfoProviders::UpdateAVInfo(const AudioStreamInfo& audioInfo,
                                     const VideoStreamInfo& videoInfo,
                                     const SubtitleStreamInfo& subtitleInfo) const
{
  const CWalk walk(*this);
  for (const auto& provider : walk.Providers())
  {
    provider->UpdateAVInfo(audioInfo, videoInfo, subtitleInfo);
  }
}
