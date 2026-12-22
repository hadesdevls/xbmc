/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDInputStreamBluray.h"

#include "BlurayDiscImage.h"
#include "BlurayGraphicsImage.h"
#include "BlurayGraphicsRange.h"
#include "BlurayJoin.h"
#include "BlurayMenuState.h"
#include "BlurayPgLanguage.h"
#include "BlurayStillWait.h"
#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Overlay/DVDOverlayImage.h"
#include "DVDInputStreamBlurayFile.h"
#include "FileItem.h"
#include "IVideoPlayer.h"
#include "LangInfo.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/AudioEngine/Interfaces/AESound.h"
#include "cores/VideoPlayer/MultiviewChoice.h"
#include "cores/VideoPlayer/MultiviewDisc.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/BlurayJava.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/bluray/MPLSParser.h"
#include "media/MediaType.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Geometry.h"
#include "utils/LanguageTag.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <vector>

#include <libbluray/bluray-version.h>
#include <libbluray/bluray.h>
#include <libbluray/clpi_data.h>
#include <libbluray/filesystem.h>
#include <libbluray/log_control.h>

#define LIBBLURAY_BYTESEEK 0

using namespace KODI;
using namespace std::chrono_literals;

namespace
{
/*! libbluray skips an aligned unit (6144 bytes) it cannot read and reports each one. This many in
    a row, about 6 MB, is a disc that has gone rather than a damaged patch to play past */
constexpr unsigned int MAX_CONSECUTIVE_READ_ERRORS{1000};

//! Hades: the rate of the sounds that a disc has for its menus (BLURAY_SOUND_EFFECT)
constexpr unsigned int MENU_SOUND_RATE{48000};

#if defined(BD_HAVE_IMAGE_CACHE)
/*! Hades: an image that libbluray reads itself (bd_open_stream(): an image that is opened directly)
    is read in aligned chunks of 64 KiB, the last of them kept (BLURAY_PLAYER_SETTING_IMAGE_CACHE),
    when it is not on a local disk: over HTTP or a share, the small reads of the opening, here and
    there, would each be a request, since Kodi reads the image without its cache (OpenStream()). The
    bytes read are the same. An image on a local disk, or on a share that the system mounts (a local
    path, read through the system's own cache), is read as before.
    A clip read in order is read ahead in reads of up to 2 MiB, one request each where the image is
    read without Kodi's stream buffer, which would ask for them in pieces of the file system's chunk
    (128 KiB over SMB), a request each: OpenStream() leaves it out for such an image. Over a network
    with a round trip of 10 ms, a UHD disc then plays in real time, where it fell behind. */
bool ReadImageInChunks(const std::string& image)
{
  return !URIUtils::IsHD(image);
}

/*! Hades: the KiB of chunks libbluray keeps (ReadImageInChunks()): a clip read in order is read up
    to an eighth of them ahead at once, 2 MiB from 16 MiB on, and the chunks four clips read by turns
    have read ahead fit in half of them */
constexpr unsigned int IMAGE_CACHE_KIB{16384};
static_assert(IMAGE_CACHE_KIB <= 65536, "libbluray takes at most 65536 KiB of chunks");
#endif
} // namespace

static int read_blocks(void* handle, void* buf, int lba, int num_blocks)
{
  CDVDInputStreamBluray* blurayStream = reinterpret_cast<CDVDInputStreamBluray*>(handle);
  if (!blurayStream)
    return -1;
  return blurayStream->ReadBlocks(reinterpret_cast<uint8_t*>(buf), lba, num_blocks);
}

static void bluray_overlay_cb(void *this_gen, const BD_OVERLAY * ov)
{
  static_cast<CDVDInputStreamBluray*>(this_gen)->OverlayCallback(ov);
}

#ifdef HAVE_LIBBLURAY_BDJ
void  bluray_overlay_argb_cb(void *this_gen, const struct bd_argb_overlay_s * const ov)
{
  static_cast<CDVDInputStreamBluray*>(this_gen)->OverlayCallbackARGB(ov);
}
#endif

CDVDInputStreamBluray::CDVDInputStreamBluray(IVideoPlayer* player, const CFileItem& fileitem) :
  CDVDInputStream(DVDSTREAM_TYPE_BLURAY, fileitem), m_player(player)
{
  m_content = "video/x-mpegts";
  memset(&m_event, 0, sizeof(m_event));
#ifdef HAVE_LIBBLURAY_BDJ
  memset(&m_argb,  0, sizeof(m_argb));
#endif
}

CDVDInputStreamBluray::~CDVDInputStreamBluray()
{
  Close();
}

bool CDVDInputStreamBluray::IsEOF()
{
  return false;
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleFromState(const std::string& xmlstate)
{
  BlurayState blurayState;
  if (!m_blurayStateSerializer.XMLToBlurayState(blurayState, xmlstate))
  {
    CLog::LogF(LOGWARNING, "Failed to deserialize Bluray state");
    return nullptr;
  }
  return bd_get_playlist_info(m_bd, blurayState.playlistId, 0);
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleLongest()
{
  int titles = bd_get_titles(m_bd, TITLES_RELEVANT, 0);

  BLURAY_TITLE_INFO *s = nullptr;
  for(int i=0; i < titles; i++)
  {
    BLURAY_TITLE_INFO *t = bd_get_title_info(m_bd, i, 0);
    if(!t)
    {
      CLog::Log(LOGDEBUG, "get_main_title - unable to get title {}", i);
      continue;
    }
    if(!s || s->duration < t->duration)
      std::swap(s, t);

    if(t)
      bd_free_title_info(t);
  }
  return s;
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleFile(const std::string& filename)
{
  unsigned int playlist;
  if(sscanf(filename.c_str(), "%05u.mpls", &playlist) != 1)
  {
    CLog::Log(LOGERROR, "get_playlist_title - unsupported playlist file selected {}",
              CURL::GetRedacted(filename));
    return nullptr;
  }

  return bd_get_playlist_info(m_bd, playlist, 0);
}


bool CDVDInputStreamBluray::Open()
{
  if(m_player == nullptr)
    return false;

  std::string strPath(m_item.GetDynPath());
  std::string filename;
  std::string root;

  bool openStream = false;
  bool openDisc = false;
  bool resumable = true;

  // Hades: (the root for Kodi's own reading of a playlist: see where it is set, below)
  m_vfsRoot.clear();

  // The item was selected via the simple menu
  if (URIUtils::IsProtocol(strPath, "bluray"))
  {
    CURL url(strPath);
    root = url.GetHostName();
    filename = URIUtils::GetFileName(url.GetFileName());

    // Check whether disc is AACS protected
    CURL url2(root);
    CFileItem item(url2, false);
    openDisc = VIDEO::IsProtectedBlurayDisc(item);

    // check for a menu call for an image file
    if (StringUtils::EqualsNoCase(filename, "menu") &&
        !(m_item.GetStartOffset() == STARTOFFSET_RESUME && m_item.IsResumable()))
    {
      resumable = false;

      // Remove udf:// if present
      if (url2.IsProtocol("udf"))
      {
        item.SetPath(url2.GetHostName());
        openDisc = VIDEO::IsProtectedBlurayDisc(item);
      }

      if (item.IsDiscImage())
      {
        if (!OpenStream(item))
          return false;

        openStream = true;
      }
    }

    // Hades: ... and for a playlist of an image that is AACS protected, or its menu resumed.
    // libbluray opens a disc by a path of the system, which no image has here (disc mode, below).
    // An image that is not protected is read through Kodi's filesystem, mounted once.
    if (openDisc && !openStream)
    {
      const std::string imageRoot{KODI::VIDEO::BLURAY::GetDiscImageRoot(strPath)};
      if (!imageRoot.empty())
      {
        CFileItem image(imageRoot, false);
        if (!OpenStream(image))
          return false;

        openStream = true;
      }
    }
  }
  else if (m_item.IsDiscImage())
  {
    if (!OpenStream(m_item))
      return false;

    openStream = true;

    // libbluray reads the image through our block callback and so needs no path, but
    // Kodi's own MPLS parser does - it reads the playlist to find the 3D extension data
    // that libbluray parses but does not expose.
    // Hades: it is kept apart from the root that the disc is opened with, which stays what it
    // was for an image (empty).
    CURL udfUrl("udf://");
    udfUrl.SetHostName(m_item.GetDynPath());
    m_vfsRoot = udfUrl.Get();
  }
  else if (VIDEO::IsProtectedBlurayDisc(m_item))
  {
    openDisc = true;
  }
  else
  {
    strPath = URIUtils::GetDirectory(strPath);
    URIUtils::RemoveSlashAtEnd(strPath);

    if(URIUtils::GetFileName(strPath) == "PLAYLIST")
    {
      strPath = URIUtils::GetDirectory(strPath);
      URIUtils::RemoveSlashAtEnd(strPath);
    }

    if(URIUtils::GetFileName(strPath) == "BDMV")
    {
      strPath = URIUtils::GetDirectory(strPath);
      URIUtils::RemoveSlashAtEnd(strPath);
    }
    root = strPath;
    // Use the resolved (dynamic) path so playlist selectors survive plugin
    // resolution and library .strm playback. m_item.GetPath() returns the
    // original library reference (e.g. .strm file) which has no .mpls
    // extension, causing the MPLS title selector to be lost and playback
    // to fall through to navigation/main-feature mode.
    filename = URIUtils::GetFileName(m_item.GetDynPath());
  }

  // Keep the VFS form, including any trailing slash, before it is trimmed below - a
  // udf:// root needs it to parse back into protocol and host name.
  if (m_vfsRoot.empty())
    m_vfsRoot = root;

  // root should not have trailing slash
  URIUtils::RemoveSlashAtEnd(root);

  bd_set_debug_handler(CBlurayCallback::bluray_logger);
  bd_set_debug_mask(DBG_CRIT | DBG_BLURAY | DBG_NAV);

  m_bd = bd_init();

  if (!m_bd)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to initialize libbluray");
    return false;
  }

  // Hades: whether the second view of a 3D disc is wanted is decided once, here: for what the
  // disc is told of the player, for the reading of its playlists and for its demuxer.
  const char* notWanted = nullptr;
  m_secondViewWanted = KODI::MULTIVIEW::DiscSecondViewWanted(&notWanted);
  const bool simulate3D = KODI::MULTIVIEW::DiscSimulate3DDisplay();
  m_persona3D = KODI::MULTIVIEW::Persona3D(m_secondViewWanted, simulate3D);
  // Hades: ... and whether its picture-in-picture commentary is
  m_pipWanted = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      std::string(KODI::BLURAYPIP::SETTING));

  SetupPlayerSettings();

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - opening {}", CURL::GetRedacted(root));

  if (openStream)
  {
#if defined(BD_HAVE_IMAGE_CACHE)
    // Hades: (ReadImageInChunks())
    if (ReadImageInChunks(m_pstream->GetFileName()))
    {
      if (bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_IMAGE_CACHE, IMAGE_CACHE_KIB))
        CLog::Log(LOGINFO,
                  "CDVDInputStreamBluray::Open - the image is not on a local disk: it is read in "
                  "chunks of 64 KiB, the last {} MiB of them kept, and up to 2 MiB at once ahead "
                  "of a clip read in order",
                  IMAGE_CACHE_KIB / 1024);
      else
        // (libbluray refuses it only once the disc is open, or above 65536 KiB)
        CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - libbluray keeps no chunks of the image, "
                            "which is read without Kodi's stream buffer (OpenStream()): slowly");
    }
#endif
    if (!bd_open_stream(m_bd, this, read_blocks))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in stream mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  else if (openDisc)
  {
    // This special case is required for opening original AACS protected Blu-ray discs. Otherwise
    // things like Bus Encryption might not be handled properly and playback will fail.
    m_rootPath = root;
    if (!bd_open_disc(m_bd, root.c_str(), nullptr))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in disc mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  else
  {
    m_rootPath = root;

#if defined(HAS_UDFREAD)
    // Only in files mode does libbluray reach the disc through Kodi's filesystem, opening a dozen
    // or so files and directories on it, and then the clips as they play. On a disc image each of
    // those opens would otherwise re-mount the image's UDF volume, so keep it mounted for as long
    // as the disc is open. (Stream mode reads the image itself, disc mode is a physical disc.)
    m_udfMount.emplace(root);
#endif

    if (!bd_open_files(m_bd, &m_rootPath, CBlurayCallback::dir_open, CBlurayCallback::file_open))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in files mode",
                CURL::GetRedacted(root));
      return false;
    }
  }

  bd_get_event(m_bd, nullptr);
  m_readPos = 0;
  m_clipSpans.Clear();
  {
    std::unique_lock lock(m_navTimelineLock);
    m_playItemTimes.Clear();
  }
  m_navAnchor.reset();
  m_navKept.reset();
  m_connections.clear();
  m_connectionsPlaylist = UINT32_MAX;
  m_userAudioPid = -1;
  m_userPgPid = -1;

  const BLURAY_DISC_INFO *disc_info = bd_get_disc_info(m_bd);

  if (!disc_info)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - bd_get_disc_info() failed");
    return false;
  }

  m_stereoscopicDisc = disc_info->content_exist_3D != 0;

  // Hades: the matrix of the disc's graphics is told by the video of its first playlist
  // (UpdateGraphicsRange())
  m_graphicsMatrixSet = false;

#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 5, 0))
  // Hades: the range of the disc's graphics until a playlist tells its own: what a BD-J disc draws
  // while it starts is made for the range it starts in (BlurayGraphicsRange.h)
  m_graphicsRangeSet = false;
  SetGraphicsRange(KODI::BLURAYGRAPHICS::RangeOfVideo(disc_info->initial_dynamic_range_type),
                   "the start of the disc (index.bdmv)");
#endif

#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 1, 0))
  // Hades: the profile that was held back for a 3D disc (SetupPlayerSettings()) is announced
  // now to every disc that declares no 3D content. Nothing of the disc has played yet, and
  // libbluray read the profile register in between only for a disc that declares 3D content:
  // any other disc has the registers that it always had.
  if (KODI::MULTIVIEW::ProfileAfterOpen(m_persona3D, m_stereoscopicDisc))
    bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_6_v3_1);
#endif

  if (m_stereoscopicDisc && m_secondViewWanted)
    CLog::Log(LOGINFO, "CDVDInputStreamBluray::Open - the disc declares 3D content: it was left "
                       "to choose the profile of a 3D player, and the second view of what it "
                       "plays is read where a playlist names one");
  else if (m_stereoscopicDisc && m_persona3D)
    CLog::Log(LOGINFO, "CDVDInputStreamBluray::Open - the disc declares 3D content and \"Simulate "
                       "a 3D display\" is on: it was told of a player and a display of 3D; its "
                       "second view is not read ({}), so it plays in 2D (its base view)",
              notWanted ? notWanted : "it is not wanted");
  else if (m_stereoscopicDisc)
    CLog::Log(LOGINFO, "CDVDInputStreamBluray::Open - the disc declares 3D content, and its "
                       "second view is not read ({}): it plays as before, as on a player "
                       "without 3D",
              notWanted ? notWanted : "it is not wanted");

  if (disc_info->bluray_detected)
  {
#if (BLURAY_VERSION > BLURAY_VERSION_CODE(1,0,0))
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - Disc name           : {}",
              disc_info->disc_name ? disc_info->disc_name : "");
#endif
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - First Play supported: {}",
              disc_info->first_play_supported);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - Top menu supported  : {}",
              disc_info->top_menu_supported);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - HDMV titles         : {}",
              disc_info->num_hdmv_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD-J titles         : {}",
              disc_info->num_bdj_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD-J handled        : {}",
              disc_info->bdj_handled);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - UNSUPPORTED titles  : {}",
              disc_info->num_unsupported_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - AACS detected       : {}",
              disc_info->aacs_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - libaacs detected    : {}",
              disc_info->libaacs_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - AACS handled        : {}",
              disc_info->aacs_handled);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD+ detected        : {}",
              disc_info->bdplus_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - libbdplus detected  : {}",
              disc_info->libbdplus_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD+ handled         : {}",
              disc_info->bdplus_handled);
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1,0,0))
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - no menus (libmmbd, or profile 6 bdj)  : {}",
              disc_info->no_menu_support);
#endif
  }
  else
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - BluRay not detected");

  // Hades: a disc with BD-J titles says whether their menus can run here (in the BD-J service,
  // never in Kodi), and why not, in the log without debug logging.
  std::optional<KODI::BLURAYJAVA::BdjReport> bdj;
  if (disc_info->bdj_detected)
    bdj = KODI::BLURAYJAVA::ReportBdj(disc_info->bdj_handled, "CDVDInputStreamBluray::Open - BD-J");
  m_bdjReport = bdj;
  m_bdjErrorTold = false;

  if (disc_info->aacs_detected && !disc_info->aacs_handled)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Media stream scrambled/encrypted with AACS");
    m_player->OnDiscNavResult(nullptr, BD_EVENT_ENC_ERROR);
    return false;
  }

  if (disc_info->bdplus_detected && !disc_info->bdplus_handled)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Media stream scrambled/encrypted with BD+");
    m_player->OnDiscNavResult(nullptr, BD_EVENT_ENC_ERROR);
    return false;
  }

  if (URIUtils::HasExtension(filename, ".mpls"))
  {
    m_navmode = false;
    m_titleInfo = GetTitleFile(filename);
  }
  else if (resumable && m_item.GetStartOffset() == STARTOFFSET_RESUME && m_item.IsResumable())
  {
    m_navmode = false;
    m_titleInfo = GetTitleFromState(m_item.GetVideoInfoTag()->GetResumePoint().playerState);
  }
  else
  {
    m_navmode = true;
    if (!disc_info->first_play_supported)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Can't play disc in HDMV navigation mode - First Play title not supported");
      m_navmode = false;
      // Hades: the menu was asked for and it is a Java one that cannot run here: the longest
      // title plays, and the user is told why instead of nothing.
      if (bdj && bdj->state != KODI::BLURAYJAVA::BdjState::READY)
        KODI::BLURAYJAVA::NotifyBdj(*bdj);
    }

    if (m_navmode && disc_info->num_unsupported_titles > 0) {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Unsupported titles found - Some titles can't be played in navigation mode");
    }

    if(!m_navmode)
      m_titleInfo = GetTitleLongest();
  }

  // Hades: with the subtitles set to "None", the subtitle stream that libbluray chooses is one it
  // hides, in the language of the audio it plays, and only its forced lines show
  // (BlurayPgLanguage.h)
  SubtitleLanguageForNone();

  if (m_navmode)
  {

    bd_register_overlay_proc (m_bd, this, bluray_overlay_cb);
#ifdef HAVE_LIBBLURAY_BDJ
    bd_register_argb_overlay_proc (m_bd, this, bluray_overlay_argb_cb, nullptr);
#endif

#if defined(BD_BDJ_PRESENTATION_TIMING)
    // Hades: the BD-J application hears of what the reader passed (marks, playitems, chapters,
    // the end of a playlist) when the picture gets there, not up to the depth of the player's
    // buffers earlier. Before the first title starts, so nothing of it is told early; libbluray
    // applies it to BD-J titles alone, so the HDMV titles of the disc are as before.
    bd_bdj_set_presentation_timing(m_bd, 1);
    m_bdjTiming = true;
    m_bdjStampedSeq = 0;
    CLog::Log(LOGINFO, "CDVDInputStreamBluray::Open - BD-J presentation timing enabled");
#endif

    if(bd_play(m_bd) <= 0)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed play disk {}",
                CURL::GetRedacted(strPath));
      return false;
    }
    m_hold = HOLD_DATA;
  }
  else
  {
    if(!m_titleInfo)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to get title info");
      return false;
    }

    if(!bd_select_playlist(m_bd, m_titleInfo->playlist))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to select playlist {}",
                m_titleInfo->idx);
      return false;
    }
    m_clip = nullptr;
  }

  // For playlist/chapter watch time
  m_startWatchTime = std::chrono::steady_clock::now();

  // Process any events that occurred during opening
  {
    std::unique_lock lock(m_eventLock);
    while (bd_get_event(m_bd, &m_event))
      ProcessEvent();
  }

  // Selecting a playlist normally raises BD_EVENT_PLAYLIST, which is where the 3D
  // information is picked up. Cover the case where it did not.
  if (!m_playlistInfoValid && m_titleInfo)
  {
    m_playlist = m_titleInfo->playlist;
    UpdatePlaylistInformation();
  }

  return true;
}

// close file and reset everything
void CDVDInputStreamBluray::Close()
{
  FreeTitleInfo();
  m_menuSounds.clear();

  if(m_bd)
  {
    bd_register_overlay_proc(m_bd, nullptr, nullptr);
    bd_close(m_bd);
  }

  m_bd = nullptr;
  m_pstream.reset();
  m_rootPath.clear();
  m_readPos = 0;
  {
    std::unique_lock lock(m_navTimelineLock);
    m_clipSpans.Clear();
    m_playItemTimes.Clear();
    m_navAnchor.reset();
    m_navKept.reset();
    m_connections.clear();
    m_connectionsPlaylist = UINT32_MAX;
  }

#if defined(HAS_UDFREAD)
  // Released last, as the files opened from the volume are closed above
  m_udfMount.reset();
#endif
}

IAESound* CDVDInputStreamBluray::GetMenuSound(unsigned int id)
{
  const auto known = m_menuSounds.find(id);
  if (known != m_menuSounds.end())
    return known->second.get();

  IAE* const audio = CServiceBroker::GetActiveAE();
  if (!m_bd || !audio)
    return nullptr;

  // One that cannot be had is kept as such: the disc is not asked for it again at each key (a disc
  // without sounds has no file for them, and libbluray would look for it each time)
  IAE::SoundPtr& sound = m_menuSounds[id];
  BLURAY_SOUND_EFFECT effect{};
  if (bd_get_sound_effect(m_bd, id, &effect) > 0 && effect.samples)
    sound = audio->MakeContentSound(
        std::span(effect.samples, static_cast<size_t>(effect.num_frames) * effect.num_channels),
        effect.num_channels, MENU_SOUND_RATE);
  return sound.get();
}

void CDVDInputStreamBluray::FreeTitleInfo()
{
  if (m_titleInfo)
    bd_free_title_info(m_titleInfo);

  m_titleInfo = nullptr;
  m_clip = nullptr;
  FreeClipInfo();
}

void CDVDInputStreamBluray::FreeClipInfo()
{
  if (m_clipInfo)
    bd_free_clpi(m_clipInfo);

  m_clipInfo = nullptr;
}

void CDVDInputStreamBluray::UpdateClipInfo(unsigned int playItem)
{
  FreeClipInfo();

  // A copy of the .clpi libbluray read when it opened the title, so this costs no disc access.
  // The play items of the playlist being played and the clips of the open title are both in the
  // order the .mpls lists them, so the index of one is the index of the other.
  m_clipInfo = bd_get_clpi(m_bd, playItem);
  if (!m_clipInfo)
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::UpdateClipInfo - no clip information for play item {} - the "
              "streams the playlist does not present will have no language",
              playItem);
}

int CDVDInputStreamBluray::AudioPidOf(uint32_t number) const
{
  if (m_titleInfo && m_clip && number >= 1 &&
      static_cast<uint32_t>(m_clip->audio_stream_count) >= number)
    return m_clip->audio_streams[number - 1].pid;
  return -1;
}

int CDVDInputStreamBluray::PgPidOf(uint32_t number) const
{
  if (m_titleInfo && m_clip && number >= 1 &&
      static_cast<uint32_t>(m_clip->pg_stream_count) >= number)
    return m_clip->pg_streams[number - 1].pid;
  return -1;
}

int CDVDInputStreamBluray::StreamNumberOf(int pid, const BLURAY_STREAM_INFO* streams, int count)
{
  for (int i = 0; streams && i < count; ++i)
  {
    if (streams[i].pid == static_cast<uint16_t>(pid))
      return i + 1;
  }
  return 0;
}

void CDVDInputStreamBluray::SelectAudioStream(int pid)
{
  if (!m_bd)
    return;
  // (from the thread that plays, while the one of the application may take the events of a key)
  std::unique_lock lock(m_eventLock);
  m_userAudioPid = pid;
  // the play item that libbluray plays is m_clip, unless an event that changes it waits: one held
  // for NextStream() with the menus, or one left for the thread that reads (TakeUserInputEvents());
  // then the choice is told when that play item is known (ProcessEvent(), BD_EVENT_PLAYITEM)
  if (m_event.event == BD_EVENT_NONE && !(m_navmode && m_hold == HOLD_HELD))
    TellUserChoice();
}

void CDVDInputStreamBluray::SelectSubtitleStream(int pid, bool visible)
{
  if (!m_bd)
    return;
  std::unique_lock lock(m_eventLock);
  m_userPgPid = pid;
  m_userPgVisible = visible;
  if (m_event.event == BD_EVENT_NONE && !(m_navmode && m_hold == HOLD_HELD))
    TellUserChoice();
}

void CDVDInputStreamBluray::SubtitleLanguageForNone()
{
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  if (!m_bd || !StringUtils::EqualsNoCase(
                   settings->GetString(CSettings::SETTING_LOCALE_SUBTITLELANGUAGE),
                   std::string(LANGINFO::subLanguageNone)))
    return;

  // the audio language given to the disc (SetupPlayerSettings()), and the audio of the title that
  // plays: the main title with the menus, the playlist itself without them
  const std::string audioLang{g_langInfo.GetDVDAudioLanguage().AsIso6392T()};
  const std::vector<std::string> titleAudio{
      m_navmode ? KODI::BLURAYSUBTITLES::MainTitleAudioLanguages(m_bd)
                : KODI::BLURAYSUBTITLES::TitleAudioLanguages(m_titleInfo)};
  const std::string language{KODI::BLURAYSUBTITLES::LanguageForNone(audioLang, titleAudio)};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_PG_LANG, language.c_str());
  CLog::Log(LOGINFO,
            "CDVDInputStreamBluray::Open - subtitles set to none: the disc is given \"{}\" as its "
            "subtitle language (audio language \"{}\"; the audio of the {}: {})",
            language, audioLang, m_navmode ? "main title" : "title",
            titleAudio.empty() ? std::string("not known") : StringUtils::Join(titleAudio, ","));
}

void CDVDInputStreamBluray::TellUserChoice()
{
  if (!m_bd || !m_titleInfo || !m_clip)
    return;

  // bd_select_stream() writes the register as a menu of the disc does; libbluray tells the change
  // with its own events (BD_EVENT_AUDIO_STREAM, BD_EVENT_PG_TEXTST_STREAM, BD_EVENT_PG_TEXTST), which
  // give the player the stream it already plays
  if (m_userAudioPid >= 0)
  {
    const int pid = m_userAudioPid;
    m_userAudioPid = -1;
    const int number = StreamNumberOf(pid, m_clip->audio_streams, m_clip->audio_stream_count);
    if (number > 0)
    {
      const int told =
          bd_select_stream(m_bd, BLURAY_AUDIO_STREAM, static_cast<uint32_t>(number), 1);
      CLog::Log(told == 0 ? LOGDEBUG : LOGINFO,
                "CDVDInputStreamBluray - the audio stream the player chose (PID 0x{:x}) is told to "
                "the disc: stream number {}{}",
                pid, number,
                told > 0    ? ""
                : told == 0 ? " (the disc had it already, or does not let it be changed now)"
                            : " (libbluray did not take it)");
    }
    else
      CLog::Log(LOGINFO,
                "CDVDInputStreamBluray - the audio stream the player chose (PID 0x{:x}) is not in "
                "the stream number table of play item {}: the disc is not told",
                pid, m_playItem.load());
  }

  if (m_userPgPid >= 0)
  {
    const int pid = m_userPgPid;
    m_userPgPid = -1;
    const int number = StreamNumberOf(pid, m_clip->pg_streams, m_clip->pg_stream_count);
    if (number > 0)
    {
      const int told = bd_select_stream(m_bd, BLURAY_PG_TEXTST_STREAM,
                                        static_cast<uint32_t>(number), m_userPgVisible ? 1 : 0);
      CLog::Log(told == 0 ? LOGDEBUG : LOGINFO,
                "CDVDInputStreamBluray - the subtitle stream the player chose (PID 0x{:x}, {}) is "
                "told to the disc: stream number {}{}",
                pid, m_userPgVisible ? "shown" : "hidden", number,
                told > 0    ? ""
                : told == 0 ? " (the disc had it already, or does not let it be changed now)"
                            : " (libbluray did not take it)");
      // the commentary that plays has them in the same language; where it does not, the film's
      if (m_pipWanted && m_userPgVisible && m_pip.ChosenNow() != 0)
        TellPipText(m_pip.TextWith(m_pip.choice.video, pid));
    }
    else
      CLog::Log(LOGINFO,
                "CDVDInputStreamBluray - the subtitle stream the player chose (PID 0x{:x}) is not "
                "in the stream number table of play item {}: the disc is not told",
                pid, m_playItem.load());
  }
}

void CDVDInputStreamBluray::MarkMenuPlaylist()
{
  // BD-J doesn't report its pop-up menus, so only an HDMV title's menus count
  if (!m_title || m_title->bdj)
    return;

  // The menu can open after its playlist was recorded
  std::unique_lock lock(m_statesLock);
  const bool playlistRecorded{m_titleInfo && !m_playedPlaylists.empty() &&
                              m_playedPlaylists.back().playlist ==
                                  static_cast<int>(m_titleInfo->playlist)};

  // Playlists played before the first menu are taken as warnings and trailers, so once a possible
  // main title has played without a menu, later menus aren't counted
  const auto before{playlistRecorded ? std::prev(m_playedPlaylists.end())
                                     : m_playedPlaylists.end()};
  if (std::none_of(m_playedPlaylists.begin(), before,
                   [](const PlaylistInformation& p) { return p.inMenu; }) &&
      std::any_of(m_playedPlaylists.begin(), before,
                  [](const PlaylistInformation& p) { return p.duration > MIN_PLAYLIST_DURATION; }))
    return;

  m_menuPlaylist = true;
  if (playlistRecorded)
    m_playedPlaylists.back().inMenu = true;
}

void CDVDInputStreamBluray::ProcessEvent() {

  // Hades (point 32): a change of what plays ends a still also where its event is taken here, by
  // NextStream(), GetBdjWaitState() or SkipStill(), and not by a read (Read() ends it so): the input
  // stayed held at the still for good, and NextStream() never said OPEN (BlurayStillWait.h)
  if (m_hold == HOLD_STILL && KODI::VIDEOPLAYER::BLURAY_STILL::EndsStill(m_event.event))
    m_hold = HOLD_HELD;

  int pid = -1;
  switch (m_event.event) {

   /* errors */

  case BD_EVENT_ERROR:
    switch (m_event.param)
    {
    case BD_ERROR_HDMV:
    case BD_ERROR_BDJ:
      // Hades: menus that the BD-J service was given and did not start are said, with what is
      // known, once per disc (libbluray's own lines say why)
      if (m_event.param == BD_ERROR_BDJ && m_bdjReport && !m_bdjErrorTold)
      {
        m_bdjErrorTold = true;
        KODI::BLURAYJAVA::ReportBdjError(*m_bdjReport, "CDVDInputStreamBluray - BD_ERROR_BDJ");
      }
      m_player->OnDiscNavResult(nullptr, BD_EVENT_MENU_ERROR);
      break;
    default:
      break;
    }
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_ERROR: Fatal error. Playback can't be continued.");
    m_hold = HOLD_ERROR;
    break;

  case BD_EVENT_READ_ERROR:
    ++m_readErrors;
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_READ_ERROR ({} in a row)", m_readErrors);
    if (m_readErrors == MAX_CONSECUTIVE_READ_ERRORS)
      CLog::Log(LOGERROR,
                "CDVDInputStreamBluray - Giving up after {} read errors in a row, the disc may "
                "have been removed. Playback can't be continued.",
                m_readErrors);
    break;

  case BD_EVENT_ENCRYPTED:
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_ENCRYPTED");
    switch (m_event.param)
    {
    case BD_ERROR_AACS:
      CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_ERROR_AACS");
      break;
    case BD_ERROR_BDPLUS:
      CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_ERROR_BDPLUS");
      break;
    default:
      break;
    }
    m_hold = HOLD_ERROR;
    m_player->OnDiscNavResult(nullptr, BD_EVENT_ENC_ERROR);
    break;

  /* playback control */

  case BD_EVENT_SEEK:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SEEK");
    //m_player->OnDVDNavResult(nullptr, 1);
    //bd_read_skip_still(m_bd);
    //m_hold = HOLD_HELD;
    break;

  case BD_EVENT_STILL_TIME:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_STILL_TIME {}", m_event.param);
    pid = m_event.param;
    m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_STILL_TIME);
    m_hold = HOLD_STILL;
    break;

  case BD_EVENT_STILL:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_STILL {}", m_event.param);

    pid = m_event.param;

    if (pid == 0)
      m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_STILL);
    break;

  case BD_EVENT_DISCONTINUITY:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_DISCONTINUITY");
    // Hades: a playlist played directly: the player opens its demuxer and its streams again for the
    // play item, which gets the bytes of the read that told it (Read()), as with the disc's menus.
    // The demuxer reset (DEMUXER_RESET) came after the demuxer of the play item before had read
    // those first bytes: the new one began inside the play item's first picture.
    if (!m_navmode)
    {
      m_directJoin = true;
      m_directJoinParam = m_event.param;
      break;
    }
    m_player->OnDiscNavResult(&m_event.param, BD_EVENT_DISCONTINUITY);
    m_hold = HOLD_NONE;
    break;

    /* playback position */

  case BD_EVENT_ANGLE:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_ANGLE {}", m_event.param);
    m_angle = m_event.param;
    // Hades: (for the clip of the second view of that angle)
    if (KODI::MULTIVIEW::DiscSecondView(m_secondViewWanted, m_stereoscopicDisc, false))
      m_playingAngle = bd_get_current_angle(m_bd);

    if (m_playlist <= MAX_PLAYLIST_ID)
    {
      FreeTitleInfo();
      m_titleInfo = bd_get_playlist_info(m_bd, m_playlist, m_angle);
      UpdateGraphicsRange();
    }
    break;

  case BD_EVENT_END_OF_TITLE:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_END_OF_TITLE {}", m_event.param);
    /* when a title ends, playlist WILL eventually change */
    if (m_navmode)
      FreeTitleInfo();
    break;

  case BD_EVENT_TITLE:
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_TITLE {}", m_event.param);
    const BLURAY_DISC_INFO* disc_info = bd_get_disc_info(m_bd);

    m_menu = false;
    m_isInMainMenu = false;

    if (m_event.param == BLURAY_TITLE_TOP_MENU)
    {
      m_title = disc_info->top_menu;
      m_menu = true;
      m_isInMainMenu = true;
    }
    else if (m_event.param == BLURAY_TITLE_FIRST_PLAY)
      m_title = disc_info->first_play;
    else if (m_event.param <= disc_info->num_titles)
      m_title = disc_info->titles[m_event.param];
    else
      m_title = nullptr;

    break;
  }
  case BD_EVENT_PLAYLIST:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYLIST {}", m_event.param);
    // Hades: the background plane lies behind the video, which now covers it
    SetBackgroundVisible(false);
    m_playlist = m_event.param;
    m_menuPlaylist = false;
    FreeTitleInfo();
    m_titleInfo = bd_get_playlist_info(m_bd, m_playlist, m_angle);
    m_playItem = 0;
    UpdatePlaylistInformation();
    UpdateGraphicsRange();
    if (m_pipWanted)
      ReadPip();
    // Hades: in navigation mode, how its play items join (KeepStreamsAtJoin())
    if (m_navmode)
      ReadConnections();
    break;

  case BD_EVENT_PLAYITEM:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYITEM {}", m_event.param);
    m_playItem = m_event.param;
    if (KODI::MULTIVIEW::DiscSecondView(m_secondViewWanted, m_stereoscopicDisc, false))
      m_playingAngle = bd_get_current_angle(m_bd);
    if (m_titleInfo && m_event.param < m_titleInfo->clip_count)
    {
      m_clip = &m_titleInfo->clips[m_event.param];
      UpdateClipInfo(m_event.param);
      if (m_pipWanted && m_pip.playlist && m_pip.item != m_event.param)
      {
        m_pip.item = m_event.param;
        TellPip();
      }
      UpdateGraphicsRange();
      // Hades: a choice that was made before the play item was known (a menu that sets the
      // language, then starts the playlist) is told to the player now
      if (m_audioStreamPending)
      {
        m_audioStreamPending = false;
        int audioPid = AudioPidOf(m_audioStreamNumber);
        CLog::Log(LOGINFO, "CDVDInputStreamBluray - audio stream {} given now: {}",
                  m_audioStreamNumber,
                  audioPid >= 0 ? StringUtils::Format("PID 0x{:x}", audioPid)
                                : std::string("none in this play item"));
        m_player->OnDiscNavResult(static_cast<void*>(&audioPid), BD_EVENT_AUDIO_STREAM);
      }
      if (m_pgStreamPending)
      {
        m_pgStreamPending = false;
        int pgPid = PgPidOf(m_pgStreamNumber);
        CLog::Log(LOGINFO, "CDVDInputStreamBluray - subtitle stream {} given now: {}",
                  m_pgStreamNumber,
                  pgPid >= 0 ? StringUtils::Format("PID 0x{:x}", pgPid)
                             : std::string("none in this play item"));
        m_player->OnDiscNavResult(static_cast<void*>(&pgPid), BD_EVENT_PG_TEXTST_STREAM);
      }
      // Hades: ... and a choice of the player's made while this play item was not known yet is told
      // to the disc now, after it (the last choice is the one that stays)
      TellUserChoice();
      // Hades: a playlist played directly goes on its own timeline (BlurayTitleTime.h). Each
      // join is told with the step between the two clocks that this puts away.
      if (!m_navmode && m_event.param > 0)
      {
        const BLURAY_CLIP_INFO& before = m_titleInfo->clips[m_event.param - 1];
        CLog::Log(LOGINFO,
                  "CDVDInputStreamBluray - play item {} (clip {}) goes on the timeline of the "
                  "playlist at {:.3f} s: its IN time is {:.3f} s, the play item before ended at "
                  "{:.3f} s of its clip, a step of {:+.3f} s between the two clocks",
                  m_event.param, m_clip->clip_id, m_clip->start_time / 90000.0,
                  m_clip->in_time / 90000.0, before.out_time / 90000.0,
                  (static_cast<double>(m_clip->in_time) - static_cast<double>(before.out_time)) /
                      90000.0);
      }
      BeginClipSpan(false);
    }
    else if (!m_navmode)
    {
      m_clipSpans.Begin(m_readPos, std::nullopt);
      std::unique_lock lock(m_navTimelineLock);
      m_presentationStarts.Begin(m_readPos, std::nullopt);
      m_playItemTimes.Begin(m_readPos, std::nullopt);
    }
    // Hades: in navigation mode, on the timeline where a seamless join kept the streams, or on
    // the clock of its clip (KeepStreamsAtJoin())
    if (m_navmode)
      NavPlayItem(m_event.param);
    break;

  case BD_EVENT_CHAPTER:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_CHAPTER {}", m_event.param);
    break;

    /* stream selection */

  case BD_EVENT_AUDIO_STREAM:
    // Hades: told at INFO with what it says, and kept for when the play item is known
    m_audioStreamNumber = m_event.param;
    pid = AudioPidOf(m_event.param);
    m_audioStreamPending = pid < 0 && m_event.param >= 1 && !(m_titleInfo && m_clip);
    CLog::Log(LOGINFO, "CDVDInputStreamBluray - audio stream {} chosen: {}", m_event.param,
              pid >= 0 ? StringUtils::Format("PID 0x{:x} of the play item", pid)
              : m_audioStreamPending
                  ? std::string("no play item yet, it is given again when there is one")
                  : StringUtils::Format("the play item has {} audio streams, none",
                                        m_clip ? m_clip->audio_stream_count : 0));
    m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_AUDIO_STREAM);
    break;

  case BD_EVENT_PG_TEXTST:
    CLog::Log(LOGINFO, "CDVDInputStreamBluray - subtitles {}", m_event.param ? "on" : "off");
    pid = m_event.param;
    m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_PG_TEXTST);
    break;

  case BD_EVENT_PG_TEXTST_STREAM:
    // Hades: told at INFO with what it says, and kept for when the play item is known
    m_pgStreamNumber = m_event.param;
    pid = PgPidOf(m_event.param);
    m_pgStreamPending = pid < 0 && m_event.param >= 1 && !(m_titleInfo && m_clip);
    CLog::Log(LOGINFO, "CDVDInputStreamBluray - subtitle stream {} chosen: {}", m_event.param,
              pid >= 0 ? StringUtils::Format("PID 0x{:x} of the play item", pid)
              : m_pgStreamPending
                  ? std::string("no play item yet, it is given again when there is one")
                  : StringUtils::Format("the play item has {} subtitle streams, none",
                                        m_clip ? m_clip->pg_stream_count : 0));
    m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_PG_TEXTST_STREAM);
    break;

  case BD_EVENT_MENU:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_MENU {}", m_event.param);
    // Hades: of a BD-J title, the event says that its graphics plane opened or closed, not that a
    // menu shows: what the plane shows decides (IsInMenu(), BlurayMenuState.h)
    if (m_title && m_title->bdj == 1)
      CLog::Log(LOGINFO,
                "CDVDInputStreamBluray - the BD-J title {} its graphics plane: keys go to the disc "
                "only while the plane shows something",
                m_event.param != 0 ? "opened" : "closed");
    m_menu = (m_event.param != 0);
    // Hades: the sounds of its buttons are read as the menu opens, not at the first key (a pop-up
    // menu that a film brings with it opens when it is asked for)
    if (m_menu)
      GetMenuSound(0);
    if (!m_menu)
      m_isInMainMenu = false;
    else if (!m_popupMenu)
      MarkMenuPlaylist();
    m_player->OnDiscNavResult(&m_event.param, BD_EVENT_MENU);
    break;

  case BD_EVENT_POPUP:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_POPUP {}", m_event.param);
    m_popupMenu = (m_event.param != 0);
    // A menu that replaces a pop-up menu is reported open before the pop-up menu ends
    if (!m_popupMenu && m_menu)
      MarkMenuPlaylist();
    break;

  case BD_EVENT_IDLE:
    KODI::TIME::Sleep(100ms);
    break;

  case BD_EVENT_SOUND_EFFECT:
  {
    // (Hades: the sound that the disc has for its button that was chosen or pressed)
    IAESound* sound = GetMenuSound(m_event.param);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SOUND_EFFECT {}{}", m_event.param,
              sound ? "" : " not valid");
    if (sound)
      sound->Play();
    break;
  }

  case BD_EVENT_SECONDARY_AUDIO:
  case BD_EVENT_SECONDARY_AUDIO_STREAM:
  case BD_EVENT_SECONDARY_VIDEO:
  case BD_EVENT_SECONDARY_VIDEO_SIZE:
  case BD_EVENT_SECONDARY_VIDEO_STREAM:
  case BD_EVENT_PIP_PG_TEXTST:
  case BD_EVENT_PIP_PG_TEXTST_STREAM:
#if defined(BLURAY_GAIN_OVERALL) // (Hades: of its libbluray)
  case BD_EVENT_SECONDARY_VIDEO_CLIP_POSITION:
  case BD_EVENT_SECONDARY_VIDEO_CLIP_SIZE:
  case BD_EVENT_AUDIO_GAIN:
  case BD_EVENT_SECONDARY_VIDEO_CONTROL:
#endif
    if (m_pipWanted)
      UpdatePip(m_event);
    break;

  case BD_EVENT_IG_STREAM:
  case BD_EVENT_PLAYMARK:
  case BD_EVENT_KEY_INTEREST_TABLE:
  case BD_EVENT_UO_MASK_CHANGED:
    break;

  case BD_EVENT_PLAYLIST_STOP:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYLIST_STOP: flush buffers");
    m_player->OnDiscNavResult(nullptr, BD_EVENT_PLAYLIST_STOP);
    break;
  case BD_EVENT_NONE:
    break;

  default:
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - unhandled libbluray event {} [param {}]",
              m_event.event, m_event.param);
    break;
  }

  /* event has been consumed */
  m_event.event = BD_EVENT_NONE;
}

int CDVDInputStreamBluray::Read(uint8_t* buf, int buf_size)
{
  const int result = ReadDisc(buf, buf_size);
  // Hades: the last pictures of a window over the film are looked for in what was read
  if (m_pipTail && result > 0)
    m_pipTail->Read({buf, static_cast<size_t>(result)});
  return result;
}

int CDVDInputStreamBluray::ReadDisc(uint8_t* buf, int buf_size)
{
  int result = 0;
  m_dispTimeBeforeRead = static_cast<int>((bd_tell_time(m_bd) / 90));
  if(m_navmode)
  {
    do {
      // Hades: the events of the disc are taken by one thread at a time (m_eventLock)
      std::unique_lock lock(m_eventLock);

      if (m_hold == HOLD_HELD)
         return 0;

      if (m_hold == HOLD_ERROR || m_aborted || HasGivenUpReading())
        return -1;

      // Hades: an event that the thread of the application took from the queue and left for this
      // one (UserInput()) is taken as if this read had returned it, with nothing read
      bool fromRead = false;
      if (m_event.event != BD_EVENT_NONE)
        result = 0;
      else
      {
        fromRead = true;
        // the disc is read without the lock, so that the thread of the application never waits
        // for a read of the disc there; meanwhile it leaves the events to this thread
        BD_EVENT got{};
        m_readInFlight = true;
        lock.unlock();
        result = bd_read_ext(m_bd, buf, buf_size, &got);
        lock.lock();
        m_readInFlight = false;
        m_event = got;
      }

      if(result < 0)
      {
        m_hold = HOLD_ERROR;
        return result;
      }

      // Hades: what libbluray held for the BD-J application during this read is stamped with
      // where the read is, before a holding event can return
      StampBdjPending();
      // Before the holding events, as a read crossing a clip boundary returns data with one
      if (result > 0)
        m_readErrors = 0;

      /* Check for holding events */
      switch(m_event.event) {
        case BD_EVENT_SEEK:
        case BD_EVENT_TITLE:
        case BD_EVENT_ANGLE:
        case BD_EVENT_PLAYLIST:
        case BD_EVENT_PLAYITEM:
          if(m_hold != HOLD_DATA)
          {
            // Hades: the next play item of the playlist, reached by reading to the end of the one
            // before, goes on without the player closing its streams and opening them again
            // where the join is seamless and nothing that its demuxer and decoders see changes
            // (BlurayJoin.h). Any other change here is held as before: the player opens its
            // streams again. Each join is said, with why, for the logs.
            if (m_event.event == BD_EVENT_PLAYITEM && KeepStreamsAtJoin(result, fromRead))
              break;
            if (result > 0)
              m_readPos += static_cast<uint64_t>(result);
            m_hold = HOLD_HELD;
            return result;
          }
          break;

        case BD_EVENT_STILL_TIME:
          if(m_hold == HOLD_STILL)
            m_event.event = 0; /* Consume duplicate still event */
          else
            m_hold = HOLD_HELD;
          if (result > 0)
            m_readPos += static_cast<uint64_t>(result);
          return result;

        default:
          break;
      }

      if(result > 0)
      {
        m_hold = HOLD_NONE;
        m_bdjWaitSince = {};
      }

      const uint32_t event = m_event.event;
      ProcessEvent();
      // Hades: (counted after the event: a play item told with this read begins with its bytes)
      if (result > 0)
        m_readPos += static_cast<uint64_t>(result);
      lock.unlock();

      // Hades: nothing read and nothing happened: the reader waits for the BD-J application
      // (the end of a playlist), which with presentation timing hears of it only when the
      // picture gets there - and this thread is the one that tells libbluray so
      if (result == 0 &&
          (event == BD_EVENT_NONE || event == BD_EVENT_END_OF_TITLE || event == BD_EVENT_IDLE))
        WaitForBdjPresentation();

    } while(result == 0);

  }
  else
  {
    // Hades: a play item that does not join the one before seamlessly: the demuxer of the one
    // before ends here, and the player opens its demuxer and streams again (NextStream()); the new
    // demuxer gets the first bytes of the play item, held
    if (m_hold == HOLD_HELD)
      return 0;
    if (!m_heldBytes.empty())
    {
      const int held = std::min(buf_size, static_cast<int>(m_heldBytes.size()));
      std::memcpy(buf, m_heldBytes.data(), static_cast<size_t>(held));
      m_heldBytes.erase(m_heldBytes.begin(), m_heldBytes.begin() + held);
      m_readPos += static_cast<uint64_t>(held);
      m_hold = HOLD_NONE;
      return held;
    }
    unsigned int readErrors{0};
    m_directJoin = false;
    do
    {
      if (m_aborted || HasGivenUpReading())
        return -1;
      readErrors = m_readErrors;
      result = bd_read(m_bd, buf, buf_size);
      if (result > 0)
        m_readErrors = 0;
      // (the play item that libbluray opened in this read is told here: the bytes of the read are
      // the first of it, libbluray ends a read at the end of a clip)
      while (bd_get_event(m_bd, &m_event))
        ProcessEvent();
      // A unit libbluray skips as broken is reported and read as nothing, which the demuxer would
      // take for the end of the title
    } while (result == 0 && m_readErrors > readErrors);
    if (m_directJoin)
    {
      m_directJoin = false;
      if (result > 0)
      {
        m_heldBytes.assign(buf, buf + result);
        m_hold = HOLD_HELD;
        CLog::Log(LOGINFO,
                  "CDVDInputStreamBluray - play item {} does not join the one before seamlessly: "
                  "the player opens its streams again for it, its demuxer with its first bytes",
                  m_playItem.load());
        return 0;
      }
      // (nothing read with it: the demuxer is reset, as before)
      m_player->OnDiscNavResult(&m_directJoinParam, BD_EVENT_DISCONTINUITY);
    }
    if (result > 0)
    {
      m_readPos += static_cast<uint64_t>(result);
      if (m_hold == HOLD_DATA)
        m_hold = HOLD_NONE;
    }
  }
  return result;
}

void CDVDInputStreamBluray::BeginClipSpan(bool restart)
{
  if (m_navmode)
  {
    // Hades: after a seek the demuxer goes on with the clock of the play item it landed in
    if (restart)
      NavRestart();
    return;
  }

  // Hades: a seek between a play item that does not join seamlessly and its demuxer: the bytes held
  // for it are of before the seek, and the demuxer opened next reads from where it landed
  if (restart)
  {
    m_heldBytes.clear();
    if (m_hold == HOLD_HELD)
      m_hold = HOLD_DATA;
  }

  std::optional<KODI::BLURAYTIMELINE::ClipTime> time;
  std::optional<uint64_t> inTime;
  if (m_clip)
  {
    time = KODI::BLURAYTIMELINE::ClipTime{m_clip->in_time, m_clip->start_time};
    inTime = m_clip->in_time;
  }
  if (restart)
    m_clipSpans.Restart(m_readPos, time);
  else
    m_clipSpans.Begin(m_readPos, time);
  std::unique_lock lock(m_navTimelineLock);
  if (restart)
  {
    m_presentationStarts.Restart(m_readPos, inTime);
    m_playItemTimes.Restart(m_readPos, time);
  }
  else
  {
    m_presentationStarts.Begin(m_readPos, inTime);
    m_playItemTimes.Begin(m_readPos, time);
  }
}

std::optional<KODI::BLURAYTIMELINE::ClipTime> CDVDInputStreamBluray::GetClipTime(
    uint64_t readPos) const
{
  if (m_navmode)
  {
    std::unique_lock lock(m_navTimelineLock);
    return m_clipSpans.At(readPos);
  }
  return m_clipSpans.At(readPos);
}

std::optional<uint64_t> CDVDInputStreamBluray::GetPresentationStart(uint64_t readPos) const
{
  std::unique_lock lock(m_navTimelineLock);
  return m_presentationStarts.At(readPos);
}

std::optional<KODI::BLURAYTIMELINE::ClipTime> CDVDInputStreamBluray::GetPlayItemTime(
    uint64_t readPos) const
{
  std::unique_lock lock(m_navTimelineLock);
  return m_playItemTimes.At(readPos);
}

bool CDVDInputStreamBluray::KeepStreamsAtJoin(int readBytes, bool fromRead)
{
  namespace JOIN = KODI::BLURAYJOIN;
  {
    std::unique_lock lock(m_navTimelineLock);
    m_navKept.reset();
  }

  // only the join of a play item with the one before it; any other play item (a jump) is held as
  // before, unsaid
  const uint32_t item = m_event.param;
  if (!m_titleInfo || item == 0 || item != m_playItem + 1 || item >= m_titleInfo->clip_count)
    return false;
  const BLURAY_CLIP_INFO& before = m_titleInfo->clips[item - 1];
  const BLURAY_CLIP_INFO& after = m_titleInfo->clips[item];

  JOIN::Facts facts;
  facts.read = fromRead;
  facts.readBytes = readBytes;
  // where the read began: its bytes are the first of the clip (a libbluray that returns them with
  // the play item), or it read nothing (libbluray-9090: they come with the next read)
  if (fromRead && readBytes >= 0)
  {
    const uint64_t position = bd_tell(m_bd);
    if (position >= static_cast<uint64_t>(readBytes))
      facts.readStart = position - static_cast<uint64_t>(readBytes);
  }
  facts.itemStart = JOIN::PlayItemStart(*m_titleInfo, item);
  facts.stillBefore = before.still_mode;
  facts.secondView = KODI::MULTIVIEW::DiscSecondView(m_secondViewWanted, m_stereoscopicDisc, false);
  facts.timeline = m_timelineReader;
  std::optional<KODI::BLURAYTIMELINE::ClipTime> anchor;
  {
    std::unique_lock lock(m_navTimelineLock);
    anchor = m_navAnchor;
    if (m_connectionsPlaylist == m_playlist && item < m_connections.size())
      facts.connectionCondition = m_connections[item];
  }
  facts.anchor = anchor.has_value();
  facts.before = &before;
  facts.after = &after;

  std::string what;
  JOIN::Verdict verdict = JOIN::Decide(facts, &what);
  if (verdict == JOIN::Verdict::NO_CLIP_INFO)
  {
    // the clip information of the two only once everything else holds (copies that libbluray
    // read when it opened the title: no access to the disc)
    CLPI_CL* clipBefore = bd_get_clpi(m_bd, item - 1);
    CLPI_CL* clipAfter = bd_get_clpi(m_bd, item);
    facts.clipBefore = clipBefore;
    facts.clipAfter = clipAfter;
    verdict = JOIN::Decide(facts, &what);
    if (clipBefore)
      bd_free_clpi(clipBefore);
    if (clipAfter)
      bd_free_clpi(clipAfter);
  }

  std::optional<KODI::BLURAYTIMELINE::ClipTime> kept;
  if (verdict == JOIN::Verdict::KEEP)
  {
    kept = JOIN::KeptTime(after.in_time, after.start_time, *anchor);
    if (!kept)
      verdict = JOIN::Verdict::NO_ANCHOR;
  }

  if (verdict != JOIN::Verdict::KEEP)
  {
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - play item {} (clip {}) follows play item {} (clip {}) of "
              "playlist {}: the player opens its streams again for it (connection condition {}): "
              "{}{}",
              item, after.clip_id, item - 1, before.clip_id, m_playlist,
              facts.connectionCondition < 0 ? std::string("not known")
                                            : std::to_string(facts.connectionCondition),
              JOIN::Reason(verdict), what.empty() ? std::string() : " (" + what + ")");
    return false;
  }

  {
    std::unique_lock lock(m_navTimelineLock);
    m_navKept = kept;
  }
  CLog::Log(LOGINFO,
            "CDVDInputStreamBluray - play item {} (clip {}) follows play item {} (clip {}) of "
            "playlist {} seamlessly (connection condition {}) with the same streams: they go on, "
            "without the player opening them again; its packets go on the timeline at {:.3f} s "
            "(its IN time is {:.3f} s, the play item before ended at {:.3f} s of its clip, a step "
            "of {:+.3f} s between the two clocks)",
            item, after.clip_id, item - 1, before.clip_id, m_playlist, facts.connectionCondition,
            kept->startTime / 90000.0, after.in_time / 90000.0, before.out_time / 90000.0,
            (static_cast<double>(after.in_time) - static_cast<double>(before.out_time)) / 90000.0);
  return true;
}

void CDVDInputStreamBluray::NavPlayItem(uint32_t item)
{
  std::unique_lock lock(m_navTimelineLock);
  // (the bytes from here on are of this play item, whatever the timeline does)
  m_presentationStarts.Begin(m_readPos,
                             m_titleInfo && item < m_titleInfo->clip_count
                                 ? std::optional<uint64_t>(m_titleInfo->clips[item].in_time)
                                 : std::nullopt);
  m_playItemTimes.Begin(m_readPos, m_titleInfo && item < m_titleInfo->clip_count
                                       ? std::optional<KODI::BLURAYTIMELINE::ClipTime>(
                                             KODI::BLURAYTIMELINE::ClipTime{
                                                 m_titleInfo->clips[item].in_time,
                                                 m_titleInfo->clips[item].start_time})
                                       : std::nullopt);
  if (m_navKept)
  {
    // the bytes of this read are the first of the play item kept (counted after the event)
    m_clipSpans.Begin(m_readPos, m_navKept);
    m_navKept.reset();
    return;
  }
  // any other play item that the reading goes on into (the first of a demuxer, one after a still,
  // one a seek landed in): its packets keep the clock of its clip, as before, and the timeline of
  // the joins after it is on that clock
  m_clipSpans.Begin(m_readPos, std::nullopt);
  if (m_titleInfo && item < m_titleInfo->clip_count)
    m_navAnchor = KODI::BLURAYTIMELINE::ClipTime{m_titleInfo->clips[item].in_time,
                                                 m_titleInfo->clips[item].start_time};
  else
    m_navAnchor.reset();
}

void CDVDInputStreamBluray::NavRestart()
{
  std::unique_lock lock(m_navTimelineLock);
  m_clipSpans.Clear();
  m_navKept.reset();
  const uint32_t item = m_playItem;
  if (m_titleInfo && item < m_titleInfo->clip_count)
  {
    m_navAnchor = KODI::BLURAYTIMELINE::ClipTime{m_titleInfo->clips[item].in_time,
                                                 m_titleInfo->clips[item].start_time};
    m_presentationStarts.Restart(m_readPos, m_titleInfo->clips[item].in_time);
    m_playItemTimes.Restart(m_readPos, m_navAnchor);
  }
  else
  {
    m_navAnchor.reset();
    m_presentationStarts.Restart(m_readPos, std::nullopt);
    m_playItemTimes.Restart(m_readPos, std::nullopt);
  }
}

void CDVDInputStreamBluray::ReadConnections()
{
  // a playlist of one play item has no join; one read before is not read again
  if (!m_titleInfo || m_titleInfo->clip_count < 2 || m_playlist > MAX_PLAYLIST_ID)
    return;
  {
    std::unique_lock lock(m_navTimelineLock);
    if (m_connectionsPlaylist == m_playlist)
      return;
  }
  std::vector<int> connections(m_titleInfo->clip_count, -1);

  // libbluray keeps the connection condition of a play item to itself: Kodi's own parser reads
  // it from the playlist, as UpdatePlaylistInformation() reads the 3D extension data (a playlist
  // is never scrambled, so the plain VFS is enough)
  bool read = false;
  size_t seamless = 0;
  if (!m_vfsRoot.empty())
  {
    CURL url;
    url.SetProtocol("bluray");
    url.SetHostName(m_vfsRoot);
    XFILE::BlurayPlaylistInformation playlistInfo;
    std::map<unsigned int, XFILE::ClipInformation> clips;
    if (XFILE::CMPLSParser::ReadMPLS(url, m_playlist, playlistInfo, clips,
                                     XFILE::StreamDetails::DEFER) &&
        playlistInfo.playItems.size() == m_titleInfo->clip_count)
    {
      read = true;
      for (size_t i = 0; i < playlistInfo.playItems.size(); ++i)
      {
        connections[i] = static_cast<int>(playlistInfo.playItems[i].connectionCondition);
        if (i > 0 && (connections[i] == 5 || connections[i] == 6))
          ++seamless;
      }
    }
  }
  {
    // (read by the thread that demuxes, KeepStreamsAtJoin())
    std::unique_lock lock(m_navTimelineLock);
    m_connections = std::move(connections);
    m_connectionsPlaylist = m_playlist;
  }
  if (read)
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - playlist {}: {} play items, {} of the {} joins seamless "
              "(connection condition 5 or 6)",
              m_playlist, m_titleInfo->clip_count, seamless, m_titleInfo->clip_count - 1);
  else
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - playlist {}: the connection conditions of its {} play items "
              "could not be read ({}): the player opens its streams again at each join, as before",
              m_playlist, m_titleInfo->clip_count,
              m_vfsRoot.empty() ? "there is no path by which Kodi's own parser could read it"
                                : "Kodi's own parser did not read it");
}

bool CDVDInputStreamBluray::HasGivenUpReading() const
{
  return m_readErrors >= MAX_CONSECUTIVE_READ_ERRORS;
}

int CDVDInputStreamBluray::ReadBlocks(uint8_t* buf, int lba, int num_blocks)
{
  CDVDInputStreamFile* lpstream = m_pstream.get();
  if (!lpstream)
    return -1;
  int64_t offset = static_cast<int64_t>(lba) * 2048;
  std::unique_lock lock(m_readBlocksLock);
  if (lpstream->Seek(offset, SEEK_SET) < 0)
    return -1;
  const int64_t size = static_cast<int64_t>(num_blocks) * 2048;
  if (size > std::numeric_limits<int>::max())
    return -1;
  // Hades: the image is opened with READ_TRUNCATED (OpenStream()), so a read returns what its stream
  // holds: over HTTP, what curl has delivered so far, which at the start of a transfer can be less
  // than a block, and one such read was 0 blocks, which libudfread takes for an error (the disc then
  // failed to open, or its reading stopped). Read on until the blocks asked for are complete or the
  // image ends (a read that gives nothing); a read that fails is an error
  int64_t done = 0;
  while (done < size)
  {
    const int got = lpstream->Read(buf + done, static_cast<int>(size - done));
    if (got < 0)
      return -1;
    if (got == 0)
      break;
    done += got;
  }
  return static_cast<int>(done / 2048);
}

void CDVDInputStreamBluray::UpdateGraphicsRange()
{
  const BLURAY_CLIP_INFO* clip = m_clip;
  if (!clip && m_titleInfo && m_titleInfo->clip_count > 0)
    clip = &m_titleInfo->clips[0];
  if (!clip || !clip->video_streams || clip->video_stream_count == 0)
    return;
  const BLURAY_STREAM_INFO& video = clip->video_streams[0];
  const char* from = m_clip ? "the video of the play item" : "the video of the playlist";
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 5, 0))
  SetGraphicsRange(KODI::BLURAYGRAPHICS::RangeOfVideo(video.dynamic_range_type), from);
  // the colour space an Ultra HD Blu-ray clip declares (0 on a Blu-ray before Ultra HD)
  const uint8_t colorSpace = video.color_space;
#else
  const uint8_t colorSpace = 0;
#endif
  SetGraphicsMatrix(KODI::BLURAYGRAPHICS::MatrixOfVideo(video.format, colorSpace), from);
}

void CDVDInputStreamBluray::SetGraphicsRange(KODI::BLURAYGRAPHICS::Range range, const char* from)
{
  if (m_graphicsRangeSet && m_graphicsRange == range)
    return;
  m_graphicsRangeSet = true;
  m_graphicsRange = range;
  CLog::Log(LOGINFO,
            "CDVDInputStreamBluray - the graphics of the disc (its menus, what BD-J draws) are "
            "taken as {}, as {} says",
            KODI::BLURAYGRAPHICS::RangeName(range), from);
  // Hades: and so is what the disc shows already (a page drawn before this play item)
  RemakeShownGraphics();
}

void CDVDInputStreamBluray::SetGraphicsMatrix(KODI::BLURAYGRAPHICS::Matrix matrix, const char* from)
{
  if (m_graphicsMatrixSet && m_graphicsMatrix == matrix)
    return;
  m_graphicsMatrixSet = true;
  m_graphicsMatrix = matrix;
  CLog::Log(LOGINFO,
            "CDVDInputStreamBluray - the palettes of the disc's graphics in SDR (its menus) are "
            "in the {} matrix, the one of {}",
            KODI::BLURAYGRAPHICS::MatrixName(matrix), from);
  RemakeShownGraphics();
}

void CDVDInputStreamBluray::RemakeShownGraphics()
{
#if (BD_OVERLAY_INTERFACE_VERSION >= 2)
  // (set before the lock: an image drawn meanwhile by an overlay callback takes the new range
  // itself, and one drawn before it is on a plane by now)
  const KODI::BLURAYGRAPHICS::Range range = m_graphicsRange;
  const KODI::BLURAYGRAPHICS::Matrix matrix = m_graphicsMatrix;
  std::unique_lock lock(m_overlayLock);
  unsigned int remade = 0;
  for (SPlane& plane : m_planes)
  {
    for (SOverlay& image : plane.o)
    {
      if (!image)
        continue;
      if (SOverlay copy = KODI::BLURAYGRAPHICS::Remade(*image, range, matrix))
      {
        image = std::move(copy);
        ++remade;
      }
    }
  }
  if (remade == 0)
    return;
  // Once, as the disc would have flushed them (only what draws anything is given: OverlayFlush());
  // nothing is given where nothing shows
  const bool shows = PlaneShows(m_planes[0]) || PlaneShows(m_planes[1]) ||
                     (m_bgVisible && PlaneShows(m_planes[2]));
  CLog::Log(LOGINFO,
            "CDVDInputStreamBluray - {} image(s) that the disc shows already were drawn before "
            "its graphics were taken as {}: they are made again so{}",
            remade, KODI::BLURAYGRAPHICS::RangeName(range),
            shows ? ", and given to the player again"
                  : " (nothing of them shows now: given with the next flush of the disc)");
  if (shows)
    OverlayFlush(-1);
#endif
}

void CDVDInputStreamBluray::OverlayClose()
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  std::unique_lock lock(m_overlayLock);
  for(SPlane& plane : m_planes)
    plane.o.clear();
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->bForced = true;
  group->SetDiscMenu(true);
  group->SetOverlayContainerFlushable(false);
  m_player->OnDiscNavResult(static_cast<void*>(&group), BD_EVENT_MENU_OVERLAY);
  m_hasOverlay = false;
  m_menuShows = false;
#endif
}

void CDVDInputStreamBluray::OverlayInit(SPlane& plane, int w, int h)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  plane.o.clear();
  plane.w = w;
  plane.h = h;
#endif
}

void CDVDInputStreamBluray::OverlayClear(SPlane& plane, int x, int y, int w, int h)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  CRectInt ovr(x
          , y
          , x + w
          , y + h);

  /* fixup existing overlays */
  for(SOverlays::iterator it = plane.o.begin(); it != plane.o.end();)
  {
    CRectInt old((*it)->x
            , (*it)->y
            , (*it)->x + (*it)->width
            , (*it)->y + (*it)->height);

    std::vector<CRectInt> rem = old.SubtractRect(ovr);

    /* if no overlap we are done */
    if(rem.size() == 1 && !(rem[0] != old))
    {
      ++it;
      continue;
    }

    SOverlays add;
    for(std::vector<CRectInt>::iterator itr = rem.begin(); itr != rem.end(); ++itr)
    {
      SOverlay overlay =
          std::make_shared<CDVDOverlayImage>(*(*it), itr->x1, itr->y1, itr->Width(), itr->Height());
      add.push_back(overlay);
    }

    it = plane.o.erase(it);
    plane.o.insert(it, add.begin(), add.end());
  }
#endif
}

bool CDVDInputStreamBluray::ImageShows(const CDVDOverlayImage& image)
{
  if (!image.palette.empty())
    return true;
  // ARGB as libbluray gives it: one 32-bit word for each pixel, alpha in its top byte
  const size_t count = image.pixels.size() / 4;
  for (size_t i = 0; i < count; ++i)
  {
    uint32_t pixel;
    memcpy(&pixel, image.pixels.data() + i * 4, sizeof(pixel));
    if (pixel >> 24)
      return true;
  }
  return false;
}

bool CDVDInputStreamBluray::PlaneShows(const SPlane& plane)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  for (const SOverlay& o : plane.o)
  {
    if (ImageShows(*o))
      return true;
  }
#endif
  return false;
}

void CDVDInputStreamBluray::OverlayFlush(int64_t pts)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->bForced       = true;
  group->iPTSStartTime = static_cast<double>(pts);
  group->iPTSStopTime  = 0;
  group->SetDiscMenu(true);
  group->SetOverlayContainerFlushable(false);

  std::unique_lock lock(m_overlayLock);
  // Hades: back to front - the HAVi background (2), when shown, then PG (0), then IG (1). An
  // image that is fully transparent draws nothing and is not given to the player: a BD-J disc
  // keeps its plane open, and fully transparent, through the film, and it was drawn over every
  // frame of it (the GUI composite over HDR, the picture of native Dolby Vision drawn over). The
  // planes keep it, for what is drawn over it next.
  for (const int planeIdx : {2, 0, 1})
  {
    if (planeIdx == 2 && !m_bgVisible)
      continue;
    for (const SOverlay& o : m_planes[planeIdx].o)
    {
      if (ImageShows(*o))
        group->m_overlays.push_back(o);
    }
  }

  m_player->OnDiscNavResult(static_cast<void*>(&group), BD_EVENT_MENU_OVERLAY);
  // Hades: as before, a flush says menu graphics are up - except one that carries the
  // background plane alone, which is a picture behind the video, not a menu
  if (!(m_planes[0].o.empty() && m_planes[1].o.empty() && !m_planes[2].o.empty()))
    m_hasOverlay = true;
  // Hades: but the disc is in its menu (IsInMenu()) only while the IG plane (the menus of HDMV,
  // the graphics of BD-J) shows something. A BD-J disc keeps its plane open, and fully
  // transparent, through the film, and PG alone is subtitles: taken as a menu, as before, they
  // sent every key to the disc (no seeking, no arrows, no player information) for the whole
  // film. The menus of HDMV are also told by the disc itself (m_menu, BD_EVENT_MENU).
  const bool shows = PlaneShows(m_planes[1]);
  if (shows != m_menuShows.exchange(shows))
    CLog::Log(LOGINFO, "CDVDInputStreamBluray - the menu plane of the disc {}",
              shows ? "shows something: keys go to the disc"
                    : "shows nothing: keys go to the player");
#endif
}

void CDVDInputStreamBluray::SetBackgroundVisible(bool visible)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  if (m_bgVisible.exchange(visible) == visible)
    return;

  bool hasBackground;
  {
    std::unique_lock lock(m_overlayLock);
    hasBackground = !m_planes[2].o.empty();
  }
  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - background plane {}{}",
            visible ? "shown (no playlist open)" : "hidden behind the video",
            hasBackground ? "" : " (empty)");
  // posted again so the change shows without waiting for the disc to draw
  if (hasBackground)
    OverlayFlush(-1);
#endif
}

void CDVDInputStreamBluray::OverlayCallback(const BD_OVERLAY * const ov)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  std::unique_lock lock(m_overlayLock);
  if(ov == nullptr || ov->cmd == BD_OVERLAY_CLOSE)
  {
    OverlayClose();
    return;
  }

  if (ov->plane > 1)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - Ignoring overlay with multiple planes");
    return;
  }

  SPlane& plane(m_planes[ov->plane]);

  if (ov->cmd == BD_OVERLAY_CLEAR)
  {
    plane.o.clear();
    return;
  }

  if (ov->cmd == BD_OVERLAY_INIT)
  {
    OverlayInit(plane, ov->w, ov->h);
    return;
  }

  if (ov->cmd == BD_OVERLAY_DRAW || ov->cmd == BD_OVERLAY_WIPE)
    OverlayClear(plane, ov->x, ov->y, ov->w, ov->h);

  /* uncompress and draw bitmap */
  if (ov->img && ov->cmd == BD_OVERLAY_DRAW && !ov->palette)
  {
    // Hades: the pixels of HDMV are indexes into a palette; one without it has no colours, and
    // taken as an image without a palette its bytes would be read as ARGB, four for each pixel
    if (!m_hdmvImageRefused.exchange(true))
      CLog::Log(LOGWARNING,
                "CDVDInputStreamBluray - an image of the disc's graphics came without its palette: "
                "not drawn (said once)");
  }
  else if (ov->img && ov->cmd == BD_OVERLAY_DRAW)
  {
    SOverlay overlay = std::make_shared<CDVDOverlayImage>();
    // Hades: the graphics of the disc's menu, as the group that carries them says; the renderer
    // sees them one by one, without the group (CRenderer::SubtitleDepth())
    overlay->SetDiscMenu(true);
    // Hades: in the range the disc's graphics are made in: PQ on an HDR playlist of an Ultra HD
    // Blu-ray (BlurayGraphicsRange.h), drawn as the PGS of a PQ video are; in SDR, in the matrix
    // of the video they go over (BT.709 on a disc of HD video)
    const KODI::BLURAYGRAPHICS::Range range = m_graphicsRange;
    const KODI::BLURAYGRAPHICS::Matrix matrix = m_graphicsMatrix;
    overlay->m_isHDROverlay = range == KODI::BLURAYGRAPHICS::Range::PQ;

    if (ov->palette)
    {
      // Hades: the palette as the disc gives it is kept with the image, for a range or a matrix
      // that changes while it is shown (RemakeShownGraphics())
      auto source = std::make_shared<std::vector<uint32_t>>(256);
      for (unsigned i = 0; i < 256; i++)
        (*source)[i] = KODI::BLURAYGRAPHICS::PaletteSourceEntry(
            ov->palette[i].Y, ov->palette[i].Cr, ov->palette[i].Cb, ov->palette[i].T);
      overlay->palette = KODI::BLURAYGRAPHICS::PaletteFromSource(*source, range, matrix);
      overlay->paletteSource = std::move(source);
    }

    // Hades: the sizes are the disc's, 16 bits each way: only the part that the plane shows is
    // made (BlurayGraphicsImage.h), never pixels of the size the disc gives. A disc's graphics lie
    // inside their plane, so what a disc shows is made as before.
    const KODI::BLURAYGRAPHICS::PartShown part =
        KODI::BLURAYGRAPHICS::ShownOf(ov->x, ov->y, ov->w, ov->h, plane.w, plane.h);
    if (part.width != ov->w || part.height != ov->h)
    {
      if (!m_hdmvImageCut.exchange(true))
        CLog::Log(LOGWARNING,
                  "CDVDInputStreamBluray - an image of the disc's graphics of {}x{} at {},{} goes "
                  "past its plane of {}x{}: only its {}x{} inside it is drawn (said once)",
                  ov->w, ov->h, ov->x, ov->y, plane.w, plane.h, part.width, part.height);
    }
    if (!part.Empty())
    {
      KODI::BLURAYGRAPHICS::PixelsShown(ov->img, ov->w, ov->h, part, overlay->pixels);
      overlay->linesize = static_cast<int>(part.width);
      overlay->x = ov->x;
      overlay->y = ov->y;
      overlay->height = static_cast<int>(part.height);
      overlay->width = static_cast<int>(part.width);
      overlay->source_height = plane.h;
      overlay->source_width = plane.w;
      plane.o.push_back(overlay);
    }
  }

  // (Hades: no time of these is on the clock of a clip, so a seamless join that keeps the streams
  // moves none (KeepStreamsAtJoin()). libbluray flushes its menus (IG) with no time (-1: its
  // graphics controller, _render_page() and _render_effect()); its only flushes with a time are
  // those of the subtitles it draws itself (PG and text subtitles), which it draws only with
  // BLURAY_PLAYER_SETTING_DECODE_PG, which Kodi never sets: Kodi decodes the subtitles itself.)
  if (ov->cmd == BD_OVERLAY_FLUSH)
    OverlayFlush(ov->pts);
#endif
}

#ifdef HAVE_LIBBLURAY_BDJ
void CDVDInputStreamBluray::OverlayCallbackARGB(const struct bd_argb_overlay_s * const ov)
{
  std::unique_lock lock(m_overlayLock);
  if (ov == nullptr)
  {
    OverlayClose();
    return;
  }

  // Hades: 0 PG, 1 IG (BD-J's graphics), 2 the HAVi background (BD_OVERLAY_BG, from libbluray
  // 1.5.0; drawn by SamuriHL's libbluray patch 07)
  if (ov->plane > 2)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - Ignoring ARGB overlay on unknown plane {}",
              ov->plane);
    return;
  }

  if (ov->cmd == BD_ARGB_OVERLAY_CLOSE)
  {
    // Hades: one plane closes; the background opens and closes apart from BD-J's graphics, so
    // closing one must not wipe the other. With nothing left, the whole composition closes
    // as before.
    m_planes[ov->plane].o.clear();
    if (m_planes[0].o.empty() && m_planes[1].o.empty() && m_planes[2].o.empty())
      OverlayClose();
    else
    {
      OverlayFlush(-1);
      // the menu graphics closed and the background stays: no menu, as a close said before
      if (m_planes[0].o.empty() && m_planes[1].o.empty())
        m_hasOverlay = false;
      if (m_planes[1].o.empty())
        m_menuShows = false;
    }
    return;
  }

  SPlane& plane(m_planes[ov->plane]);

  if (ov->cmd == BD_ARGB_OVERLAY_INIT)
  {
    OverlayInit(plane, ov->w, ov->h);
    return;
  }

  if (ov->cmd == BD_ARGB_OVERLAY_DRAW)
    OverlayClear(plane, ov->x, ov->y, ov->w, ov->h);

  /* uncompress and draw bitmap */
  if (ov->argb && ov->cmd == BD_ARGB_OVERLAY_DRAW)
  {
    SOverlay overlay = std::make_shared<CDVDOverlayImage>();
    // Hades: what BD-J draws, as for the menus above, and in the same range
    overlay->SetDiscMenu(true);
    overlay->m_isHDROverlay = m_graphicsRange == KODI::BLURAYGRAPHICS::Range::PQ;

    overlay->palette.clear();
    overlay->linesize = ov->w * 4;
    overlay->pixels.resize(static_cast<size_t>(overlay->linesize) * ov->h);

    // argb points into libbluray's full width image, so the last line's stride runs past its end
    for (int row = 0; row < ov->h; ++row)
      memcpy(overlay->pixels.data() + static_cast<size_t>(row) * overlay->linesize,
             ov->argb + static_cast<size_t>(row) * ov->stride, overlay->linesize);

    overlay->x = ov->x;
    overlay->y = ov->y;
    overlay->height = ov->h;
    overlay->width = ov->w;
    overlay->source_height = plane.h;
    overlay->source_width = plane.w;
    plane.o.push_back(overlay);
  }

  if(ov->cmd == BD_ARGB_OVERLAY_FLUSH)
    OverlayFlush(ov->pts);
}
#endif


int CDVDInputStreamBluray::GetTotalTime()
{
  if(m_titleInfo)
    return static_cast<int>(m_titleInfo->duration / 90);
  else
    return 0;
}

int CDVDInputStreamBluray::GetTime()
{
  return m_dispTimeBeforeRead;
}

bool CDVDInputStreamBluray::PosTime(int ms)
{
  if(bd_seek_time(m_bd, ms * 90) < 0)
    return false;
  if (m_pipTail)
    m_pipTail->Clear();

  std::unique_lock lock(m_eventLock);
  ProcessQueuedEvents();
  BeginClipSpan(true);

  return true;
}

int CDVDInputStreamBluray::GetChapterCount()
{
  if(m_titleInfo)
    return static_cast<int>(m_titleInfo->chapter_count);
  else
    return 0;
}

int CDVDInputStreamBluray::GetChapter()
{
  if(m_titleInfo)
    return static_cast<int>(bd_get_current_chapter(m_bd) + 1);
  else
    return 0;
}

void CDVDInputStreamBluray::GetChapterName(std::string& name, int ch)
{
  name.clear();

#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 5, 0))
  if (ch == -1 || ch > GetChapterCount())
    ch = GetChapter();
  if (ch < 1 || ch > GetChapterCount())
    return;

  if (m_titleInfo && m_titleInfo->chapters && m_titleInfo->chapters[ch - 1].chapter_name)
    name = m_titleInfo->chapters[ch - 1].chapter_name;
#endif
}

bool CDVDInputStreamBluray::SeekChapter(int ch)
{
  if(m_titleInfo && bd_seek_chapter(m_bd, ch-1) < 0)
    return false;
  if (m_pipTail)
    m_pipTail->Clear();

  std::unique_lock lock(m_eventLock);
  ProcessQueuedEvents();
  BeginClipSpan(true);

  return true;
}

std::chrono::milliseconds CDVDInputStreamBluray::GetChapterPos(int ch)
{
  if (ch == -1 || ch > GetChapterCount())
    ch = GetChapter();

  if (m_titleInfo && m_titleInfo->chapters)
    return std::chrono::milliseconds{m_titleInfo->chapters[ch - 1].start / 90};
  else
    return std::chrono::milliseconds{0};
}

int64_t CDVDInputStreamBluray::Seek(int64_t offset, int whence)
{
#if LIBBLURAY_BYTESEEK
  if(whence == SEEK_POSSIBLE)
    return 1;
  else if(whence == SEEK_CUR)
  {
    if(offset == 0)
      return bd_tell(m_bd);
    else
      offset += bd_tell(m_bd);
  }
  else if(whence == SEEK_END)
    offset += bd_get_title_size(m_bd);
  else if(whence != SEEK_SET)
    return -1;

  if (m_pipTail)
    m_pipTail->Clear();
  int64_t pos = bd_seek(m_bd, offset);
  if(pos < 0)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Seek - seek to {}, failed with {}", offset, pos);
    return -1;
  }

  if(pos != offset)
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray::Seek - seek to {}, ended at {}", offset, pos);

  return offset;
#else
  if (whence == DVDSTREAM_SEEK_POSSIBLE)
    return 0;
  return -1;
#endif
}

int64_t CDVDInputStreamBluray::GetLength()
{
  return static_cast<int64_t>(bd_get_title_size(m_bd));
}

static bool find_stream(int pid, BLURAY_STREAM_INFO *info, int count, std::string &language)
{
  int i=0;
  for(;i<count;i++,info++)
  {
    if(info->pid == static_cast<uint16_t>(pid))
      break;
  }
  if(i==count)
    return false;
  language = reinterpret_cast<char*>(info->lang);
  return true;
}

static bool is_first_stream(int pid, const BLURAY_STREAM_INFO* info, int count)
{
  return count > 0 && info[0].pid == static_cast<uint16_t>(pid);
}

bool CDVDInputStreamBluray::GetPlaylistStreamLanguage(int pid, std::string& language) const
{
  // The dependent view of a 3D title shares the video stream table with the base view
  if (pid == HDMV_PID_VIDEO || pid == HDMV_PID_VIDEO_SS)
    return find_stream(pid, m_clip->video_streams, m_clip->video_stream_count, language);
  if (HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST)
    return find_stream(pid, m_clip->audio_streams, m_clip->audio_stream_count, language);
  if ((HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
      (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST))
    return find_stream(pid, m_clip->pg_streams, m_clip->pg_stream_count, language);
  if (HDMV_PID_IG_FIRST <= pid && pid <= HDMV_PID_IG_LAST)
    return find_stream(pid, m_clip->ig_streams, m_clip->ig_stream_count, language);

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::GetStreamInfo - unhandled pid {}", pid);
  return false;
}

bool CDVDInputStreamBluray::GetClipStreamLanguage(int pid, std::string& language) const
{
  if (!m_clipInfo)
    return false;

  const CLPI_PROG_INFO& programs{m_clipInfo->program};
  for (unsigned int i = 0; i < programs.num_prog; ++i)
  {
    const CLPI_PROG& program{programs.progs[i]};
    for (unsigned int j = 0; j < program.num_streams; ++j)
    {
      const CLPI_PROG_STREAM& stream{program.streams[j]};
      if (stream.pid != static_cast<uint16_t>(pid))
        continue;

      // The language is three characters, and absent for a stream that has none (video)
      if (stream.lang[0] == 0)
        return false;

      language = std::string(stream.lang, strnlen(stream.lang, sizeof(stream.lang)));
      return true;
    }
  }

  return false;
}

void CDVDInputStreamBluray::GetStreamInfo(int pid, std::string &language)
{
  if(!m_titleInfo || !m_clip)
    return;

  if (GetPlaylistStreamLanguage(pid, language))
    return;

  // The demuxer drops the audio and subtitle streams the playlist does not present (see
  // IsPresentedStream), so this names the others its clip carries, eg. secondary audio or a stream
  // only another play item presents.
  if (!GetClipStreamLanguage(pid, language))
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::GetStreamInfo - no language for pid {} in the playlist or "
              "its clip",
              pid);
}

bool CDVDInputStreamBluray::GetVideoStreamRate(int pid, int& num, int& den) const
{
  if (!m_titleInfo || !m_clip)
    return false;

  for (int i = 0; i < m_clip->video_stream_count; ++i)
  {
    const BLURAY_STREAM_INFO& stream{m_clip->video_streams[i]};
    if (stream.pid != static_cast<uint16_t>(pid))
      continue;
    switch (stream.rate)
    {
      case BLURAY_VIDEO_RATE_24000_1001:
        num = 24000;
        den = 1001;
        return true;
      case BLURAY_VIDEO_RATE_24:
        num = 24;
        den = 1;
        return true;
      case BLURAY_VIDEO_RATE_25:
        num = 25;
        den = 1;
        return true;
      case BLURAY_VIDEO_RATE_30000_1001:
        num = 30000;
        den = 1001;
        return true;
      case BLURAY_VIDEO_RATE_50:
        num = 50;
        den = 1;
        return true;
      case BLURAY_VIDEO_RATE_60000_1001:
        num = 60000;
        den = 1001;
        return true;
      default:
        return false;
    }
  }
  return false;
}

bool CDVDInputStreamBluray::IsDefaultStream(int pid) const
{
  if (!m_titleInfo || !m_clip)
    return false;

  // The clip's stream number table lists the primary streams in stream number order, and a player
  // starts with audio stream number 1 (PSR1) and presentation graphic stream number 1 (PSR2), so
  // the first entry of each is the disc's default.
  if (HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST)
    return is_first_stream(pid, m_clip->audio_streams, m_clip->audio_stream_count);
  if ((HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
      (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST))
    return is_first_stream(pid, m_clip->pg_streams, m_clip->pg_stream_count);

  return false;
}

static bool lists_stream(int pid, const BLURAY_STREAM_INFO* info, int count)
{
  return std::any_of(info, info + count, [pid](const BLURAY_STREAM_INFO& stream)
                     { return stream.pid == static_cast<uint16_t>(pid); });
}

bool CDVDInputStreamBluray::IsPresentedStream(int pid) const
{
  return !m_titleInfo || IsPresentedStream(*m_titleInfo, pid);
}

bool CDVDInputStreamBluray::IsPresentedStream(const BLURAY_TITLE_INFO& title, int pid)
{
  const bool audio{HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST};
  const bool pg{(HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
                (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST)};
  // Not secondary audio, commonly the commentary of a picture-in-picture playlist sharing the clip,
  // which the library does not offer beside a feature, nor text subtitles, played from a sub path
  if (!audio && !pg)
    return true;

  // As in the library, a playlist whose longest play item has no stream number table presents what
  // its clip carries (see CStreamParser), the play item times read as the library reads them, each
  // truncated to milliseconds (see CMPLSParser)
  const std::span<const BLURAY_CLIP_INFO> clips{title.clips, title.clip_count};
  const auto longest{std::ranges::max_element(clips, {}, [](const BLURAY_CLIP_INFO& clip)
                                              { return clip.out_time / 90 - clip.in_time / 90; })};
  if (longest == clips.end() || (longest->video_stream_count == 0 &&
                                 longest->audio_stream_count == 0 && longest->pg_stream_count == 0))
    return true;

  // Any play item of the playlist, as a seamless connection to the next does not reopen the
  // demuxer, and as the library records the streams the playlist presents
  return std::ranges::any_of(
      clips,
      [audio, pid](const BLURAY_CLIP_INFO& clip)
      {
        return audio ? lists_stream(pid, clip.audio_streams, clip.audio_stream_count)
                     : lists_stream(pid, clip.pg_streams, clip.pg_stream_count);
      });
}

void CDVDInputStreamBluray::ReadPip()
{
  m_pip.playlist.reset();
  m_pip.tail.reset();
  m_pip.item = 0;
  m_pip.choice.stopped = m_pip.choice.waits = false;
  m_pipTail.reset();
  const std::string path{StringUtils::Format("BDMV/PLAYLIST/{:05}.mpls", m_playlist)};
  void* data{nullptr};
  int64_t size{0};
  std::optional<KODI::BLURAYPIP::Playlist> playlist;
  if (m_playlist <= MAX_PLAYLIST_ID && bd_read_file(m_bd, path.c_str(), &data, &size) && data)
  {
    playlist =
        KODI::BLURAYPIP::Parse({static_cast<const uint8_t*>(data), static_cast<size_t>(size)});
    std::free(data);
  }
  if (playlist && playlist->Any())
  {
    size_t apart{0};
    size_t withFilm{0};
    size_t lost{0};
    bool video{false};
    for (const auto& item : playlist->items)
    {
      for (const auto* streams : {&item.video, &item.audio})
      {
        for (const auto& s : *streams)
        {
          ++(s.WithFilm() ? withFilm : apart);
          lost += s.readable ? 0 : 1;
          video |= s.WithFilm() && streams == &item.video;
        }
      }
    }
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - playlist {} has a picture-in-picture commentary: {} streams "
              "with the film, {} in a file of their own{}, {} blocks of places",
              m_playlist, withFilm, apart,
              lost > 0 ? StringUtils::Format(" ({} of them with no file to read)", lost) : "",
              playlist->blocks.size());
    m_pip.playlist = std::make_shared<const KODI::BLURAYPIP::Playlist>(std::move(*playlist));
    if (video)
      m_pip.tail = m_pipTail = std::make_shared<KODI::BLURAYPIP::CTail>();
  }
  TellPip();
}

std::shared_ptr<CDVDInputStream> CDVDInputStreamBluray::OpenPipClip(const std::string& clip) const
{
  if (!m_bd)
    return nullptr;
  // (the separator libbluray builds its own stream paths with, as OpenClipStream())
#ifdef TARGET_WINDOWS
  const std::string path{"BDMV\\STREAM\\" + clip + ".m2ts"};
#else
  const std::string path{"BDMV/STREAM/" + clip + ".m2ts"};
#endif
  BD_FILE_H* file{bd_open_file_dec(m_bd, path.c_str())};
  if (!file)
    return nullptr;
  // 768 KiB at a time: a window has a fifth of the bytes of a film, or less
  auto stream{std::make_shared<CDVDInputStreamBlurayFile>(m_item, file, 128)};
  if (!stream->Open())
    return nullptr;
  return stream;
}

void CDVDInputStreamBluray::TellPipTime(std::optional<double> time) const
{
#if defined(BLURAY_GAIN_OVERALL)
  bd_set_secondary_video_time(m_bd, time ? std::llround(*time * 90000.0 / DVD_TIME_BASE) : -1);
#endif
}

std::vector<uint8_t> CDVDInputStreamBluray::ReadPipClipInfo(const std::string& clip) const
{
  std::vector<uint8_t> info;
  void* data{nullptr};
  int64_t size{0};
  if (m_bd && bd_read_file(m_bd, ("BDMV/CLIPINF/" + clip + ".clpi").c_str(), &data, &size) && data)
  {
    const uint8_t* bytes{static_cast<const uint8_t*>(data)};
    info.assign(bytes, bytes + size);
    std::free(data);
  }
  return info;
}

void CDVDInputStreamBluray::TellPip()
{
  m_player->OnDiscNavResult(&m_pip, BD_EVENT_SECONDARY_VIDEO);
}

void CDVDInputStreamBluray::UpdatePip(const BD_EVENT& event)
{
  KODI::BLURAYPIP::Choice choice{m_pip.choice};
  switch (event.event)
  {
    case BD_EVENT_SECONDARY_VIDEO:
      choice.videoOn = event.param != 0;
      break;
    case BD_EVENT_SECONDARY_VIDEO_SIZE:
      choice.size = event.param;
      break;
    case BD_EVENT_SECONDARY_VIDEO_STREAM:
      choice.video = event.param;
      break;
    case BD_EVENT_SECONDARY_AUDIO:
      choice.audioOn = event.param != 0;
      break;
    case BD_EVENT_SECONDARY_AUDIO_STREAM:
      choice.audio = event.param;
      break;
    case BD_EVENT_PIP_PG_TEXTST:
      choice.textOn = event.param != 0;
      break;
    case BD_EVENT_PIP_PG_TEXTST_STREAM:
      choice.text = event.param;
      break;
#if defined(BLURAY_GAIN_OVERALL)
    case BD_EVENT_SECONDARY_VIDEO_CLIP_POSITION:
      // (the size comes next, and with it they are in use)
      m_pipClipPosition = event.param;
      return;
    case BD_EVENT_SECONDARY_VIDEO_CLIP_SIZE:
      choice.part = {static_cast<int>(m_pipClipPosition >> 16),
                     static_cast<int>(m_pipClipPosition & 0xFFFF),
                     static_cast<int>(event.param >> 16), static_cast<int>(event.param & 0xFFFF)};
      break;
    case BD_EVENT_SECONDARY_VIDEO_CONTROL:
      choice.starts += event.param == BLURAY_PIP_START ? 1 : 0;
      choice.stopped = event.param == BLURAY_PIP_STOP;
      choice.waits = event.param == BLURAY_PIP_PAUSE;
      break;
    case BD_EVENT_AUDIO_GAIN:
    {
      const uint32_t attenuation{event.param & 0xFFFF};
      const float gain{attenuation == 0xFFFF ? 0.0f : std::pow(10.0f, attenuation / -2000.0f)};
      switch (event.param >> 16)
      {
        case BLURAY_GAIN_OVERALL:
          m_pipOverallGain = gain;
          break;
        case BLURAY_GAIN_PRIMARY:
          m_pipFilmGain = gain;
          break;
        case BLURAY_GAIN_SECONDARY:
          m_pipCommentaryGain = gain;
          break;
        default:
          break;
      }
      choice.filmGain = m_pipOverallGain * m_pipFilmGain;
      choice.commentaryGain = m_pipOverallGain * m_pipCommentaryGain;
      break;
    }
#endif
    default:
      break;
  }
  if (choice == m_pip.choice)
    return;
  m_pip.choice = choice;
  TellPip();
}

void CDVDInputStreamBluray::TellPipText(unsigned int text)
{
#if defined(BLURAY_GAIN_OVERALL)
  if (text != 0 || m_pip.choice.textOn)
    bd_select_stream(m_bd, BLURAY_PIP_PG_TEXTST_STREAM, text != 0 ? text : m_pip.choice.text,
                     text != 0 ? 1 : 0);
#endif
}

CDVDInputStreamBluray::Commentary CDVDInputStreamBluray::NextCommentary(int subtitles)
{
#if defined(BLURAY_GAIN_OVERALL)
  if (!m_bd)
    return Commentary::NONE;
  if (!m_pipWanted)
    return Commentary::OFF;

  std::unique_lock lock(m_eventLock);
  const std::vector<KODI::BLURAYPIP::Offer> offers{m_pip.OffersNow()};
  if (offers.empty())
    return Commentary::NONE;
  const unsigned int next{(m_pip.ChosenNow() + 1) % (static_cast<unsigned int>(offers.size()) + 1)};
  const bool on{next != 0};
  const KODI::BLURAYPIP::Offer offer{
      on ? offers[next - 1] : KODI::BLURAYPIP::Offer{m_pip.choice.video, m_pip.choice.audio}};
  const bool video{on ? offer.video != 0 : m_pip.choice.videoOn};
  const bool audio{on ? offer.audio != 0 : m_pip.choice.audioOn};
  // with subtitles, in the language of those that are shown
  const unsigned int text{on ? m_pip.TextWith(offer.video, subtitles) : 0};

  // (the register is written as a menu of the disc does, and comes back in the events)
  int told{0};
  if (video || m_pip.choice.videoOn)
    told = bd_select_stream(m_bd, BLURAY_SECONDARY_VIDEO_STREAM, offer.video, on && video ? 1 : 0);
  if (audio || m_pip.choice.audioOn)
    told = std::max(told, bd_select_stream(m_bd, BLURAY_SECONDARY_AUDIO_STREAM, offer.audio,
                                           on && audio ? 1 : 0));
  CLog::Log(LOGINFO, "CDVDInputStreamBluray - the user asks for {} (of {}; video {}, audio {}): {}",
            on ? StringUtils::Format("the commentary {}", next) : "no commentary", offers.size(),
            offer.video, offer.audio,
            told > 0 ? "the disc is told" : "the disc does not let it be changed now");
  if (told <= 0)
    return Commentary::REFUSED;
  // (where the disc does not let these be changed, the commentary is without them)
  TellPipText(text);
  TakeUserInputEvents();
  return Commentary::CHANGED;
#else
  return Commentary::NONE;
#endif
}

void CDVDInputStreamBluray::UpdatePlaylistInformation()
{
  // Hades: only for a disc whose second view is to be read. For any other disc nothing is
  // read here, nothing is written and no lock is taken.
  if (!KODI::MULTIVIEW::DiscSecondView(m_secondViewWanted, m_stereoscopicDisc, false))
    return;

  // Hades: what is known of the playlist is asked for by the thread that demuxes while the
  // events of the disc are processed here, by that thread or by the one of the application.
  // The playlist is read into a local and exchanged under the lock that the askers take.
  {
    std::unique_lock lock(m_playlistInfoLock);
    m_playlistInfoValid = false;
    m_playlistInfo = {};
  }
  m_offsetMetadata->Flush();
  m_playingAngle = bd_get_current_angle(m_bd);

  if (m_vfsRoot.empty() || m_playlist > MAX_PLAYLIST_ID)
  {
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - playlist {} is not read for 3D information ({}): its "
              "base view plays alone",
              m_playlist,
              m_vfsRoot.empty() ? "there is no path by which Kodi's own parser could read it"
                                : "it has no number of a playlist");
    return;
  }

  // The stereoscopic sub-path lives in the playlist extension data. libbluray parses it
  // but keeps it private, so read the playlist ourselves. Playlists are never scrambled,
  // even on an AACS disc, so the plain VFS is enough.
  CURL url;
  url.SetProtocol("bluray");
  url.SetHostName(m_vfsRoot);

  // Only the extension sub-paths are needed, so there is no reason to read the clips' .clpi.
  XFILE::BlurayPlaylistInformation playlistInfo;
  if (!XFILE::CMPLSParser::ReadMPLS(url, m_playlist, playlistInfo, m_clipCache,
                                    XFILE::StreamDetails::DEFER))
  {
    CLog::Log(LOGINFO, "CDVDInputStreamBluray - could not read playlist {} for 3D information: "
                       "its base view plays alone",
              m_playlist);
    return;
  }

  // Hades: only the sub-path of the stereoscopic video names the second view
  const size_t all{playlistInfo.extensionSubPlayItems.size()};
  const size_t secondView{static_cast<size_t>(
      std::ranges::count_if(playlistInfo.extensionSubPlayItems,
                            [](const XFILE::SubPlayItemInformation& item)
                            { return KODI::MULTIVIEW::IsSecondViewSubPath(item.subPathType); }))};
  const bool baseViewIsRightEye{playlistInfo.baseViewIsRightEye};

  {
    std::unique_lock lock(m_playlistInfoLock);
    m_playlistInfo = std::move(playlistInfo);
    m_playlistInfoValid = true;
  }

  // Hades: one line for each playlist of such a disc, with the eye of the base view as Kodi
  // reads it from the playlist and as libbluray does
  if (secondView)
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - playlist {} has {} stereoscopic sub play item(s) (and {} "
              "of other sub-paths of its extension data); MVC_Base_view_R_flag {} (libbluray: "
              "{})",
              m_playlist, secondView, all - secondView, baseViewIsRightEye ? 1 : 0,
              m_titleInfo ? (m_titleInfo->mvc_base_view_r_flag ? "1" : "0") : "no title");
  else
    CLog::Log(LOGINFO,
              "CDVDInputStreamBluray - playlist {} names no second view ({} sub play item(s) of "
              "other sub-paths of its extension data)",
              m_playlist, all);
}

bool CDVDInputStreamBluray::IsStereoscopic() const
{
  std::unique_lock lock(m_playlistInfoLock);
  return m_playlistInfoValid &&
         std::ranges::any_of(m_playlistInfo.extensionSubPlayItems,
                             [](const XFILE::SubPlayItemInformation& item)
                             { return KODI::MULTIVIEW::IsSecondViewSubPath(item.subPathType); });
}

bool CDVDInputStreamBluray::IsStereoscopicDisc() const
{
  return m_stereoscopicDisc;
}

bool CDVDInputStreamBluray::GetStereoscopicClip(unsigned int& clip,
                                                std::string& codec,
                                                std::chrono::milliseconds& inTime,
                                                unsigned int& playItem,
                                                bool& baseViewIsRightEye,
                                                const char*& why) const
{
  playItem = m_playItem;
  const unsigned int angle{m_playingAngle};

  std::unique_lock lock(m_playlistInfoLock);

  if (!m_playlistInfoValid)
  {
    why = "its playlist was not read";
    return false;
  }

  // There is one stereoscopic sub play item in sync with each play item of the main path.
  // Not all discs fill in the sync id, so fall back to matching by position.
  // Hades: among the sub play items of the stereoscopic video, which are not the only ones
  // that the extension data can hold.
  const XFILE::SubPlayItemInformation* subPlayItem{nullptr};
  const XFILE::SubPlayItemInformation* byPosition{nullptr};
  unsigned int position{0};
  for (const XFILE::SubPlayItemInformation& item : m_playlistInfo.extensionSubPlayItems)
  {
    if (!KODI::MULTIVIEW::IsSecondViewSubPath(item.subPathType))
      continue;
    if (!subPlayItem && item.syncPlayItemId == playItem)
      subPlayItem = &item;
    if (position++ == playItem)
      byPosition = &item;
  }
  if (!subPlayItem)
    subPlayItem = byPosition;
  if (!subPlayItem)
  {
    why = position ? "its playlist names no second view for it"
                   : "its playlist names no second view";
    return false;
  }

  // Hades: the clip of the angle that plays
  const size_t angles{playItem < m_playlistInfo.playItems.size()
                          ? m_playlistInfo.playItems[playItem].angleClips.size()
                          : 1};
  const auto index{
      KODI::MULTIVIEW::SecondViewClipOfAngle(angle, angles, subPlayItem->clips.size())};
  if (!index)
  {
    why = "its playlist names no second view for the angle that plays";
    return false;
  }

  clip = subPlayItem->clips[*index].clip;
  codec = subPlayItem->clips[*index].codec;
  inTime = subPlayItem->inTime;
  baseViewIsRightEye = m_playlistInfo.baseViewIsRightEye;
  why = nullptr;

  return true;
}

bool CDVDInputStreamBluray::IsBaseViewRightEye() const
{
  return m_titleInfo && m_titleInfo->mvc_base_view_r_flag != 0;
}

int CDVDInputStreamBluray::GetSubtitleOffsetSequence(unsigned int pid, const char*& why) const
{
  why = nullptr;

  // Hades: the playlist is exchanged under its lock (UpdatePlaylistInformation())
  std::unique_lock lock(m_playlistInfoLock);
  if (!m_playlistInfoValid || m_playlistInfo.playItems.empty())
    return -1;

  // Hades: a playlist of the disc that has no second view (a 2D extra of a 3D disc) places
  // nothing in depth either, and says nothing in the log
  if (std::ranges::none_of(m_playlistInfo.extensionSubPlayItems,
                           [](const XFILE::SubPlayItemInformation& subItem)
                           { return KODI::MULTIVIEW::IsSecondViewSubPath(subItem.subPathType); }))
    return -1;

  const auto& playItems{m_playlistInfo.playItems};
  const uint32_t item{m_playItem};
  const auto& playItem{item < playItems.size() ? playItems[item] : playItems.front()};

  for (const auto& stream : playItem.presentationGraphicStreams)
  {
    if (stream.packetIdentifier != pid)
      continue;

    if (!stream.offsetSequenceRead)
    {
      why = "the playlist's stereoscopic table does not reach this stream";
      return -1;
    }

    if (stream.offsetSequenceId == XFILE::NO_OFFSET_SEQUENCE)
    {
      why = "the playlist names none for it";
      return -1;
    }

    why = "named by the playlist";
    return static_cast<int>(stream.offsetSequenceId);
  }

  why = "the playlist does not list this stream";
  return -1;
}

// Hades: the formats of video that BlurayAnalysis.h reads as numbers
static_assert(BLURAY_VIDEO_FORMAT_480I == 1 && BLURAY_VIDEO_FORMAT_576I == 2 &&
                  BLURAY_VIDEO_FORMAT_480P == 3 && BLURAY_VIDEO_FORMAT_1080I == 4 &&
                  BLURAY_VIDEO_FORMAT_720P == 5 && BLURAY_VIDEO_FORMAT_1080P == 6 &&
                  BLURAY_VIDEO_FORMAT_576P == 7 && BLURAY_VIDEO_FORMAT_2160P == 8,
              "libbluray's video formats are those of KODI::BLURAYANALYSIS::PgPlane()");

int CDVDInputStreamBluray::GetVideoStreamFormat(int pid) const
{
  // Hades: (m_clip is what ProcessEvent() changes)
  std::unique_lock lock(m_eventLock);
  if (!m_titleInfo || !m_clip)
    return 0;

  for (int i = 0; i < m_clip->video_stream_count; ++i)
  {
    const BLURAY_STREAM_INFO& stream{m_clip->video_streams[i]};
    if (pid < 0 || stream.pid == static_cast<uint16_t>(pid))
      return stream.format;
  }
  return 0;
}

std::vector<uint8_t> CDVDInputStreamBluray::ReadClipStart(size_t size)
{
  std::string clip;
  {
    // Hades: the clip of the play item is taken under the lock, and the disc is read without it
    std::unique_lock lock(m_eventLock);
    if (!m_bd || !m_clip)
      return {};
    clip = m_clip->clip_id;
  }

  // (the separator libbluray builds its own stream paths with, as OpenClipStream())
#ifdef TARGET_WINDOWS
  const std::string path{"BDMV\\STREAM\\" + clip + ".m2ts"};
#else
  const std::string path{"BDMV/STREAM/" + clip + ".m2ts"};
#endif

  BD_FILE_H* file{bd_open_file_dec(m_bd, path.c_str())};
  if (!file)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - the start of clip {} cannot be opened", path);
    return {};
  }

  std::vector<uint8_t> data(size);
  size_t got = 0;
  while (got < size)
  {
    const int64_t read{file->read(file, data.data() + got, static_cast<int64_t>(size - got))};
    if (read <= 0)
      break;
    got += static_cast<size_t>(read);
  }
  file->close(file);
  data.resize(got);
  return data;
}

std::shared_ptr<CDVDInputStreamBlurayFile> CDVDInputStreamBluray::OpenClipStream(
    unsigned int clip, const std::string& codec)
{
  if (!m_bd)
    return nullptr;

  // libbluray matches this prefix to decide that the file needs descrambling, so it has to
  // use the same separator libbluray builds its own stream paths with.
#ifdef TARGET_WINDOWS
  static constexpr const char* STREAM_DIR = "BDMV\\STREAM\\";
#else
  static constexpr const char* STREAM_DIR = "BDMV/STREAM/";
#endif

  std::string extension{StringUtils::ToLower(codec)};
  if (extension.empty())
    extension = "m2ts";

  const std::string path{StringUtils::Format("{}{:05}.{}", STREAM_DIR, clip, extension)};

  BD_FILE_H* file{bd_open_file_dec(m_bd, path.c_str())};
  if (!file)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - failed to open clip {}", path);
    return nullptr;
  }

  // The dependent view cannot be framed by the H.264 parser, so the demuxer has to use the
  // transport stream framing instead.
  CFileItem item{m_item};
  item.SetProperty("noparse", true);

  auto stream{std::make_shared<CDVDInputStreamBlurayFile>(item, file)};
  if (!stream->Open())
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - failed to read clip {}", path);
    return nullptr;
  }

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - opened dependent view clip {}", path);

  return stream;
}

CDVDInputStream::ENextStream CDVDInputStreamBluray::NextStream()
{
  // Hades: (the events of the disc are taken by one thread at a time)
  std::unique_lock lock(m_eventLock);
  // Hades: a playlist played directly opens its demuxer again for a play item that does not join
  // the one before seamlessly (Read())
  if (!m_navmode && !m_aborted && !HasGivenUpReading() &&
      (m_hold == HOLD_HELD || m_hold == HOLD_DATA))
  {
    m_hold = HOLD_DATA;
    return NEXTSTREAM_OPEN;
  }
  if (!m_navmode || m_aborted || m_hold == HOLD_ERROR || HasGivenUpReading())
    return NEXTSTREAM_NONE;

  /* process any current event, then all queued up events */
  ProcessQueuedEvents();

  // The last read error can be queued with the events of a clip boundary
  if (HasGivenUpReading())
    return NEXTSTREAM_NONE;

  if(m_hold == HOLD_STILL)
    return NEXTSTREAM_RETRY;

  // Hades: the demuxer opened next starts on the clock of the play item being played
  NavRestart();
  m_hold = HOLD_DATA;
  return NEXTSTREAM_OPEN;
}

int CDVDInputStreamBluray::GetBdjWaitState(bool drain)
{
#if defined(BD_HAVE_BDJ_WAITING_FOR_PLAYBACK)
  std::unique_lock lock(m_eventLock);
  if (m_bd == nullptr || !m_navmode || m_aborted || m_hold == HOLD_ERROR)
    return 0;

  // BD-J starts playlists (and changes titles) on its own threads; the events it queues are
  // what move us on, so consume them before asking
  if (drain)
    ProcessQueuedEvents();

  const int state = bd_bdj_waiting_for_playback(m_bd);
  // the background is behind the video: shown only while no playlist is open, not while one
  // is selected and about to start
  SetBackgroundVisible(state == 1);
  return state;
#else
  return 0;
#endif
}

bool CDVDInputStreamBluray::IsBdjStill()
{
  std::unique_lock lock(m_eventLock);
  return m_bd != nullptr && m_navmode && !m_aborted && m_hold == HOLD_STILL && IsBdjTitle();
}

void CDVDInputStreamBluray::StampBdjPending()
{
#if defined(BD_BDJ_PRESENTATION_TIMING)
  if (!m_bdjTiming || !IsBdjTitle())
    return;
  uint32_t seq = bd_bdj_pending_seq(m_bd);
  if (seq == 0)
  {
    m_bdjWaitSince = {};
    return;
  }
  if (seq == m_bdjStampedSeq)
    return;
  m_bdjStampedSeq = seq;
  // the player thread, inside the demuxer's read: the player stamps it with where it is
  m_player->OnDiscNavResult(&seq, BD_EVENT_BDJ_PRESENTATION_STAMP);
#endif
}

void CDVDInputStreamBluray::WaitForBdjPresentation()
{
#if defined(BD_BDJ_PRESENTATION_TIMING)
  if (!m_bdjTiming || !IsBdjTitle() || bd_bdj_pending_seq(m_bd) == 0)
  {
    m_bdjWaitSince = {};
    return;
  }

  // the player releases what its clock reached; paused or filling its buffers, it releases all
  m_player->OnDiscNavResult(nullptr, BD_EVENT_BDJ_PRESENTATION_STAMP);
  if (bd_bdj_pending_seq(m_bd) == 0)
  {
    m_bdjWaitSince = {};
    return;
  }

  // Fail-safe: a picture that does not get there (a stalled decoder, a clock that does not run)
  // must not keep this thread here. Past what any buffer holds, hand everything over, as
  // without presentation timing.
  constexpr auto BDJ_WAIT_LIMIT = 20s;
  const auto now = std::chrono::steady_clock::now();
  if (m_bdjWaitSince == std::chrono::steady_clock::time_point{})
    m_bdjWaitSince = now;
  else if (now - m_bdjWaitSince > BDJ_WAIT_LIMIT)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - the picture did not reach what the BD-J "
                          "application waits for in {} s: handing everything over",
              std::chrono::duration_cast<std::chrono::seconds>(BDJ_WAIT_LIMIT).count());
    bd_bdj_release_all(m_bd);
    m_bdjWaitSince = {};
    return;
  }
  KODI::TIME::Sleep(5ms);
#endif
}

void CDVDInputStreamBluray::ReleaseBdjEvents(uint32_t seq)
{
#if defined(BD_BDJ_PRESENTATION_TIMING)
  if (m_bd && m_bdjTiming)
    bd_bdj_release(m_bd, seq);
#endif
}

void CDVDInputStreamBluray::ReleaseAllBdjEvents()
{
#if defined(BD_BDJ_PRESENTATION_TIMING)
  if (m_bd && m_bdjTiming)
    bd_bdj_release_all(m_bd);
#endif
}

void CDVDInputStreamBluray::UserInput(bd_vk_key_e vk)
{
  if(m_bd == nullptr || !m_navmode)
    return;

  int ret = bd_user_input(m_bd, -1, vk);
  if (ret < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::UserInput - user input failed");
  }
  else
    TakeUserInputEvents();
}

bool CDVDInputStreamBluray::TakesColourKeys() const
{
  return m_bd != nullptr && m_navmode && m_title && m_title->bdj == 1;
}

bool CDVDInputStreamBluray::ColourKey(int colour)
{
  // libbluray names them BD_VK_RED, BD_VK_GREEN, BD_VL_YELLOW and BD_VK_BLUE (keys.h); BD-J
  // gives them to the application as VK_COLORED_KEY_0 to _3
  static constexpr bd_vk_key_e keys[] = {BD_VK_RED, BD_VK_GREEN, BD_VL_YELLOW, BD_VK_BLUE};
  if (colour < 0 || colour > 3 || !TakesColourKeys())
    return false;
  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::ColourKey - {} to the BD-J application",
            colour == 0   ? "red"
            : colour == 1 ? "green"
            : colour == 2 ? "yellow"
                          : "blue");
  UserInput(keys[colour]);
  return true;
}

void CDVDInputStreamBluray::TakeUserInputEvents()
{
  // Hades: this can be the thread of the application, while the one that plays reads the disc and
  // takes its events too (m_event, ProcessEvent()). Under m_eventLock, one at a time. While that
  // one reads, or while an event that a read returned waits for NextStream() (a held one), what is
  // queued is left to it: it takes the queue in order, after that event. (Before, this drain took
  // m_event from under the read, and its last bd_get_event() wrote BD_EVENT_NONE over a held
  // event, which NextStream() then never processed.)
  std::unique_lock lock(m_eventLock);
  if (m_readInFlight || m_event.event != BD_EVENT_NONE)
    return;

  /* process all queued up events */
  while (bd_get_event(m_bd, &m_event))
  {
    // one that the thread that reads holds on (a new title, playlist or play item, an angle, a
    // seek, a still) or waits on is left for it in m_event, which Read() takes as one that a read
    // returned: held there as before, not processed here without holding
    if (IsReaderEvent(m_event.event))
      return;
    ProcessEvent();
  }
}

bool CDVDInputStreamBluray::IsReaderEvent(uint32_t event)
{
  switch (event)
  {
    case BD_EVENT_SEEK:
    case BD_EVENT_TITLE:
    case BD_EVENT_ANGLE:
    case BD_EVENT_PLAYLIST:
    case BD_EVENT_PLAYITEM:
    case BD_EVENT_STILL_TIME:
    case BD_EVENT_IDLE:
      return true;
    default:
      return false;
  }
}

void CDVDInputStreamBluray::ProcessQueuedEvents()
{
  // (m_eventLock held) the event left in m_event first - one that a read held for NextStream(),
  // or one that TakeUserInputEvents() left for this thread - then the queue, in order
  if (m_event.event != BD_EVENT_NONE)
    ProcessEvent();
  while (bd_get_event(m_bd, &m_event))
    ProcessEvent();
}

bool CDVDInputStreamBluray::MouseMove(const CPoint &point)
{
  if (m_bd == nullptr || !m_navmode)
    return false;

  // Disable mouse selection for BD-J menus, since it's not implemented in libbluray as of version 1.0.2
  if (m_title && m_title->bdj == 1)
    return false;

  if (bd_mouse_select(m_bd, -1, static_cast<uint16_t>(point.x), static_cast<uint16_t>(point.y)) < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseMove - mouse select failed");
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::MouseClick(const CPoint &point)
{
  if (m_bd == nullptr || !m_navmode)
    return false;

  // Disable mouse selection for BD-J menus, since it's not implemented in libbluray as of version 1.0.2
  if (m_title && m_title->bdj == 1)
    return false;

  if (bd_mouse_select(m_bd, -1, static_cast<uint16_t>(point.x), static_cast<uint16_t>(point.y)) < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseClick - mouse select failed");
    return false;
  }

  if (bd_user_input(m_bd, -1, BD_VK_MOUSE_ACTIVATE) >= 0)
    return true;

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseClick - mouse click (user input) failed");
  return false;
}

bool CDVDInputStreamBluray::OnMenu()
{
  if(m_bd == nullptr || !m_navmode)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - navigation mode not enabled");
    return false;
  }

  // we can not use this event to track a possible popup menu state since bd-j blu-rays can
  // toggle the popup menu on their own without firing this event, and if they do this, our
  // internal tracking state would be wrong. So just process and return.
  if(bd_user_input(m_bd, -1, BD_VK_POPUP) >= 0)
  {
    return true;
  }

  // A disc that lists no titles, such as a copy of the movie alone, has no menu to show, and
  // calling its top menu can end playback
  const BLURAY_DISC_INFO* discInfo{bd_get_disc_info(m_bd)};
  if (discInfo && discInfo->num_titles == 0)
  {
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::OnMenu - popup failed, and the disc lists no titles");
    return false;
  }

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - popup failed, trying root");

  if (bd_user_input(m_bd, -1, BD_VK_ROOT_MENU) >= 0)
  {
    return true;
  }

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - root failed, trying explicit");
  if (bd_menu_call(m_bd, -1) <= 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - root failed");
    return false;
  }
  return true;
}

bool CDVDInputStreamBluray::IsInMenu()
{
  if(m_bd == nullptr || !m_navmode)
    return false;

  // since there is no way to tell in a BD-J blu-ray when a popup menu actually is visible,
  // we have to assume that the blu-ray is in menu/navigation mode when there is an overlay
  // on screen, even if it might be invisible (which is impossible to detect)
  // (Hades: an overlay that shows nothing is no menu: m_menuShows, OverlayFlush(); and a BD-J
  // title is in a menu only while its graphics plane shows something: BlurayMenuState.h)
  return KODI::BLURAYMENU::DiscTakesKeys(m_title && m_title->bdj == 1, m_menu, m_menuShows);
}

void CDVDInputStreamBluray::SkipStill()
{
  if(m_bd == nullptr || !m_navmode)
    return;

  // Hades: (the events of the disc are taken by one thread at a time)
  std::unique_lock lock(m_eventLock);
  if ( m_hold == HOLD_STILL)
  {
    m_hold = HOLD_HELD;
    bd_read_skip_still(m_bd);

    /* process all queued up events */
    ProcessQueuedEvents();
  }
}

bool CDVDInputStreamBluray::CanSeek()
{
  return !IsInMenu() || !m_isInMainMenu;
}

MenuType CDVDInputStreamBluray::GetSupportedMenuType()
{
  if (m_navmode)
  {
    return MenuType::NATIVE;
  }
  return MenuType::NONE;
}

void CDVDInputStreamBluray::SetupPlayerSettings()
{
  int region = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_BLURAY_PLAYERREGION);
  if ( region != BLURAY_REGION_A
    && region != BLURAY_REGION_B
    && region != BLURAY_REGION_C)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray::Open - Blu-ray region must be set in setting, assuming region A");
    region = BLURAY_REGION_A;
  }
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_REGION_CODE, static_cast<uint32_t>(region));
#ifdef BD_HAVE_BDJ_NETWORK_SETTING
  // Hades, BD-Live: the Internet for the Java of a disc, off by default (bluray.hadesbdlive);
  // libbluray takes it before the disc is handed to the BD-J service
  const bool bdLive = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      std::string(KODI::BLURAYJAVA::BDLIVE_SETTING));
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_BDJ_NETWORK,
                        bdLive ? BLURAY_BDJ_NETWORK_INTERNET : BLURAY_BDJ_NETWORK_NONE);
  CLog::Log(LOGINFO, "CDVDInputStreamBluray::Open - BD-Live: {}",
            bdLive ? "on: the Java of a disc may reach IPv4 addresses of the Internet only"
                   : "off: the Java of a disc has no network");
#endif
#ifdef BD_HAVE_VIDEO_PREROLL
  // Hades: the primary video of a play item from the random-access picture at or before its IN
  // time, so that its first pictures can be decoded; the demuxer marks the ones before IN, and the
  // decoder does not present them (BlurayPreroll.h)
  m_videoPreroll = bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_VIDEO_PREROLL, 1) != 0;
  CLog::Log(LOGINFO, "CDVDInputStreamBluray::Open - the video of a play item {}",
            m_videoPreroll ? "comes from the random-access picture at or before its IN time; the "
                             "pictures before IN are decoded and not presented"
                           : "comes from its IN time (libbluray did not take the setting)");
#endif
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PARENTAL, 99);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_3D_CAP, 0xffffffff);
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 0, 2))
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_UHD_CAP, 0xffffffff);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_UHD_DISPLAY_CAP, 0xffffffff);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_HDR_PREFERENCE, 0xffffffff);
#endif

  // Since 1.1.0 libbluray raises the player profile itself once it has read the disc index -
  // profile 6 for UHD, profile 5 for Blu-ray 3D. Claiming a profile up front defeats that:
  // the 3D initialisation is skipped whenever the application already asked for profile
  // version 0x0300 or newer, so a 3D disc is left believing the player cannot do 3D.
#if (BLURAY_VERSION < BLURAY_VERSION_CODE(1, 0, 2))
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_5_v2_4);
#elif (BLURAY_VERSION < BLURAY_VERSION_CODE(1, 1, 0))
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_6_v3_1);
#else
  // Hades: ... unless the second view of a 3D disc is not wanted here (the setting, the
  // display, this build: KODI::MULTIVIEW::DiscWanted()) and "Simulate a 3D display" is off
  // (KODI::MULTIVIEW::Persona3D()). The profile is then announced as it always was, and every
  // disc finds the player that it found until now. Otherwise a disc that turns out to declare
  // no 3D content has it announced once it is open (Open()).
  if (KODI::MULTIVIEW::ProfileBeforeOpen(m_persona3D))
    bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_6_v3_1);
#endif

  const std::string audioLang{g_langInfo.GetDVDAudioLanguage().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_AUDIO_LANG, audioLang.c_str());

  const std::string subtitleLang{g_langInfo.GetDVDSubtitleLanguage().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_PG_LANG, subtitleLang.c_str());

  const std::string menuLang{g_langInfo.GetDVDMenuLanguage().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_MENU_LANG, menuLang.c_str());

  const std::string countryCode{g_langInfo.GetRegionCodeAlpha2()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_COUNTRY_CODE, countryCode.c_str());

#ifdef HAVE_LIBBLURAY_BDJ
  std::string cacheDir = CSpecialProtocol::TranslatePath("special://userdata/cache/bluray/cache");
  std::string persistentDir = CSpecialProtocol::TranslatePath("special://userdata/cache/bluray/persistent");
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_PERSISTENT_ROOT, persistentDir.c_str());
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_CACHE_ROOT, cacheDir.c_str());
#endif
}

bool CDVDInputStreamBluray::OpenStream(CFileItem &item)
{
  unsigned int flags = XFILE::READ_TRUNCATED | XFILE::READ_BITRATE | XFILE::READ_NO_CACHE;
#if defined(BD_HAVE_IMAGE_CACHE)
  // Hades: the reads ahead of libbluray go to the file system whole (ReadImageInChunks())
  if (ReadImageInChunks(item.GetDynPath()))
    flags |= XFILE::READ_NO_BUFFER;
#endif
  m_pstream = std::make_unique<CDVDInputStreamFile>(item, flags);
  // Hades: for a player, a read of the image that fails with an I/O error is tried again, and
  // Abort() of this stream stops the tries
  if (m_player)
    m_pstream->RetryFailedReads(&m_aborted);

  if (!m_pstream->Open())
  {
    CLog::Log(LOGERROR, "Error opening image file {}", CURL::GetRedacted(item.GetPath()));
    Close();
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::GetState(std::string& xmlstate)
{
  if (!m_bd || !m_titleInfo)
  {
    return false;
  }

  BlurayState blurayState;
  blurayState.playlistId = m_titleInfo->playlist;

  if (!m_blurayStateSerializer.BlurayStateToXML(xmlstate, blurayState))
  {
    CLog::LogF(LOGWARNING, "Failed to serialize Bluray state");
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::SetState(const std::string& xmlstate)
{
  if (!m_bd)
    return false;

  BlurayState blurayState;
  if (!m_blurayStateSerializer.XMLToBlurayState(blurayState, xmlstate))
  {
    CLog::LogF(LOGWARNING, "Failed to deserialize Bluray state");
    return false;
  }

  m_titleInfo = bd_get_playlist_info(m_bd, blurayState.playlistId, 0);
  if (!m_titleInfo)
  {
    CLog::LogF(LOGERROR, "Open - failed to get title info");
    return false;
  }

  if (!bd_select_playlist(m_bd, m_titleInfo->playlist))
  {
    CLog::LogF(LOGERROR, "Open - failed to select playlist {}", m_titleInfo->idx);
    return false;
  }

  return true;
}

void CDVDInputStreamBluray::SaveCurrentState(const CStreamDetails& details)
{
  std::unique_lock lock(m_statesLock);

  if (!m_titleInfo)
    return;

  // libbluray reports a menu only when it opens or closes, so a playlist that follows one with a
  // menu open, and loads its own menu graphics at once, reports nothing
  if (m_menu && !m_popupMenu && !m_menuPlaylist)
    MarkMenuPlaylist();

  // Details for this playlist
  SavePlaylistDetails(m_playedPlaylists, m_startWatchTime,
                      {.playlist = static_cast<int>(m_titleInfo->playlist),
                       .inMenu = m_isInMainMenu || m_menuPlaylist,
                       .duration = std::chrono::milliseconds(GetTotalTime()),
                       .details = details});

  // Reset watch timer for next playlist
  m_startWatchTime = std::chrono::steady_clock::now();
}

CDVDInputStream::UpdateState CDVDInputStreamBluray::UpdateItemFromSavedStates(CFileItem& item,
                                                                              double time,
                                                                              bool& closed)
{
  std::unique_lock lock(m_statesLock);

  // First add current state to the list of playlist states
  if (item.HasVideoInfoTag())
    SaveCurrentState(item.GetVideoInfoTag()->m_streamDetails);

  // Without a menu to have gone back to, nothing has played at the start (eg. stopped while opening)
  if (!m_navmode && time < 1.0)
    return UpdateState::NOT_PLAYED;

  // A playlist that is the item itself (eg. a short episode or extra) is what played, however short.
  // One picked from the disc for the item is not, as it could be a trailer picked for a movie. That
  // is saved as the movie's file, so a library movie is not either.
  const std::string path{item.GetDynPath()};
  const bool isMovie{item.HasVideoInfoTag() &&
                     item.GetVideoInfoTag()->m_type == MediaTypeMovie};
  const bool isOwnPlaylist{!isMovie && URIUtils::HasExtension(path, ".mpls") &&
                           item.GetProperty("original_listitem_url").asString(path) ==
                               path};

  return UpdateItemFromPlaylistDetails(DVDSTREAM_TYPE_BLURAY, m_playedPlaylists, item, time, closed,
                                       isOwnPlaylist ? 0min : MIN_PLAYLIST_DURATION);
}

void CDVDInputStreamBluray::UpdateStack(CFileItem& item)
{
  return UpdateStackItem(item,
                         m_titleInfo ? std::chrono::milliseconds(m_titleInfo->duration / 90) : 0ms);
}
