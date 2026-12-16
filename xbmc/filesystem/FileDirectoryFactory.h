/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IFileDirectory.h"

#include <string>

class CFileItem;

namespace XFILE
{
class CFileDirectoryFactory
{
public:
  CFileDirectoryFactory(void);
  virtual ~CFileDirectoryFactory(void);
  static IFileDirectory* Create(const CURL& url, CFileItem* pItem, const std::string& strMask="");

  /*! \brief Hades: Create() for an item picked in the interface (a click), with the thread of the
   interface going on while a server is asked
   Create() opens the file (an archive, a playlist, a file of an audio decoder add-on...) to see
   whether it holds files. For a path on a server (CApplicationPlay::AsksAServer()), on the thread
   of the interface, Create() runs on a thread of its own with a copy of the item while the thread
   of the interface waits as CGUIDialogBusy::WaitDetached() does (drawing, taking input, the busy
   dialog after 100 ms, Back cancels); the copy, as Create() left it, then replaces the item. Any
   other path, or on any other thread, is asked here.
   \param item the item; changed as Create() changes it
   \param mask as for Create()
   \param[out] isFileFolder true if Create() made a directory for the item
   \return false if the user cancelled the wait: the item is unchanged and isFileFolder false
   */
  static bool CreateKeepingGuiAlive(CFileItem& item, const std::string& mask, bool& isFileFolder);
};
}
