/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IDirectory.h"
#include "MediaSource.h"
#include "threads/IRunnable.h"

#include <memory>
#include <string>

namespace XFILE
{

  /*!
  \ingroup windows
  \brief Get access to shares and it's directories.
  */
  class CVirtualDirectory : public IDirectory
  {
  public:
    CVirtualDirectory(void);
    ~CVirtualDirectory(void) override;
    bool GetDirectory(const CURL& url, CFileItemList &items) override;
    void CancelDirectory() override;
    bool GetDirectory(const CURL& url, CFileItemList &items, bool bUseFileDirectories, bool keepImpl);

    //! Hades: what GetDirectoryKeepingGuiAlive() made of a listing
    enum class ListingResult
    {
      LISTED, //!< GetDirectory() returned true
      FAILED, //!< GetDirectory() returned false
      CANCELLED, //!< the user cancelled the wait
    };

    /*! \brief Hades: GetDirectory(url, items, bUseFileDirectories, keepImpl) on a thread of its own
     while the calling thread waits with the busy dialog
     Kodi lists on a thread while the thread of the interface waits with the busy dialog
     (CGetDirectoryItems, CGUIDialogBusy::Wait()). After a cancel (Back), Wait() waits for that
     thread as well, with the busy dialog up and Back doing nothing, until GetDirectory() returns:
     for a server that does not answer, up to the timeout of its client. For a path on a server
     (CApplicationPlay::AsksAServer()), on the thread of the interface, the listing is made with a
     copy of this directory (its sources, mask, flags and kept implementation) into a list of its
     own, as CGUIDialogBusy::WaitDetached() does: a cancel returns at once, and the listing is left
     to end on its thread, its result unused. Any other path, or any other thread, is listed as
     Kodi does.
     \param items filled as GetDirectory() fills it; as it was if the wait is cancelled
     */
    ListingResult GetDirectoryKeepingGuiAlive(const CURL& url,
                                              CFileItemList& items,
                                              bool bUseFileDirectories,
                                              bool keepImpl);
    void SetSources(const std::vector<CMediaSource>& sources);
    inline unsigned int GetNumberOfSources() { return static_cast<uint32_t>(m_sources.size()); }

    bool IsSource(const std::string& strPath,
                  std::vector<CMediaSource>* sources = NULL,
                  std::string* name = NULL) const;
    bool IsInSource(const std::string& strPath) const;

    inline const CMediaSource& operator[](const int index) const { return m_sources[index]; }

    inline CMediaSource& operator[](const int index) { return m_sources[index]; }

    void GetSources(std::vector<CMediaSource>& sources) const;

    void AllowNonLocalSources(bool allow) { m_allowNonLocalSources = allow; }

    std::shared_ptr<IDirectory> GetDirImpl() { return m_pDir; }
    void ReleaseDirImpl() { m_pDir.reset(); }

  protected:
    void CacheThumbs(CFileItemList &items);

    std::vector<CMediaSource> m_sources;
    bool m_allowNonLocalSources;
    std::shared_ptr<IDirectory> m_pDir;
  };

  class CGetDirectoryItems final : public IRunnable
  {
  public:
    CGetDirectoryItems(
        CVirtualDirectory& dir, const CURL& url, CFileItemList& items, bool useDir, bool keepImpl)
      : m_dir(dir),
        m_url(url),
        m_items(items),
        m_useDir(useDir),
        m_keepImpl(keepImpl)
    {
    }

    void Run() override { m_result = m_dir.GetDirectory(m_url, m_items, m_useDir, m_keepImpl); }
    void Cancel() override { m_dir.CancelDirectory(); }

    bool GetResult() const { return m_result; }

  private:
    CVirtualDirectory& m_dir;
    const CURL& m_url;
    CFileItemList& m_items;
    bool m_useDir{false};
    bool m_result{false};
    bool m_keepImpl{false};
  };
}
