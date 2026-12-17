/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MultiProvider.h"

#include "utils/XBMCTinyXML.h"

#include <mutex>

CMultiProvider::CMultiProvider(const TiXmlNode* first, int parentID) : IListProvider(parentID)
{
  for (const TiXmlNode* content = first; content; content = content->NextSiblingElement("content"))
  {
    std::unique_ptr<IListProvider> sub{IListProvider::CreateSingle(content, parentID)};
    if (sub)
      m_providers.emplace_back(std::move(sub));
  }
}

CMultiProvider::CMultiProvider(const CMultiProvider& other) : IListProvider(other)
{
  for (const auto& provider : other.m_providers)
  {
    std::unique_ptr<IListProvider> newProvider = provider->Clone();
    if (newProvider)
      m_providers.emplace_back(std::move(newProvider));
  }
}

std::unique_ptr<IListProvider> CMultiProvider::Clone()
{
  return std::make_unique<CMultiProvider>(*this);
}

bool CMultiProvider::Update(bool forceRefresh)
{
  bool result = false;
  for (const auto& provider : m_providers)
    result |= provider->Update(forceRefresh);
  return result;
}

void CMultiProvider::Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items)
{
  std::map<item_key_type, IListProvider*> itemMap;
  std::vector<std::shared_ptr<CGUIListItem>> subItems;
  items.clear();
  for (auto const& provider : m_providers)
  {
    provider->Fetch(subItems);
    for (const auto& item : subItems)
    {
      itemMap[GetItemKey(item)] = provider.get();
      items.push_back(item);
    }
  }

  std::unique_lock lock(m_section);
  m_itemMap.swap(itemMap);
}

bool CMultiProvider::IsUpdating() const
{
  bool result = false;
  for (auto const& provider : m_providers)
    result |= provider->IsUpdating();
  return result;
}

void CMultiProvider::Reset()
{
  {
    std::unique_lock lock(m_section);
    m_itemMap.clear();
  }

  for (auto const& provider : m_providers)
    provider->Reset();
}

void CMultiProvider::FreeResources(bool immediately)
{
  for (auto const& provider : m_providers)
    provider->FreeResources(immediately);
}

bool CMultiProvider::OnClick(const std::shared_ptr<CGUIListItem>& item)
{
  IListProvider* provider{GetProvider(item)};
  return provider && provider->OnClick(item);
}

bool CMultiProvider::OnInfo(const std::shared_ptr<CGUIListItem>& item)
{
  IListProvider* provider{GetProvider(item)};
  return provider && provider->OnInfo(item);
}

bool CMultiProvider::OnContextMenu(const std::shared_ptr<CGUIListItem>& item)
{
  IListProvider* provider{GetProvider(item)};
  return provider && provider->OnContextMenu(item);
}

IListProvider* CMultiProvider::GetProvider(const std::shared_ptr<CGUIListItem>& item) const
{
  // Only to find it: what it does with the item may take any other lock
  std::unique_lock lock(m_section);
  const auto it = m_itemMap.find(GetItemKey(item));
  return it != m_itemMap.end() ? it->second : nullptr;
}

CMultiProvider::item_key_type CMultiProvider::GetItemKey(std::shared_ptr<CGUIListItem> const& item)
{
  return reinterpret_cast<item_key_type>(item.get());
}
