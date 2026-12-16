/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DiscSoftTelecine.h"
#include "FileItem.h"

#include <chrono>
#include <memory>
#include <string>

/*!
 * \brief (Hades) Reads the first video of the titles of a DVD, with a navigator of its own, to tell
 *        which ones are films with soft telecine (DiscSoftTelecine.h)
 *
 * Started when the player's navigator has opened the disc, on a second navigator on the same image
 * or folder (nothing is shared with the first one: not the virtual machine, not the reads). It
 * takes the titles of at least two minutes, the longest twelve, and plays each from its start,
 * one after the other, until the cadence is known or a limit is reached. The player asks, when a
 * title starts, what was found for it, and waits a little if that title is being read now.
 *
 * The reading runs on a thread that nobody waits for (KODI::DISC::RunDetached()): Stop() returns
 * at once, also where a read of the image hangs (a share of the network that went away), and the
 * thread ends on its own with what it owns. Not started for a disc in a drive, nor for an image or
 * a folder on one (CDVDInputStreamNavigator::Open()): a second reader would move the head of the
 * drive against the player's. Only for an image on this system or on a share of SMB, and a folder
 * on this system: reads that can be left when Kodi closes (StopAll()), or that the SMB client waits
 * for itself.
 */
class CDiscSoftTelecineScan
{
public:
  using State = KODI::DISC::CScanResults::State;

  //! \param fields (Hades) also tell which titles are films in the fields of interlaced video
  //!        (FieldCadence.h): their video is decoded at their start and at three points
  CDiscSoftTelecineScan(const CFileItem& item, std::string path, bool image, bool fields = false);
  ~CDiscSoftTelecineScan();

  void Start();
  //! \brief The disc is closed, or the player ends: the thread is told to stop, and not waited for
  void Stop();

  /*!
   * \brief Kodi closes (CApplication::Stop(), before the clients of SMB and NFS, the libraries and
   *        the log go away): every scan stops and none starts; those that run are waited for up to
   *        2 s, and those closing what they read with up to 1 s more. One still in a read of the
   *        disc, or in the close of what it read with, that does not come back is left, and parks
   *        for good when it does: it touches nothing of Kodi from then on
   *        (KODI::DISC::StopAllScans()). Where no scan runs, at once.
   */
  static void StopAll();

  /*!
   * \brief What was found for a title
   * \param title the number of the title as libdvdnav counts them
   * \param wait how long to wait, at the most, if the title has not been read yet but will be
   */
  State Get(int title,
            std::chrono::milliseconds wait,
            KODI::DISC::FilmFields* fields = nullptr)
  {
    return m_results->Get(title, wait, fields);
  }

private:
  //! The reading, on its own thread, with copies of what it needs
  static void Run(const CFileItem& item,
                  const std::string& path,
                  bool image,
                  bool fields,
                  KODI::DISC::CScanResults& results);

  CFileItem m_item;
  std::string m_path;
  bool m_image;
  bool m_fields;
  bool m_started = false;
  std::shared_ptr<KODI::DISC::CScanResults> m_results;
};
