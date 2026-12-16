/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IFileDirectory.h"
#include "XBDateTime.h"
#include "threads/CriticalSection.h"

#include <map>
#include <string>

class CFileItemList;

namespace XFILE
{
  class CRSSDirectory : public IFileDirectory
  {
  public:
    CRSSDirectory();
    ~CRSSDirectory() override;
    bool GetDirectory(const CURL& url, CFileItemList &items) override;
    bool Exists(const CURL& url) override;
    bool AllowAll() const override { return true; }
    bool ContainsFiles(const CURL& url) override;
    CacheType GetCacheType(const CURL& url) const override { return CacheType::ONCE; }

    /*! \brief Hades: the listing of a feed as GetDirectory() made it last, if that is still fresh
     (within the time to live the feed gives), without asking its server
     \return false if there is none
     */
    static bool GetCachedDirectory(const CURL& url, CFileItemList& items);

  protected:
    // key is path, value is cache invalidation date
    static std::map<std::string,CDateTime> m_cache;
    static CCriticalSection m_section;
  };
}

