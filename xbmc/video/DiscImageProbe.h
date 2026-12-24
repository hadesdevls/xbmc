/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class CFileItem;

namespace KODI::VIDEO
{
/*!
 \brief Hades: tells whether a disc image is a Blu-ray while a menu opens.

 Only its volume says so, and reading that takes as long as the place holding the image takes to
 answer: seconds, where a disk has to spin up first. So the image is read by a job, the menu waits
 for it no longer than nobody would notice, and what the job finds is kept for the menus after it.
 */
class CDiscImageProbe
{
public:
  /*! \brief How long a menu may wait, long enough for a local disk and for a server on the LAN */
  static constexpr std::chrono::milliseconds MENU_WAIT{150};

  /*! \brief Whether the image at the path is a Blu-ray, nothing where it couldn't be read */
  using Probe = std::function<std::optional<bool>(const std::string& path)>;

  explicit CDiscImageProbe(Probe probe);
  ~CDiscImageProbe();

  static CDiscImageProbe& GetInstance();

  /*!
   \brief Whether the item is known to be the image of a Blu-ray
   \param item the item, whose image is read once per session while its size and date stay
   \param wait how long to wait where the image is still to be read
   \return true if it is, false if it isn't, isn't known in time, or is served by an add-on or the
   internet, whose images aren't read for a menu
   */
  bool IsBluray(const CFileItem& item, std::chrono::milliseconds wait = MENU_WAIT);

private:
  struct Answers;

  Probe m_probe;
  std::shared_ptr<Answers> m_answers;
};
} // namespace KODI::VIDEO
