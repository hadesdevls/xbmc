/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <string>

class CMusicDatabase;
class CVideoDatabase;
class CViewDatabase;

/*!
 * \brief Hades: which URL to list the relative symlinks of an NFS folder under
 *
 * They were listed under the URL of their target, with the address of the server and the port
 * (nfs://192.168.1.5:2049/export//folder/target/), and what was scanned, watched or arranged was
 * stored under it. Under another path it would be found again as new, without what is known of it.
 * So a link goes on under the URL of its target where the libraries or the kept views know it by
 * that one, at least as well as by its own path. One object serves one listing.
 */
class CNfsLinkPaths
{
public:
  CNfsLinkPaths();
  ~CNfsLinkPaths();

  /*!
   * \param target the URL of the link's target, as links were listed; that of a folder ends in a
   * slash, as own does
   * \param own the path of the link itself
   * \return true to list the link under target
   */
  bool KeepsTarget(const std::string& target, const std::string& own);

private:
  int Known(const std::string& path) const;

  bool m_open{false};
  bool m_anyTarget{false}; // a URL of this server with its port is stored
  std::unique_ptr<CVideoDatabase> m_video;
  std::unique_ptr<CMusicDatabase> m_music;
  std::unique_ptr<CViewDatabase> m_view;
};
