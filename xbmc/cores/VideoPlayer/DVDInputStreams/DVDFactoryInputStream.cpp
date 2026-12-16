/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDFactoryInputStream.h"

#include "DVDInputStream.h"
#include "network/NetworkFileItemClassify.h"
#ifdef HAVE_LIBBLURAY
#include "DVDInputStreamBluray.h"
#endif
#include "DVDInputStreamFFmpeg.h"
#include "DVDInputStreamFile.h"
#include "DVDInputStreamNavigator.h"
#include "FileItem.h"
#include "InputStreamAddon.h"
#include "InputStreamMultiSource.h"
#include "InputStreamPVRChannel.h"
#include "InputStreamPVRRecording.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "cores/VideoPlayer/Interface/InputStreamConstants.h"
#include "filesystem/CredentialOrigin.h"
#include "filesystem/CurlFile.h"
#include "filesystem/HttpSourceMemory.h"
#include "filesystem/IFileTypes.h"
#include "storage/MediaManager.h"
#include "utils/FileUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"

#include <chrono>
#include <memory>

using namespace KODI;
using namespace std::chrono_literals;

std::shared_ptr<CDVDInputStream> CDVDFactoryInputStream::CreateInputStream(IVideoPlayer* pPlayer, const CFileItem &fileitem, bool scanforextaudio)
{
  using namespace ADDON;

  const std::string& file = fileitem.GetDynPath();
  if (scanforextaudio)
  {
    // find any available external audio tracks
    std::vector<std::string> filenames;
    filenames.push_back(file);
    CUtil::ScanForExternalAudio(file, filenames,
                                fileitem.HasVideoInfoTag() ? fileitem.GetVideoInfoTag() : nullptr);
    if (filenames.size() >= 2)
    {
      return CreateInputStream(pPlayer, fileitem, filenames);
    }
  }

  std::vector<AddonInfoPtr> addonInfos;
  CServiceBroker::GetAddonMgr().GetAddonInfos(addonInfos, true /*enabled only*/,
                                              AddonType::INPUTSTREAM);
  for (const auto& addonInfo : addonInfos)
  {
    if (CInputStreamAddon::Supports(addonInfo, fileitem))
    {
      // Used to inform input stream about special identifier;
      const std::string instanceId =
          fileitem.GetProperty(STREAM_PROPERTY_INPUTSTREAM_INSTANCE_ID).asString();

      return std::make_shared<CInputStreamAddon>(addonInfo, pPlayer, fileitem, instanceId);
    }
  }

  if (fileitem.GetProperty(STREAM_PROPERTY_INPUTSTREAM).asString() ==
      STREAM_PROPERTY_VALUE_INPUTSTREAMFFMPEG)
    return std::make_shared<CDVDInputStreamFFmpeg>(fileitem);

  if (fileitem.IsDiscImage())
  {
#ifdef HAVE_LIBBLURAY
    CURL url("udf://");
    url.SetHostName(file);
    url.SetFileName("BDMV/index.bdmv");
    if (CFileUtils::Exists(url.Get()))
      return std::make_shared<CDVDInputStreamBluray>(pPlayer, fileitem);
    url.SetHostName(file);
    url.SetFileName("BDMV/INDEX.BDM");
    if (CFileUtils::Exists(url.Get()))
      return std::make_shared<CDVDInputStreamBluray>(pPlayer, fileitem);
#endif

    return std::make_shared<CDVDInputStreamNavigator>(pPlayer, fileitem);
  }

#ifdef HAS_OPTICAL_DRIVE
  if (file.compare(CServiceBroker::GetMediaManager().TranslateDevicePath("")) == 0)
  {
#ifdef HAVE_LIBBLURAY
    if (CFileUtils::Exists(URIUtils::AddFileToFolder(file, "BDMV", "index.bdmv")) ||
        CFileUtils::Exists(URIUtils::AddFileToFolder(file, "BDMV", "INDEX.BDM")))
      return std::make_shared<CDVDInputStreamBluray>(pPlayer, fileitem);
#endif

    return std::make_shared<CDVDInputStreamNavigator>(pPlayer, fileitem);
  }
#endif

  if (VIDEO::IsDVDFile(fileitem, false, true))
    return std::make_shared<CDVDInputStreamNavigator>(pPlayer, fileitem);
  else if (URIUtils::IsPVRChannel(file))
    return std::make_shared<CInputStreamPVRChannel>(fileitem);
  else if (URIUtils::IsPVRRecording(file))
    return std::make_shared<CInputStreamPVRRecording>(fileitem);
#ifdef HAVE_LIBBLURAY
  else if (fileitem.IsType(".bdmv") || fileitem.IsType(".mpls")
          || fileitem.IsType(".bdm") || fileitem.IsType(".mpl")
          || StringUtils::StartsWithNoCase(file, "bluray:"))
    return std::make_shared<CDVDInputStreamBluray>(pPlayer, fileitem);
#endif
  else if (StringUtils::StartsWithNoCase(file, "rtp://") ||
           StringUtils::StartsWithNoCase(file, "rtsp://") ||
           StringUtils::StartsWithNoCase(file, "rtsps://") ||
           StringUtils::StartsWithNoCase(file, "satip://") ||
           StringUtils::StartsWithNoCase(file, "sdp://") ||
           StringUtils::StartsWithNoCase(file, "udp://") ||
           StringUtils::StartsWithNoCase(file, "tcp://") ||
           StringUtils::StartsWithNoCase(file, "mms://") ||
           StringUtils::StartsWithNoCase(file, "mmst://") ||
           StringUtils::StartsWithNoCase(file, "mmsh://") ||
           StringUtils::StartsWithNoCase(file, "rtmp://") ||
           StringUtils::StartsWithNoCase(file, "rtmpt://") ||
           StringUtils::StartsWithNoCase(file, "rtmpe://") ||
           StringUtils::StartsWithNoCase(file, "rtmpte://") ||
           StringUtils::StartsWithNoCase(file, "rtmps://"))
  {
    return std::make_shared<CDVDInputStreamFFmpeg>(fileitem);
  }

  CFileItem finalFileitem(fileitem);

  if (NETWORK::IsInternetStream(finalFileitem))
  {
    if (finalFileitem.ContentLookup())
    {
      CURL origUrl(finalFileitem.GetDynURL());
      // Hades: where the address leads was asked a moment ago (CApplicationPlay asks an address
      // that says nothing of what it is): not asked again, which was one more request to the
      // add-on's resolver and one more transfer from the CDN, for a source that may allow one;
      // asked with the same credentials (another session's address may lead elsewhere)
      if (const auto resolved = XFILE::CHttpSourceMemory::FindByOrigin(
              finalFileitem.GetDynPath(), 30s, XFILE::CREDENTIALS::FingerprintOf(origUrl));
          resolved.has_value())
      {
        CURL finalUrl(resolved->target);
        // (its credentials only on the same server)
        XFILE::CREDENTIALS::CarryOver(origUrl, finalUrl);
        finalFileitem.SetDynPath(finalUrl.Get());
        if (finalFileitem.GetMimeType().empty() && !resolved->mimeType.empty())
          finalFileitem.SetMimeType(resolved->mimeType);
        if (resolved->target == resolved->origin)
          CLog::Log(LOGINFO,
                    "CDVDFactoryInputStream - {} was reached as it is a moment ago (no redirect): "
                    "not asked again",
                    XFILE::CHttpSourceMemory::ShortForLog(origUrl.Get()));
        else
          CLog::Log(LOGINFO,
                    "CDVDFactoryInputStream - {} leads to {}, as it was asked a moment ago: not "
                    "asked again",
                    XFILE::CHttpSourceMemory::ShortForLog(origUrl.Get()),
                    XFILE::CHttpSourceMemory::ShortForLog(resolved->target));
      }
      else
      {
        XFILE::CCurlFile curlFile;
        // try opening the url to resolve all redirects if any
        try
        {
          if (curlFile.Open(finalFileitem.GetDynURL()))
          {
            CURL finalUrl(curlFile.GetURL());
            // Hades: the options of the address; its credentials only on the same server, as
            // libcurl sent them following the redirect (XFILE::CREDENTIALS)
            XFILE::CREDENTIALS::CarryOver(origUrl, finalUrl);
            finalFileitem.SetDynPath(finalUrl.Get());
            // Hades: an image that only its type says is one (XFILE::CHttpSourceMemory)
            if (XFILE::CHttpSourceMemory::IsDiscImageMimeType(
                    curlFile.GetHttpHeader().GetMimeType()))
              XFILE::CHttpSourceMemory::RememberDiscImage(finalUrl.Get());
          }
          curlFile.Close();
        }
        catch (XFILE::CRedirectException* pRedirectEx)
        {
          if (pRedirectEx)
          {
            delete pRedirectEx->m_pNewFileImp;
            delete pRedirectEx;
          }
        }
      }
    }

    // Hades: the address led to a disc image (its extension, or its type), which the file reader
    // cannot play: the factory once more with where it leads, whose own branch of a disc image
    // above opens it as one on a disk (its external audio was looked for already); normally
    // CApplicationPlay found it before (DetectDiscImage())
    if (finalFileitem.IsDiscImage())
    {
      CLog::Log(LOGINFO, "CDVDFactoryInputStream - {} leads to a disc image, {}: opened as a disc",
                XFILE::CHttpSourceMemory::ShortForLog(fileitem.GetDynPath()),
                XFILE::CHttpSourceMemory::ShortForLog(finalFileitem.GetDynPath()));
      return CreateInputStream(pPlayer, finalFileitem, false);
    }

    if (finalFileitem.IsType(".m3u8"))
      return std::make_shared<CDVDInputStreamFFmpeg>(finalFileitem);

    // mime type for m3u8/hls streams
    if (finalFileitem.GetMimeType() == "application/vnd.apple.mpegurl" ||
        finalFileitem.GetMimeType() == "application/x-mpegURL")
      return std::make_shared<CDVDInputStreamFFmpeg>(finalFileitem);

    if (URIUtils::IsProtocol(finalFileitem.GetPath(), "udp"))
      return std::make_shared<CDVDInputStreamFFmpeg>(finalFileitem);
  }

  // our file interface handles all these types of streams
  auto fileStream = std::make_shared<CDVDInputStreamFile>(finalFileitem, XFILE::READ_TRUNCATED |
                                                                             XFILE::READ_BITRATE);
  // Hades: the reads of a player are tried again after an I/O error, and its Abort() stops the
  // tries; other readers (no player: thumbnails, stream details, subtitles) read as before
  if (pPlayer)
    fileStream->RetryFailedReads();
  return fileStream;
}

std::shared_ptr<CDVDInputStream> CDVDFactoryInputStream::CreateInputStream(IVideoPlayer* pPlayer, const CFileItem &fileitem, const std::vector<std::string>& filenames)
{
  return std::make_shared<CInputStreamMultiSource>(pPlayer, fileitem, filenames);
}
