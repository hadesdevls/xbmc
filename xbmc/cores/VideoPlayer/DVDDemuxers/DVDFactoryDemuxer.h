/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <functional>
#include <memory>

class CDVDDemux;
class CDVDInputStream;

class CDVDFactoryDemuxer
{
public:
  /*!
   * \brief Creates the demuxer of an input stream and opens it.
   * \param fileinfo only stream details or a picture are wanted, not playback
   * \param cancel Hades: asked with every read of the input of the demuxer of a file (the one
   *        of libavformat), which stops when it answers true (CDVDDemuxFFmpeg::SetCancelCheck());
   *        the other demuxers do not look at it
   */
  static CDVDDemux* CreateDemuxer(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                  bool fileinfo = false,
                                  std::function<bool()> cancel = {});
};
