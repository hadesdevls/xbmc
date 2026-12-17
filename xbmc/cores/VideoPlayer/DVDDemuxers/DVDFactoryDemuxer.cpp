/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDFactoryDemuxer.h"

#include "DVDDemuxBXA.h"
#include "DVDDemuxCDDA.h"
#include "DVDDemuxClient.h"
#include "DVDDemuxFFmpeg.h"
#include "DVDInputStreams/DVDInputStream.h"
#include "DemuxMultiSource.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#ifdef HAVE_LIBBLURAY
#include "DVDDemuxBluray3D.h"
#include "DVDInputStreams/DVDInputStreamBluray.h"
#include "cores/VideoPlayer/MultiviewChoice.h"
#endif

CDVDDemux* CDVDFactoryDemuxer::CreateDemuxer(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                             bool fileinfo,
                                             std::function<bool()> cancel)
{
  if (!pInputStream)
    return NULL;

  // Try to open the AirTunes demuxer
  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_FILE) && pInputStream->GetContent().compare("audio/x-xbmc-pcm") == 0 )
  {
    // audio/x-xbmc-pcm this is the used codec for AirTunes
    // (apples audio only streaming)
    std::unique_ptr<CDVDDemuxBXA> demuxer(new CDVDDemuxBXA());
    if(demuxer->Open(pInputStream))
      return demuxer.release();
    else
      return NULL;
  }

  // Try to open CDDA demuxer
  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_FILE) && pInputStream->GetContent().compare("application/octet-stream") == 0)
  {
    std::string filename = pInputStream->GetFileName();
    if (filename.substr(0, 7) == "cdda://")
    {
      CLog::Log(LOGDEBUG, "DVDFactoryDemuxer: Stream is probably CD audio. Creating CDDA demuxer.");

      std::unique_ptr<CDVDDemuxCDDA> demuxer(new CDVDDemuxCDDA());
      if (demuxer->Open(pInputStream))
      {
        return demuxer.release();
      }
    }
  }

  // Input stream handles demuxing
  if (pInputStream->GetIDemux())
  {
    std::unique_ptr<CDVDDemuxClient> demuxer(new CDVDDemuxClient());
    if(demuxer->Open(pInputStream))
      return demuxer.release();
    else
      return nullptr;
  }

  // Try to open the MultiFiles demuxer
  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_MULTIFILES))
  {
    std::unique_ptr<CDemuxMultiSource> demuxer(new CDemuxMultiSource());
    if (demuxer->Open(pInputStream))
      return demuxer.release();
    else
      return NULL;
  }

#ifdef HAVE_LIBBLURAY
  // A 3D Blu-ray keeps its second eye in a clip of its own, which needs demuxing alongside
  // the one libbluray plays. Not worth it when only gathering stream details, or when the
  // user has asked for 2D.
  if (!fileinfo && pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
  {
    const auto bluray{std::dynamic_pointer_cast<CDVDInputStreamBluray>(pInputStream)};

    // Hades: where the second view of a disc is wanted (KODI::MULTIVIEW::DiscWanted(), as it was
    // decided when the disc was opened, which is also what the disc was told of the player:
    // the setting for the two views, the display, the decoder, and the playback mode that was
    // asked here) and the disc declares 3D content. Every other disc gets the demuxer below, as
    // it always did.
    if (bluray && KODI::MULTIVIEW::DiscSecondView(bluray->IsSecondViewWanted(),
                                                  bluray->IsStereoscopicDisc(), fileinfo))
    {
      CLog::Log(LOGINFO, "DVDFactoryDemuxer: the disc declares 3D content: it is read by the "
                         "demuxer that reads the second view too");

      std::unique_ptr<CDVDDemuxBluray3D> demuxer(new CDVDDemuxBluray3D());
      if (demuxer->Open(pInputStream))
        return demuxer.release();

      // Hades: that demuxer does not open in two cases only. The base view did not open: that
      // is the demuxer below on the same input, which has been read by now. A second try
      // would start wherever the first one left the disc, so there is none, and the answer is
      // the one that the demuxer below gives when it does not open. Or this build has no
      // decoder of both views (it had one when the disc was opened): nothing was read of the
      // disc then, and it goes to the demuxer below as every disc does.
      if (demuxer->HasReadInput())
      {
        // (not an error by itself: while a disc is navigated an open that fails is routine,
        // and the demuxer of the base view says why it failed)
        CLog::Log(LOGINFO, "DVDFactoryDemuxer: the base view of the disc could not be opened");
        return nullptr;
      }
      CLog::Log(LOGWARNING, "DVDFactoryDemuxer: no decoder of both views; the disc is read as "
                            "one without a second view");
    }
  }
#endif

  std::unique_ptr<CDVDDemuxFFmpeg> demuxer(new CDVDDemuxFFmpeg());
  demuxer->SetCancelCheck(std::move(cancel));
  if (demuxer->Open(pInputStream, fileinfo))
    return demuxer.release();
  else
    return NULL;
}

