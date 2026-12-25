/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayer.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#endif

#include "DVDCodecs/DVDCodecUtils.h"
#include "DVDCodecs/Overlay/PgsRange.h"
#include "DVDDemuxers/DVDDemux.h"
#include "DVDDemuxers/DVDDemuxCC.h"
#include "DVDDemuxers/DVDDemuxFFmpeg.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDDemuxers/DVDDemuxVobsub.h"
#include "DVDDemuxers/DVDFactoryDemuxer.h"
#include "DVDInputStreams/BluraySecondaryStreams.h"
#include "DVDInputStreams/BlurayStillWait.h"
#include "DVDInputStreams/DVDFactoryInputStream.h"
#include "DVDInputStreams/DVDInputStream.h"
#include "FileBitRate.h"
#include "ForcedSubtitleStandIn.h"
#include "MatroskaEditionChoice.h"
#include "MultiviewChoice.h"
#include "network/NetworkFileItemClassify.h"
#if defined(HAVE_LIBBLURAY)
#include "DVDInputStreams/DVDInputStreamBluray.h"
#endif
#include "DVDInputStreams/DVDInputStreamNavigator.h"
#include "DVDInputStreams/InputStreamPVRBase.h"
#include "DVDMessage.h"
#include "DiscPip.h"
#include "EofPresentation.h"
#include "FileItem.h"
#include "LangInfo.h"
#include "ServiceBroker.h"
#include "SubtitleFileTime.h"
#include "SubtitleSpeech/SubtitleSpeechSync.h"
#include "URL.h"
#include "Util.h"
#include "VideoPlayerAudio.h"
#include "VideoPlayerRadioRDS.h"
#include "VideoPlayerVideo.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/DataCacheCore.h"
#include "cores/EdlEdit.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/Interface/InputStreamConstants.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/HttpSourceMemory.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/StereoscopicsManager.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobQueue.h"
#include "messaging/ApplicationMessenger.h"
#include "pictures/HdrPicture.h"
#include "pictures/MotionPhoto.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/HadesPatterns3D.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "threads/SingleLock.h"
#include "utils/FontUtils.h"
#include "utils/LibraryHdr.h"
#include "utils/StreamDetails.h"
#include "utils/StreamUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/Bookmark.h"
#include "video/PlayedVideoHdr.h"
#include "video/VideoInfoTag.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/VideoRenderers/UpscalerChoice.h"
#endif
#include "windowing/GraphicContext.h"
#include "windowing/Mode48Trial.h"
#include "windowing/VideoModeChange.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#if defined(TARGET_LINUX)
#include <sys/vfs.h>
#endif
#include <typeinfo>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

using namespace KODI;
using namespace KODI::UTILS;
using namespace std::chrono_literals;

//------------------------------------------------------------------------------
// selection streams
//------------------------------------------------------------------------------

#define PREDICATE_RETURN(lh, rh) \
  do { \
    if((lh) != (rh)) \
      return (lh) > (rh); \
  } while(0)

namespace
{
// longer than a demuxer takes to hand over data it already has
// CDVDDemuxClient's retry cap must stay at most half of this
constexpr auto EMPTY_PACKET_GRACE = 1ms;
// same as the idle sleep on full queues
constexpr auto EMPTY_PACKET_MAX_SLEEP = 10ms;
// sleep 1/N of the run so far, at least 1 ms, so a long read is picked up about 1/N late
constexpr int EMPTY_PACKET_SLEEP_DIVISOR = 8;

bool IsKnownLanguage(const CLanguageTag& language)
{
  return !language.IsUndetermined();
}

//! A Blu-ray opened on one of its playlists, not its menu, names the title it plays. So does a
//! playlist file opened directly, which CDVDInputStreamBluray plays as that title.
bool IsBlurayPlaylist(const std::string& path)
{
  return (URIUtils::IsBlurayPath(path) && !URIUtils::IsBlurayMenuPath(path)) ||
         URIUtils::HasExtension(path, ".mpls");
}

/*!
 * \brief Hades: one line, where a variety of a language is wanted (castellano or latino...), with
 *        the variety of the stream chosen and what decided it
 */
void LogLanguageVariety(const char* what,
                        const SelectionStream& stream,
                        int remembered,
                        KODI::UTILS::LanguageVariety wanted)
{
  using KODI::UTILS::CLanguageVariety;
  if (wanted == KODI::UTILS::LanguageVariety::UNKNOWN)
    return;
  const auto variety = CLanguageVariety::OfStream(stream.language, stream.name);
  CLog::Log(LOGINFO,
            "CVideoPlayer: {} stream {} chosen ({}, \"{}\"): {}; the variety wanted is {}{}", what,
            stream.type_index, stream.language.AsBcp47(), stream.name,
            variety == KODI::UTILS::LanguageVariety::UNKNOWN
                ? "its variety is not known"
                : fmt::format("it is in {}", CLanguageVariety::Name(variety)),
            CLanguageVariety::Name(wanted),
            remembered >= 0 && remembered == stream.type_index
                ? " (the stream chosen for this video before, which goes first)"
                : "");
}

/*!
 * \brief Hades: where the file that plays is read from, for the player information: from its
 *        address alone (utils/SourceOrigin.h), and for a path, from the file system that it is on,
 *        which may be a share that the system mounted
 */
KODI::UTILS::CONNECTION::Origin SourceOrigin(const CFileItem& item)
{
  using KODI::UTILS::CONNECTION::Origin;
  std::string path = item.GetDynPath();
  for (int depth = 0; depth < 8; ++depth)
  {
    if (URIUtils::IsStack(path))
      path = XFILE::CStackDirectory::GetFirstStackedFile(path);
    else if (URIUtils::IsSpecial(path))
      path = CSpecialProtocol::TranslatePath(path);
    else if (const CURL url(path); url.HasParentInHostname())
      path = url.GetHostName();
    else
      break;
  }
  const CURL url(path);
  Origin origin = KODI::UTILS::CONNECTION::OriginOf(url.GetProtocol(), url.GetHostName());
#if defined(TARGET_LINUX)
  if (origin == Origin::DEVICE && !path.empty() && path.front() == '/')
  {
    struct statfs fs = {};
    if (statfs(path.c_str(), &fs) != 0)
      return Origin::UNKNOWN;
    switch (static_cast<unsigned int>(fs.f_type))
    {
      case 0x6969: // NFS
      case 0xFF534D42: // CIFS
      case 0xFE534D42: // SMB 2 and above
        origin = Origin::HOME;
        break;
      case 0x65735546: // FUSE: a disk (NTFS, exFAT) or anything else (sshfs, a cloud)
        origin = Origin::UNKNOWN;
        break;
      default:
        break;
    }
  }
#endif
  return origin;
}
} // unnamed namespace

class PredicateSubtitleFilter
{
private:
  // Played audio language,
  // may differ from the language setting if the movie does not provide it the desired language
  CLanguageTag m_playedAudioLang;
  CLanguageTag m_subLang;
  bool m_isPrefOriginal;
  bool m_isPrefForced;
  bool m_isPrefHearingImp;
  bool m_isSubNone;
  bool m_hideSameAudioLang;
  int m_subStream;
  KODI::UTILS::LanguageVariety m_variety{KODI::UTILS::LanguageVariety::UNKNOWN};

public:
  /*
   * \brief The class' operator() decides if the given (subtitle) SelectionStream can match user settings, so relevant.
   *        If the subtitle is relevant "false" is returned.
   * \param[in] playedAudioLang The language actually playing, which may differ from the language
   *            setting where the movie does not carry the desired one.
   */
  explicit PredicateSubtitleFilter(const CLanguageTag& playedAudioLang, int subStream)
    : m_playedAudioLang(playedAudioLang),
      m_subStream(subStream)
  {
    auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const std::string subLangSetting =
        settings->GetString(CSettings::SETTING_LOCALE_SUBTITLELANGUAGE);

    m_isSubNone = StringUtils::EqualsNoCase(subLangSetting, LANGINFO::subLanguageNone);
    m_isPrefOriginal = StringUtils::EqualsNoCase(subLangSetting, LANGINFO::subLanguageOriginal);
    m_isPrefForced = StringUtils::EqualsNoCase(subLangSetting, LANGINFO::subLanguageForcedOnly);
    m_isPrefHearingImp = settings->GetBool(CSettings::SETTING_ACCESSIBILITY_SUBHEARING);
    // The setting keeps its value while disabled for none and forced_only
    m_hideSameAudioLang = !m_isSubNone && !m_isPrefForced &&
                          settings->GetBool(CSettings::SETTING_SUBTITLES_HIDESAMEAUDIOLANGUAGE);

    // Prefer the subtitle language setting; none, original and forced_only name no language, so
    // fall back to the audio setting, and default, original and mediadefault name none either,
    // so fall back to the language actually playing
    m_subLang = g_langInfo.GetSubtitleLanguage(false);
    if (m_subLang.IsEmpty())
      m_subLang = g_langInfo.GetAudioLanguage(false);
    if (m_subLang.IsEmpty())
      m_subLang = m_playedAudioLang;

    // Dont allow "forced" setting to be combined with "impaired" setting
    if (m_isPrefHearingImp && m_isPrefForced)
      m_isPrefForced = false;

    // Hades: the variety of that language that goes first (castellano or latino...)
    m_variety = StreamUtils::WantedVariety(m_subLang);
  };

  // \brief Hades: whether a variety of the subtitle language is wanted (WantedVariety())
  bool WantsVariety() const { return m_variety != KODI::UTILS::LanguageVariety::UNKNOWN; }
  // \brief Hades: how well a stream in the subtitle language fits the variety wanted: 2 in it,
  //        1 not known, 0 in the other one
  int VarietyRank(const SelectionStream& ss) const
  {
    return 1 + KODI::UTILS::CLanguageVariety::Affinity(
                   m_variety, KODI::UTILS::CLanguageVariety::OfStream(ss.language, ss.name));
  }
  KODI::UTILS::LanguageVariety Variety() const { return m_variety; }

  // \brief Whether a stream is in the language the settings ask for
  bool MatchesSubtitleLanguage(const CLanguageTag& language) const
  {
    return language.Matches(m_subLang);
  }

  // \brief Whether a stream is in the language of the audio being played. Both languages must be
  //        declared, a stream that states none is never assumed to match.
  bool MatchesPlayedAudioLanguage(const CLanguageTag& language) const
  {
    return IsKnownLanguage(m_playedAudioLang) && IsKnownLanguage(language) &&
           language.Matches(m_playedAudioLang);
  }

  // \brief Whether a stream is a forced one that takes the place of the subtitles hidden for being
  //        in the audio language, which is also the language the settings ask for
  bool IsForcedForHiddenAudioLanguage(const SelectionStream& ss) const
  {
    return m_hideSameAudioLang && (ss.flags & FLAG_FORCED) &&
           MatchesPlayedAudioLanguage(ss.language) && MatchesSubtitleLanguage(ss.language);
  }

  // \brief Whether subtitles in the audio language are hidden
  bool HidesSameAudioLanguage() const { return m_hideSameAudioLang; }
  // \brief Whether the subtitle language setting is "original"
  bool IsPreferredOriginal() const { return m_isPrefOriginal; }
  // \brief Whether the subtitle language setting is "forced_only"
  bool IsPreferredForced() const { return m_isPrefForced; }
  // \brief Whether subtitles for the hearing impaired are preferred
  bool IsPreferredHearingImpaired() const { return m_isPrefHearingImp; }

  bool operator()(const SelectionStream& ss) const
  {
    if (ss.type_index == m_subStream)
      return false;

    if (m_isSubNone)
      return true;

    const bool isExternal = STREAM_SOURCE_MASK(ss.source) == STREAM_SOURCE_DEMUX_SUB ||
                            STREAM_SOURCE_MASK(ss.source) == STREAM_SOURCE_TEXT;
    const bool isCC = STREAM_SOURCE_MASK(ss.source) == STREAM_SOURCE_VIDEOMUX;

    // External subtitles with unknown language always allow it
    if (isExternal && !IsKnownLanguage(ss.language))
    {
      return false;
    }

    const bool isSameSubLang = MatchesSubtitleLanguage(ss.language);

    // The user does not want to read subtitles in a language they are already listening to.
    // Forced subtitles take their place, as they usually only translate foreign language parts.
    if (IsForcedForHiddenAudioLanguage(ss))
      return false;

    if (m_hideSameAudioLang && (ss.flags & FLAG_FORCED) == 0 &&
        MatchesPlayedAudioLanguage(ss.language))
    {
      return true;
    }

    if (m_isPrefHearingImp)
    {
      const int checkFlags = FLAG_ORIGINAL | FLAG_HEARING_IMPAIRED;
      if ((ss.flags & checkFlags) == checkFlags)
        return false;

      // to consider CC streams may not have the language code
      if ((ss.flags & StreamFlags::FLAG_HEARING_IMPAIRED) &&
          (isSameSubLang || (isCC && !IsKnownLanguage(ss.language))))
      {
        return false;
      }
      // fallback to regular subtitles
      if (isSameSubLang && (ss.flags & FLAG_FORCED) == 0)
        return false;

      return true;
    }

    if (m_isPrefOriginal)
    {
      if ((ss.flags & FLAG_ORIGINAL))
        return false;
    }
    else if (m_isPrefForced)
    {
      if ((ss.flags & StreamFlags::FLAG_FORCED) && isSameSubLang)
        return false;
      else
        return true;
    }

    // can fall here only when "forced" and "impaired" are disabled,
    // it always enable subs if language is unknown for external and CC
    if ((isSameSubLang || (isCC && !IsKnownLanguage(ss.language))) &&
        (ss.flags & FLAG_FORCED) == 0 && (ss.flags & FLAG_HEARING_IMPAIRED) == 0)
    {
      return false;
    }

    return true;
  }
};

class PredicateAudioFilter
{
private:
  int currentAudioStream;
  StreamUtils::AudioPreferences preferences;

public:
  explicit PredicateAudioFilter(int audioStream, bool preferStereo)
    : currentAudioStream(audioStream),
      preferences(StreamUtils::AudioPreferences::Current())
  {
    // Follows from the audio output layout rather than a setting
    preferences.preferStereo = preferStereo;
  };
  bool operator()(const SelectionStream& lh, const SelectionStream& rh)
  {
    // A stream remembered from a previous watch outranks everything
    PREDICATE_RETURN(lh.type_index == currentAudioStream
                     , rh.type_index == currentAudioStream);

    // Everything below this is shared with the library
    return StreamUtils::CompareAudioPreference({.language = lh.language,
                                                .codec = lh.codec,
                                                .channels = lh.channels,
                                                .flags = lh.flags,
                                                .name = lh.name},
                                               {.language = rh.language,
                                                .codec = rh.codec,
                                                .channels = rh.channels,
                                                .flags = rh.flags,
                                                .name = rh.name},
                                               preferences) > 0;
  };
};

/*
 * \brief The class' operator() decides if the given (subtitle) SelectionStream lh is 'better than'
 *        the given (subtitle) SelectionStream rh.
 *        If lh is 'better than' rh the return value is true, false otherwise.
 *        The priority sequence is exactly as shown by the code sequence of the operator() method.
 *
 *        NOTE: Dont exists a "default" setting for subtitles, as there is for audio (media default),
 *              so the default flag will give a priority over another only when two streams
 *              have same properties (e.g. same language with a same flag, but a different codec, author, etc...).
 */
class PredicateSubtitlePriority
{
private:
  // Holds the resolved settings this predicate ranks by, and decides whether a stream is
  // relevant at all
  PredicateSubtitleFilter m_filter;
  int m_subStream;

public:
  explicit PredicateSubtitlePriority(const CLanguageTag& playedAudioLang, int stream)
    : m_filter(playedAudioLang, stream),
      m_subStream(stream)
  {
  }

  // \brief Check if a stream can match the user settings
  bool relevant(const SelectionStream& ss) const { return !m_filter(ss); }
  // \brief Hades: the variety of the subtitle language wanted (UNKNOWN: none)
  KODI::UTILS::LanguageVariety Variety() const { return m_filter.Variety(); }

  bool operator()(const SelectionStream& lh, const SelectionStream& rh) const
  {
    PREDICATE_RETURN(lh.type_index == m_subStream, rh.type_index == m_subStream);

    const bool isLexternal = STREAM_SOURCE_MASK(lh.source) == STREAM_SOURCE_DEMUX_SUB ||
                             STREAM_SOURCE_MASK(lh.source) == STREAM_SOURCE_TEXT;
    const bool isRexternal = STREAM_SOURCE_MASK(rh.source) == STREAM_SOURCE_DEMUX_SUB ||
                             STREAM_SOURCE_MASK(rh.source) == STREAM_SOURCE_TEXT;

    if (m_filter.HidesSameAudioLanguage())
    {
      // External subtitles stay ahead of the forced ones only when they are shown, as those in
      // the audio language are hidden as well
      PREDICATE_RETURN(isLexternal && relevant(lh), isRexternal && relevant(rh));
      PREDICATE_RETURN(m_filter.IsForcedForHiddenAudioLanguage(lh),
                       m_filter.IsForcedForHiddenAudioLanguage(rh));
    }

    // prefer external subs (note that this prevents any fallback to internal subs)
    PREDICATE_RETURN(isLexternal, isRexternal);

    const bool isLSameSubLang = m_filter.MatchesSubtitleLanguage(lh.language);
    const bool isRSameSubLang = m_filter.MatchesSubtitleLanguage(rh.language);

    // "is included" is used to not consider forced and impaired
    const bool isLincluded =
        (lh.flags & FLAG_FORCED) == 0 && (lh.flags & FLAG_HEARING_IMPAIRED) == 0;
    const bool isRincluded =
        (rh.flags & FLAG_FORCED) == 0 && (rh.flags & FLAG_HEARING_IMPAIRED) == 0;

    // Hades: among the streams in the subtitle language of one kind, the variety wanted first
    // (castellano or latino...), before the default flag of the file. Each stream's own rank, so
    // the order stays a strict weak one; nothing changes where no variety is wanted.
    const auto variety = [this](const SelectionStream& ss, bool candidate)
    { return candidate && m_filter.WantsVariety() ? m_filter.VarietyRank(ss) + 1 : 0; };

    if (m_filter.IsPreferredHearingImpaired())
    {
      if (m_filter.IsPreferredOriginal())
      {
        int checkFlags = FLAG_ORIGINAL | FLAG_HEARING_IMPAIRED | FLAG_DEFAULT;
        PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags,
                         (rh.flags & checkFlags) == checkFlags);

        checkFlags = FLAG_ORIGINAL | FLAG_HEARING_IMPAIRED;
        PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags,
                         (rh.flags & checkFlags) == checkFlags);
      }

      PREDICATE_RETURN(variety(lh, (lh.flags & FLAG_HEARING_IMPAIRED) && isLSameSubLang),
                       variety(rh, (rh.flags & FLAG_HEARING_IMPAIRED) && isRSameSubLang));

      int checkFlags = FLAG_HEARING_IMPAIRED | FLAG_DEFAULT;
      PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       (rh.flags & checkFlags) == checkFlags && isRSameSubLang);

      checkFlags = FLAG_HEARING_IMPAIRED;
      PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       (rh.flags & checkFlags) == checkFlags && isRSameSubLang);
    }

    if (m_filter.IsPreferredOriginal())
    {
      // try find original (default) in audio language
      const int checkFlags = FLAG_ORIGINAL | FLAG_DEFAULT;
      PREDICATE_RETURN(isLincluded && (lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       isRincluded && (rh.flags & checkFlags) == checkFlags && isRSameSubLang);

      // try find original in audio language
      PREDICATE_RETURN(isLincluded && (lh.flags & FLAG_ORIGINAL) && isLSameSubLang,
                       isRincluded && (rh.flags & FLAG_ORIGINAL) && isRSameSubLang);

      // try find original (default) with any language
      PREDICATE_RETURN(isLincluded && (lh.flags & checkFlags) == checkFlags,
                       isRincluded && (rh.flags & checkFlags) == checkFlags);

      // try find original with any language
      PREDICATE_RETURN(isLincluded && (lh.flags & FLAG_ORIGINAL),
                       isRincluded && (rh.flags & FLAG_ORIGINAL));
    }
    else if (m_filter.IsPreferredForced())
    {
      PREDICATE_RETURN(variety(lh, (lh.flags & FLAG_FORCED) && isLSameSubLang),
                       variety(rh, (rh.flags & FLAG_FORCED) && isRSameSubLang));

      const int checkFlags = FLAG_FORCED | FLAG_DEFAULT;
      PREDICATE_RETURN((lh.flags & checkFlags) == checkFlags && isLSameSubLang,
                       (rh.flags & checkFlags) == checkFlags && isRSameSubLang);

      PREDICATE_RETURN((lh.flags & FLAG_FORCED) && isLSameSubLang,
                       (rh.flags & FLAG_FORCED) && isRSameSubLang);

      // dont return false here, allow you to fallback on regular sub
      // its just listitem pre-selection courtesy, in any case the sub will be not enabled
    }

    // Hades: (variety, see above) regular ones
    PREDICATE_RETURN(variety(lh, isLincluded && isLSameSubLang),
                     variety(rh, isRincluded && isRSameSubLang));

    // try find regular (default)
    PREDICATE_RETURN(isLincluded && lh.flags & FLAG_DEFAULT && isLSameSubLang,
                     isRincluded && rh.flags & FLAG_DEFAULT && isRSameSubLang);
    // try find regular
    PREDICATE_RETURN(isLincluded && isLSameSubLang, isRincluded && isRSameSubLang);

    // if all previous conditions do not match, allow fallback to "unknown" language
    if (!m_filter.IsPreferredForced())
    {
      PREDICATE_RETURN(isLincluded && !IsKnownLanguage(lh.language),
                       isRincluded && !IsKnownLanguage(rh.language));
    }

    return false;
  }
};

class PredicateVideoFilter
{
private:
  int currentVideoStream;
public:
  explicit PredicateVideoFilter(int videoStream) : currentVideoStream(videoStream)
  {
  };
  bool operator()(const SelectionStream& lh, const SelectionStream& rh)
  {
    PREDICATE_RETURN(lh.type_index == currentVideoStream,
                     rh.type_index == currentVideoStream);

    PREDICATE_RETURN(lh.flags & StreamFlags::FLAG_DEFAULT,
                     rh.flags & StreamFlags::FLAG_DEFAULT);
    return false;
  }
};

void CSelectionStreams::Clear(StreamType type, StreamSource source)
{
  if (type == StreamType::NONE && source == STREAM_SOURCE_NONE)
  {
    // Only a full clear ends the lifetime of the pending choices.
    ++m_playback;
    m_Streams.clear();
    return;
  }

  // File subtitles and closed captions can follow the streams being replaced.
  // Their per-type index must still be the position that Get() counts.
  std::array<int, static_cast<size_t>(StreamType::AUDIO_ID3) + 1> removed{};
  auto out = m_Streams.begin();
  for (auto it = m_Streams.begin(); it != m_Streams.end(); ++it)
  {
    if ((type == StreamType::NONE || it->type == type) &&
        (source == STREAM_SOURCE_NONE || it->source == source))
    {
      ++removed.at(static_cast<size_t>(it->type));
      continue;
    }

    if (out != it)
    {
      it->type_index -= removed.at(static_cast<size_t>(it->type));
      *out = std::move(*it);
    }
    ++out;
  }
  m_Streams.erase(out, m_Streams.end());
  if (removed[static_cast<size_t>(StreamType::SUBTITLE)] != 0)
    ++m_subtitleRevision;
}

SelectionStream& CSelectionStreams::Get(StreamType type, int index)
{
  return const_cast<SelectionStream&>(std::as_const(*this).Get(type, index));
}

const SelectionStream& CSelectionStreams::Get(StreamType type, int index) const
{
  int count = -1;
  for (size_t i = 0; i < m_Streams.size(); ++i)
  {
    if (m_Streams[i].type != type)
      continue;
    count++;
    if (count == index)
      return m_Streams[i];
  }
  return m_invalid;
}

std::vector<SelectionStream> CSelectionStreams::Get(StreamType type)
{
  std::vector<SelectionStream> streams;
  std::ranges::copy_if(m_Streams, std::back_inserter(streams),
                       [type](const SelectionStream& stream) { return stream.type == type; });
  return streams;
}

bool CSelectionStreams::Get(StreamType type, StreamFlags flag, SelectionStream& out)
{
  for(size_t i=0;i<m_Streams.size();i++)
  {
    if(m_Streams[i].type != type)
      continue;
    if((m_Streams[i].flags & flag) != flag)
      continue;
    out = m_Streams[i];
    return true;
  }
  return false;
}

bool CSelectionStreams::Contains(StreamType type, int source, int64_t demuxerId, int id) const
{
  if (id < 0)
    return false;

  return std::any_of(m_Streams.cbegin(), m_Streams.cend(),
                     [type, source, demuxerId, id](const SelectionStream& stream)
                     {
                       return stream.type == type && stream.source == source &&
                              stream.demuxerId == demuxerId && stream.id == id;
                     });
}

int CSelectionStreams::TypeIndexOf(StreamType type, int source, int64_t demuxerId, int id) const
{
  if (id < 0)
    return -1;

  auto it = std::find_if(m_Streams.begin(), m_Streams.end(),
    [&](const SelectionStream& stream) {return stream.type == type
    && stream.source == source && stream.id == id
    && stream.demuxerId == demuxerId;});

  if (it != m_Streams.end())
    return it->type_index;
  else
    return -1;
}

int CSelectionStreams::Source(StreamSource source, const std::string& filename)
{
  int index = source - 1;
  for (size_t i=0; i<m_Streams.size(); i++)
  {
    SelectionStream &s = m_Streams[i];
    if (STREAM_SOURCE_MASK(s.source) != source)
      continue;
    // if it already exists, return same
    if (s.filename == filename)
      return s.source;
    if (index < s.source)
      index = s.source;
  }
  // return next index
  return index + 1;
}

int CSelectionStreams::SubtitlePosition(const CSelectionStreams& previous, int index) const
{
  if (index < 0)
    return -1;

  const auto& stream = previous.Get(StreamType::SUBTITLE, index);
  return TypeIndexOf(StreamType::SUBTITLE, stream.source, stream.demuxerId, stream.id);
}

bool CSelectionStreams::MarkForcedPgs(const CCurrentStream& current)
{
  // The chosen stream can be different from the one being decoded. The list
  // can also change order, so match the full identity of the decoded stream.
  for (SelectionStream& stream : m_Streams)
  {
    if (stream.type == StreamType::SUBTITLE && stream.IsCurrent(current) &&
        stream.codecId == AV_CODEC_ID_HDMV_PGS_SUBTITLE)
    {
      if (stream.hasForcedPgs)
        return false;

      stream.hasForcedPgs = true;
      return true;
    }
  }
  return false;
}

void CSelectionStreams::Update(SelectionStream& s)
{
  // Match by identity and count the position in the same pass. An update
  // never needs a second lookup by an index from the previous list.
  int index = 0;
  for (SelectionStream& stream : m_Streams)
  {
    if (stream.type != s.type)
      continue;

    if (s.id >= 0 && stream.source == s.source && stream.demuxerId == s.demuxerId &&
        stream.id == s.id)
    {
      s.type_index = index;
      stream = s;
      return;
    }
    ++index;
  }

  s.type_index = index;
  m_Streams.push_back(s);
}

void CSelectionStreams::Update(const std::shared_ptr<CDVDInputStream>& input,
                               CDVDDemux* demuxer,
                               const std::string& filename2)
{
  if(input && input->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    std::shared_ptr<CDVDInputStreamNavigator> nav = std::static_pointer_cast<CDVDInputStreamNavigator>(input);
    std::string filename = nav->GetFileName();
    int source = Source(STREAM_SOURCE_NAV, filename);

    std::vector<CDemuxStream*> demuxStreams;
    if (demuxer)
      demuxStreams = demuxer->GetStreams();

    int count;
    count = nav->GetAudioStreamCount();
    for(int i=0;i<count;i++)
    {
      const auto stream =
          std::find_if(demuxStreams.begin(), demuxStreams.end(), [i](const auto& strm)
                       { return strm->type == StreamType::AUDIO && strm->dvdNavId == i; });
      const CDemuxStreamAudio* aStream =
          (stream != demuxStreams.end()) ? static_cast<CDemuxStreamAudio*>(*stream) : nullptr;

      SelectionStream s;
      s.source   = source;
      s.type = StreamType::AUDIO;
      s.id       = i;
      s.flags    = StreamFlags::FLAG_NONE;
      s.filename = filename;

      AudioStreamInfo info = nav->GetAudioStreamInfo(i);
      s.name     = info.name;
      s.codec    = info.codecName;
      // additional/more reliable info from ffmpeg than IFO nav data
      if (aStream)
      {
        s.codecDesc = aStream->GetStreamType();
        s.channels = aStream->iChannels;
        s.bitrate = aStream->iBitRate;
      }
      else
      {
        s.codecDesc = info.codecDesc;
        s.channels = info.channels;
      }
      s.language = info.language;
      s.flags = info.flags;
      Update(s);
    }

    count = nav->GetSubTitleStreamCount();
    for(int i=0;i<count;i++)
    {
      SelectionStream s;
      s.source   = source;
      s.type = StreamType::SUBTITLE;
      s.id       = i;
      s.filename = filename;
      s.channels = 0;

      SubtitleStreamInfo info = nav->GetSubtitleStreamInfo(i);
      s.name     = info.name;
      s.codec = info.codecName;
      s.codecDesc = info.codecDesc;
      s.flags = info.flags;
      s.language = info.language;
      Update(s);
    }

    VideoStreamInfo info = nav->GetVideoStreamInfo();
    for (int i = 1; i <= info.angles; i++)
    {
      SelectionStream s;
      s.source = source;
      s.type = StreamType::VIDEO;
      s.id = i;
      s.flags = StreamFlags::FLAG_NONE;
      s.filename = filename;
      s.channels = 0;
      s.aspect_ratio = info.videoAspectRatio;
      s.width = info.width;
      s.height = info.height;
      s.codec = info.codecName;
      s.name = StringUtils::Format(
          "{} {}", CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(38032), i);
      Update(s);
    }
  }
  else if(demuxer)
  {
    std::string filename = demuxer->GetFileName();
    int source;
    if(input) /* hack to know this is sub decoder */
      source = Source(STREAM_SOURCE_DEMUX, filename);
    else if (!filename2.empty())
      source = Source(STREAM_SOURCE_DEMUX_SUB, filename);
    else
      source = Source(STREAM_SOURCE_VIDEOMUX, filename);

    for (auto stream : demuxer->GetStreams())
    {
      /* skip streams with no type */
      if (stream->type == StreamType::NONE)
        continue;
      /* make sure stream is marked with right source */
      stream->source = source;

      SelectionStream s;
      s.source   = source;
      s.type     = stream->type;
      s.id       = stream->uniqueId;
      s.demuxerId = stream->demuxerId;
      s.language = stream->language;
      s.flags    = stream->flags;
      s.filename = demuxer->GetFileName();
      s.filename2 = filename2;
      s.name = stream->GetStreamName();
      s.codec    = demuxer->GetStreamCodecName(stream->demuxerId, stream->uniqueId);
      s.codecId = stream->codec;
      s.profile = stream->profile;
      s.channels = 0; // Default to 0. Overwrite if STREAM_AUDIO below.
      if (stream->type == StreamType::VIDEO)
      {
        CDemuxStreamVideo* vstream = static_cast<CDemuxStreamVideo*>(stream);
        s.width = vstream->iWidth;
        s.height = vstream->iHeight;
        s.aspect_ratio = vstream->fAspect;
        s.stereo_mode = vstream->stereo_mode;
        s.bitrate = vstream->iBitRate;
        s.hdrType = vstream->hdr_type;
        s.dovi = vstream->dovi;
        s.fpsRate = static_cast<uint32_t>(vstream->iFpsRate);
        s.fpsScale = static_cast<uint32_t>(vstream->iFpsScale);
      }
      if (stream->type == StreamType::AUDIO)
      {
        s.codecDesc = static_cast<CDemuxStreamAudio*>(stream)->GetStreamType();
        s.channels = static_cast<CDemuxStreamAudio*>(stream)->iChannels;
        s.bitrate = static_cast<CDemuxStreamAudio*>(stream)->iBitRate;
      }
      if (stream->type == StreamType::SUBTITLE)
      {
        s.codecDesc = static_cast<CDemuxStreamSubtitle*>(stream)->GetStreamType();
      }
      Update(s);
    }
  }
  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
}

void CSelectionStreams::Update(const std::shared_ptr<CDVDInputStream>& input, CDVDDemux* demuxer)
{
  Update(input, demuxer, "");
}

int CSelectionStreams::CountTypeOfSource(StreamType type, StreamSource source) const
{
  return std::count_if(m_Streams.begin(), m_Streams.end(),
    [&](const SelectionStream& stream) {return (stream.type == type) && (stream.source == source);});
}

bool CSelectionStreams::Matches(StreamType type,
                                StreamSource source,
                                const std::vector<CDemuxStream*>& streams) const
{
  // Stream ids are unique, so equal counts and each stream found mean the same streams
  const auto contains = [&](const CDemuxStream* stream)
  { return Contains(type, source, stream->demuxerId, stream->uniqueId); };
  return std::cmp_equal(streams.size(), CountTypeOfSource(type, source)) &&
         std::ranges::all_of(streams, contains);
}

int CSelectionStreams::CountType(StreamType type) const
{
  return std::count_if(m_Streams.begin(), m_Streams.end(),
                       [&](const SelectionStream& stream) { return stream.type == type; });
}

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

void CVideoPlayer::CreatePlayers()
{
  if (m_players_created)
    return;

  m_VideoPlayerVideo =
      std::make_unique<CVideoPlayerVideo>(&m_clock, &m_overlayContainer, m_messenger,
                                          m_renderManager, *m_processInfo, m_messageQueueTimeSize);
  m_VideoPlayerAudio = std::make_unique<CVideoPlayerAudio>(&m_clock, m_messenger, *m_processInfo,
                                                           m_messageQueueTimeSize);
  m_VideoPlayerSubtitle =
      std::make_unique<CVideoPlayerSubtitle>(&m_overlayContainer, *m_processInfo);
  m_VideoPlayerTeletext = std::make_unique<CDVDTeletextData>(*m_processInfo);
  m_VideoPlayerRadioRDS = std::make_unique<CDVDRadioRDSData>(*m_processInfo);
  m_VideoPlayerAudioID3 = std::make_unique<CVideoPlayerAudioID3>(*m_processInfo);
  m_players_created = true;
}

void CVideoPlayer::DestroyPlayers()
{
  if (!m_players_created)
    return;

  EndDiscPip(); // (Hades)
  m_VideoPlayerVideo.reset();
  m_VideoPlayerAudio.reset();
  m_VideoPlayerSubtitle.reset();
  m_VideoPlayerTeletext.reset();
  m_VideoPlayerRadioRDS.reset();
  m_VideoPlayerAudioID3.reset();

  m_players_created = false;
}

CVideoPlayer::CVideoPlayer(IPlayerCallback& callback)
  : IPlayer(callback),
    CThread("VideoPlayer"),
    m_CurrentAudio(StreamType::AUDIO, VideoPlayer_AUDIO),
    m_CurrentVideo(StreamType::VIDEO, VideoPlayer_VIDEO),
    m_CurrentSubtitle(StreamType::SUBTITLE, VideoPlayer_SUBTITLE),
    m_CurrentTeletext(StreamType::TELETEXT, VideoPlayer_TELETEXT),
    m_CurrentRadioRDS(StreamType::RADIO_RDS, VideoPlayer_RDS),
    m_CurrentAudioID3(StreamType::AUDIO_ID3, VideoPlayer_ID3),
    m_messenger("player"),
    m_outboundEvents(std::make_unique<CJobQueue>(false, 1, CJob::PRIORITY_NORMAL)),
    m_pInputStream(nullptr),
    m_pDemuxer(nullptr),
    m_pSubtitleDemuxer(nullptr),
    m_pCCDemuxer(nullptr),
    m_renderManager(m_clock, this)
{
  m_speechSync = std::make_unique<KODI::SUBTITLES::SPEECH::CSubtitleSpeechSync>();
  m_players_created = false;

  m_dvd.Clear();
  m_State.Clear();

  m_bAbortRequest = false;
  m_offset_pts = 0.0;
  m_timeline.Reset(); // (Hades)
  m_timelineSeeded = false; // (Hades)
  m_timelineFoundApart = true; // (Hades)
  OffsetReadAnew(); // (Hades)
  m_playSpeed = DVD_PLAYSPEED_NORMAL;
  m_streamPlayerSpeed = DVD_PLAYSPEED_NORMAL;
  m_caching = CACHESTATE_DONE;
  m_HasVideo = false;
  m_HasAudio = false;

  const int tenthsSeconds = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_QUEUETIMESIZE);

  m_messageQueueTimeSize = static_cast<double>(tenthsSeconds) / 10.0;

  m_SkipCommercials = true;

  m_processInfo.reset(CProcessInfo::CreateInstance());
  // if we have a gui, register the cache
  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());
  m_processInfo->SetSpeed(1.0);
  m_processInfo->SetTempo(1.0);
  m_processInfo->SetFrameAdvance(false);

  CreatePlayers();

  m_displayLost = false;
  m_error = false;
  m_bCloseRequest = false;
  if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
    system->Register(this);
}

CVideoPlayer::~CVideoPlayer()
{
  if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
    system->Unregister(this);

  CloseFile();
  DestroyPlayers();

  while (m_outboundEvents->IsProcessing())
  {
    CThread::Sleep(10ms);
  }
}

namespace
{
// Hades: the folder of the test patterns (settings/DisplaySettings.cpp, ShowHadesPatterns())
constexpr const char* HADES_PATTERNS_FOLDER = "/usr/share/hades/patterns/";

bool IsHadesPatterns(const CFileItem& item)
{
  return StringUtils::StartsWith(item.GetDynPath(), HADES_PATTERNS_FOLDER);
}

// Hades: a file whose pictures stay as long as its times say (the test patterns, the still of a photo of HDR)
bool IsHadesStills(const CFileItem& item)
{
  return IsHadesPatterns(item) || KODI::PICTURES::HDRPICTURE::IsStill(item.GetDynPath());
}

// Hades: the demuxer of an external subtitle file that was opened again (a reset at a discontinuity
// of a disc opens a .sup again) gives its streams back without their source. They are the same
// streams of the same file: they take that file's source again, each in its place of the list, so the
// stream shown goes on (its packets are told apart by their source) and the streams of the other
// files stay. Listed without the file's name, as before, they were taken for closed captions of the
// video, the streams of every other file were dropped from the list, and every packet of the file
// shown was thrown away from the join on.
void RestoreSubtitleFileStreams(CSelectionStreams& streams, CDVDDemux& demuxer)
{
  std::vector<SelectionStream> listed;
  for (const SelectionStream& s : streams.m_Streams)
  {
    if (STREAM_SOURCE_MASK(s.source) == STREAM_SOURCE_DEMUX_SUB &&
        s.demuxerId == demuxer.GetDemuxerId())
      listed.push_back(s);
  }
  const std::string fileName2 = listed.empty() || listed.front().filename2.empty()
                                    ? demuxer.GetFileName()
                                    : listed.front().filename2;
  streams.Update(nullptr, &demuxer, fileName2);
  // what the list said of them stays (the name, the language and the flags that AddSubtitleFile()
  // took from the file's name)
  for (SelectionStream& s : streams.m_Streams)
  {
    for (const SelectionStream& before : listed)
    {
      if (s.type == before.type && s.source == before.source && s.demuxerId == before.demuxerId &&
          s.id == before.id)
        s = before;
    }
  }
}
} // unnamed namespace

bool CVideoPlayer::OpenFile(const CFileItem& file, const CPlayerOptions &options)
{
  CLog::Log(LOGINFO, "VideoPlayer::OpenFile: {}", CURL::GetRedacted(file.GetPath()));

  // Hades: whether the thread takes the request, decided in one step with its own decision to take
  // no more as it ends (TakeOpensNoMore()). A request put while the thread ended was lost before:
  // the thread ended with the file before it, and that file's end played on.
  std::unique_lock openLock(m_openSection);
  if (IsRunning() && m_takingOpens)
  {
    CDVDMsgOpenFile::FileParams params;
    params.m_item = file;
    params.m_options = options;
    params.m_item.SetMimeTypeForInternetFile();
    m_messenger.Put(std::make_shared<CDVDMsgOpenFile>(params), 1);
    // Hades: the thread may be held by the file it has (opening it, or a read that waits for its
    // drive or its source): that file's reads end, so the new one does not wait for them
    SupersedeHeldFile();

    return true;
  }
  if (IsRunning())
  {
    // Hades: the thread ends, and takes no more requests: once it has ended, another one plays
    // this file. What it still waits for (the last pictures, the buffers of the streams) is not
    // waited for: another file is to be played. It is let in the GUI while it ends.
    openLock.unlock();
    CLog::Log(LOGINFO, "VideoPlayer: the playback before this one ends: this one opens after it");
    m_bAbortRequest = true;
    if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
    {
      CSingleExit exitlock(system->GetGfxContext());
      StopThread();
    }
    else
      StopThread();
    openLock.lock();
  }
  m_takingOpens = true;

  // Hades: other threads read the item (PlaylistTypeHint())
  std::unique_lock itemLock(m_itemSection);
  m_item = file;
  m_hadesPatterns = IsHadesPatterns(m_item);
  m_hadesCard = 0;
  m_hadesStills = IsHadesStills(m_item);
  m_hadesStillsDrained = false;
  m_playerOptions = options;
  itemLock.unlock();
  m_supersede = false;
  m_preparing = false;
  m_packetReadSince = 0;
  m_displayLeave = DisplayLeave::NO; // (Hades)

  m_processInfo->SetPlayTimes(0,0,0,0);
  m_bAbortRequest = false;
  m_error = false;
  m_bCloseRequest = false;
  m_renderManager.PreInit();

  // Hades: what the start says, taken before the thread starts: the thread writes m_item
  // (SetMimeTypeForInternetFile(), Process())
  const CFileItem started{m_item};

  Create();
  m_messenger.Init();

  m_callback.OnPlayBackStartedOf(options.openId, started);

  return true;
}

bool CVideoPlayer::CloseFile(bool reopen)
{
  CLog::Log(LOGINFO, "CVideoPlayer::CloseFile()");

  // set the abort request so that other threads can finish up
  m_bAbortRequest = true;
  m_bCloseRequest = true;
  m_discMenuOnly = false;
  // OpenStream() bails out on it, StopThread() sets it again
  m_bStop = true;

  // tell demuxer to abort
  if(m_pDemuxer)
    m_pDemuxer->Abort();

  if(m_pSubtitleDemuxer)
    m_pSubtitleDemuxer->Abort();

  if(m_pInputStream)
    m_pInputStream->Abort();

  m_renderManager.UnInit();

  CLog::Log(LOGINFO, "VideoPlayer: waiting for threads to exit");

  // wait for the main thread to finish up
  // since this main thread cleans up all other resources and threads
  // we are done after the StopThread call
  if (auto system = CServiceBroker::GetWinSystem(); system != nullptr)
  {
    CSingleExit exitlock(system->GetGfxContext());
    StopThread();
  }
  else
  {
    StopThread();
  }

  m_Edl.Clear();
  if (CServiceBroker::GetDataCacheCore().ResetForPlayer(this))
    m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());

  m_HasVideo = false;
  m_HasAudio = false;

  CLog::Log(LOGINFO, "VideoPlayer: finished waiting");
  return true;
}

bool CVideoPlayer::IsPlaying() const
{
  return !m_bStop;
}

bool CVideoPlayer::OpenFilePending()
{
  return m_messenger.GetPacketCount(CDVDMsg::PLAYER_OPENFILE) > 0;
}

void CVideoPlayer::SupersedeHeldFile()
{
  // Hades: from the thread that asks for another file (OpenFile()), right after it queued it. The
  // thread of the player takes the request between reads; while it opens a file, or while a read
  // of a packet waits (for its drive: the read retries of a local file; for its source: a stall),
  // it could take seconds, or minutes, and a request queued while an open failed was lost with the
  // thread (issue #21). When the request is still queued (the thread has not taken it, so what it
  // does now is for another file) and the thread is held so, that file's reads and its open end
  // (its input's Abort(), the cancel check of its demuxer), and the loop takes the request.
  // Between reads, the request is taken as before.
  std::unique_lock lock(m_inputAbortSection);
  if (!OpenFilePending())
    return;
  const int64_t since = m_packetReadSince;
  const bool preparing = m_preparing;
  const bool reading =
      since != 0 &&
      std::chrono::steady_clock::now().time_since_epoch().count() - since >=
          std::chrono::duration_cast<std::chrono::steady_clock::duration>(HELD_READ).count();
  if (!preparing && !reading)
    return;
  m_supersede = true;
  if (m_inputForAbort)
    m_inputForAbort->Abort();
  CLog::Log(LOGINFO,
            "VideoPlayer: another file is asked for while this one {}: its reads end, and the "
            "other one opens",
            preparing ? "opens" : "waits in a read");
}

void CVideoPlayer::SetInputForAbort(CDVDInputStream* input)
{
  // Hades: the input that SupersedeHeldFile() may abort from another thread; set on this thread
  // once the input exists, cleared before it goes. An input made after a supersede is aborted at
  // once: it is for a file that another one replaces.
  std::unique_lock lock(m_inputAbortSection);
  m_inputForAbort = input;
  if (input && m_supersede)
    input->Abort();
}

void CVideoPlayer::PrepareFailed()
{
  // Hades: a file that could not be opened while another one is asked for (its open was ended for
  // that one, or failed by itself): the loop opens the other one, and this one reports no error.
  // Before, the thread ended with the error and the request queued meanwhile was lost (issue #21).
  if (OpenFilePending())
  {
    CLog::Log(LOGINFO, "VideoPlayer: {} was not opened; the file asked for since is opened",
              CURL::GetRedacted(m_item.GetPath()));
    return;
  }
  m_bAbortRequest = true;
  m_error = true;
}

void CVideoPlayer::OnStartup()
{
  m_syncStartPtsWait.reset();
  m_CurrentVideo.Clear();
  m_CurrentAudio.Clear();
  m_CurrentSubtitle.Clear();
  m_CurrentTeletext.Clear();
  m_CurrentRadioRDS.Clear();
  m_CurrentAudioID3.Clear();

  UTILS::FONT::ClearTemporaryFonts();
}

bool CVideoPlayer::OpenInputStream()
{
  SetInputForAbort(nullptr);
  EndDiscPip(); // (Hades: that of the disc before, which may read its files, and what it told)
  if (m_pInputStream.use_count() > 1)
    throw std::runtime_error("m_pInputStream reference count is greater than 1");
  m_pInputStream.reset();

  // Flushes keep disc menu overlays, and the closed input stream can no longer remove them
  m_overlayContainer.Clear();
  // Hades: and what the closed one held for its BD-J application, or showed with no picture
  m_bdjStamps.clear();
  m_renderManager.SetDiscMenuWithoutPicture(nullptr);
  // Hades: and what was measured of its source (SourceRate.h)
  m_buffering = BufferingState{};
  m_sourceRead.origin = KODI::UTILS::CONNECTION::Origin::UNKNOWN;

  CLog::Log(LOGINFO, "Creating InputStream");

  m_pInputStream = CDVDFactoryInputStream::CreateInputStream(this, m_item, true);
  if (m_pInputStream == nullptr)
  {
    CLog::Log(LOGERROR, "CVideoPlayer::OpenInputStream - unable to create input stream for [{}]",
              CURL::GetRedacted(m_item.GetPath()));
    return false;
  }
  SetInputForAbort(m_pInputStream.get());

  // Hades: stopped meanwhile. With a server that does not answer, each step of the open is a wait,
  // and the interface waits for this thread
  if (m_bAbortRequest)
    return false;

  if (!m_pInputStream->Open())
  {
    CLog::Log(LOGERROR, "CVideoPlayer::OpenInputStream - error opening [{}]",
              CURL::GetRedacted(m_item.GetPath()));
    return false;
  }
  m_sourceRead.origin = SourceOrigin(m_item); // (Hades)

  // find any available external subtitles for non dvd files
  if (!m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) &&
      !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
  {
    // find any available external subtitles
    std::vector<std::string> filenames;

    if (!URIUtils::IsUPnP(m_item.GetPath()) &&
        !m_item.GetProperty("no-ext-subs-scan").asBoolean(false))
      CUtil::ScanForExternalSubtitles(m_item.GetSubtitleAnchorPath(), filenames,
                                      m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag()
                                                               : nullptr);

    // load any subtitles from file item
    std::string key("subtitle:1");
    for (unsigned s = 1; m_item.HasProperty(key); key = StringUtils::Format("subtitle:{}", ++s))
      filenames.push_back(m_item.GetProperty(key).asString());

    for (unsigned int i=0;i<filenames.size();i++)
    {
      // if vobsub subtitle:
      if (URIUtils::HasExtension(filenames[i], ".idx"))
      {
        std::string strSubFile;
        if (CUtil::FindVobSubPair( filenames, filenames[i], strSubFile))
          AddSubtitleFile(filenames[i], strSubFile);
      }
      else
      {
        if (!CUtil::IsVobSub(filenames, filenames[i] ))
        {
          AddSubtitleFile(filenames[i]);
        }
      }
    } // end loop over all subtitle files
  }

  // A Blu-ray 3D title says how deep its subtitles sit, once per GOP, in the dependent
  // view. The input stream owns what the demuxer reads out of it.
  {
    std::unique_lock lock(m_offsetMetadataSection);
    m_offsetMetadata.reset();
#if defined(HAVE_LIBBLURAY)
    if (const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream))
      m_offsetMetadata = bluray->GetOffsetMetadata();
#endif
    m_sequenceRead.Reset(-1); // (Hades)
  }
  m_subtitleOffsetSequence = -1;
  m_subtitleOffsetCarried = -1;
  m_subtitleOffsetLogStream = -1;

  m_clock.Reset();
  m_dvd.Clear();

  return true;
}

std::optional<std::chrono::milliseconds> CVideoPlayer::EditionSavedPosition(
    const std::string& state, std::chrono::milliseconds saved)
{
  // Hades: Kodi restores a saved position with the cuts of this session; a position saved with
  // another edition of the file (or with none) is placed in the file with the cuts it was saved
  // with. A position saved while no edition played carries no state, as Kodi saves it (a state of
  // ours names the edition, "none" only from builds before this one): for a file with editions to
  // choose from, no state is the file as it is stored. Nothing for a state of another kind, for a
  // file without editions to choose from, and for the same edition (the cuts that saved it are the
  // ones in the list).
  if (!m_editionFile)
    return std::nullopt;
  const std::optional<MKV_EDITIONS::Saved> tag = MKV_EDITIONS::SavedOfState(state);
  const std::optional<MKV_EDITIONS::Saved> now = MKV_EDITIONS::SavedOfState(m_editionStateTag);
  if (!tag || !now || MKV_EDITIONS::SameSaved(*tag, *now))
    return std::nullopt;
  const auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  if (!ffmpeg)
    return std::nullopt;
  // the edits of the edit decision list files, there when it was saved: their cuts, and the other
  // edits, which refused an edition's cut that fell in them (MKV_EDITIONS::EditAccepted()). The
  // list less the cuts of this edition that it took (a cut of a file identical to one of the
  // edition is the file's: MKV_EDITIONS::EditsOfFiles())
  std::vector<MKV_EDITIONS::ListEdit> list;
  for (const EDL::Edit& edit : m_Edl.GetRawEditList())
    list.push_back({edit.start.count(), edit.end.count(), edit.action == EDL::Action::CUT});
  std::vector<MKV_EDITIONS::Cut> inList;
  for (const EDL::Edit& edit : m_editionCutsInList)
    inList.push_back({edit.start.count(), edit.end.count()});
  std::vector<MKV_EDITIONS::Cut> otherCuts;
  std::vector<MKV_EDITIONS::Cut> otherEdits;
  MKV_EDITIONS::EditsOfFiles(list, inList, otherCuts, otherEdits);
  const auto fileTime =
      MKV_EDITIONS::FileTimeOfSaved(ffmpeg->GetMatroskaEditions(), *tag, otherCuts, saved.count(),
                                    m_pDemuxer->GetStreamLength(), otherEdits);
  if (!fileTime)
  {
    CLog::Log(LOGINFO,
              "MKV editions: a position saved with {} cannot be placed in this file: from the start",
              state);
    return 0ms;
  }
  CLog::Log(LOGINFO, "MKV editions: a position saved with {} at {} is at {} of the file", state,
            MKV_EDITIONS::FormatMs(saved.count()), MKV_EDITIONS::FormatMs(*fileTime));
  return std::chrono::milliseconds(*fileTime);
}

bool CVideoPlayer::OpenDemuxStream()
{
  CloseDemuxer();
  // Hades: (CSubtitleTrackMemory) a new demuxer reads from its start
  m_subtitleTracks.Reset();

  CLog::Log(LOGINFO, "Creating Demuxer");
  m_bdjStillWait = false;

  int attempts = 10;
  while (!m_bStop && attempts-- > 0)
  {
    // Hades: its open and its reads end when another file is asked for while they hold the thread
    // (SupersedeHeldFile())
    m_pDemuxer.reset(CDVDFactoryDemuxer::CreateDemuxer(m_pInputStream, false,
                                                       [this] { return m_supersede.load(); }));
    if(!m_pDemuxer && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
    {
      continue;
    }
    else if (!m_pDemuxer)
    {
      const CDVDInputStream::ENextStream next = m_pInputStream->NextStream();
      if (next == CDVDInputStream::NEXTSTREAM_NONE)
        break;
      // Hades (point 32): a BD-J title held at a still has nothing to demux until the disc plays
      // again: the main loop waits for it (BlurayStillWait.h), the probes are not spent
      if (next == CDVDInputStream::NEXTSTREAM_RETRY && DiscStillWait())
      {
        CLog::Log(LOGINFO, "VideoPlayer: the BD-J title of the disc holds a still with nothing to "
                           "play: the demuxer is opened when the disc plays again");
        m_bdjStillWait = true;
        return false;
      }
      CLog::Log(LOGDEBUG, "{} - New stream available from input, retry open", __FUNCTION__);
      continue;
    }
    break;
  }

  if (!m_pDemuxer)
  {
    CLog::Log(LOGERROR, "{} - Error creating demuxer", __FUNCTION__);
    return false;
  }

  // A matroska remux of a 3D disc carries the same plane offsets in its dependent view.
  // The Blu-ray input stream's store wins when there is one; otherwise the demuxer's is
  // the one to read
  if (!IsBlurayInput())
  {
    std::unique_lock lock(m_offsetMetadataSection);
    if (const auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get()))
      m_offsetMetadata = ffmpeg->GetOffsetMetadata();
  }

  // Hades: the edition of a Matroska file chosen before playback, checked against this demuxer;
  // an ordered one plays as the file with the parts it leaves out cut (added to the edit list below)
  m_editionCuts.clear();
  m_editionCutsInList.clear();
  m_editionStateTag.clear();
  m_editionFile = false;
  m_seekStateTag.reset();
  if (auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
      ffmpeg && !ffmpeg->GetMatroskaEditions().editions.empty())
  {
    const CVariant index = m_item.GetProperty(MKV_EDITIONS::PROPERTY_INDEX);
    const CVariant uid = m_item.GetProperty(MKV_EDITIONS::PROPERTY_UID);
    const MKV_EDITIONS::File& editions = ffmpeg->GetMatroskaEditions();
    const MKV_EDITIONS::Choice choice = MKV_EDITIONS::Chosen(
        editions, index.isNull() ? -1 : index.asInteger(),
        uid.isNull() ? 0 : std::strtoull(uid.asString().c_str(), nullptr, 10),
        m_pDemuxer->GetStreamLength());
    if (choice.play)
    {
      for (const MKV_EDITIONS::Cut& cut : choice.plan.cuts)
        m_editionCuts.push_back({std::chrono::milliseconds(cut.startMs),
                                 std::chrono::milliseconds(cut.endMs), EDL::Action::CUT});
      CLog::Log(LOGINFO, "MKV editions: playing edition {} \"{}\": {}, {} cut(s)", choice.index,
                editions.editions[choice.index].name, MKV_EDITIONS::FormatMs(choice.plan.durationMs),
                m_editionCuts.size());
      for (const MKV_EDITIONS::Cut& cut : choice.plan.cuts)
        CLog::Log(LOGINFO, "MKV editions: cut {} - {}", MKV_EDITIONS::FormatMs(cut.startMs),
                  MKV_EDITIONS::FormatMs(cut.endMs));
      // the chapter list of the edition (Kodi maps its times with the cuts, as with any cut)
      ffmpeg->UseEditionChapters(choice.index);
      CLog::Log(LOGINFO, "MKV editions: the chapter list is that of the edition: {} chapter(s)",
                ffmpeg->GetChapterCount());
    }
    else if (!index.isNull())
      CLog::Log(LOGINFO, "MKV editions: {}: the file plays as it is stored", choice.why);

    // where there is a choice, a position is saved with the edition that plays; one saved while no
    // edition plays carries nothing, as Kodi saves it (so with the setting off nothing changes)
    m_editionFile =
        choice.play || MKV_EDITIONS::Offered(editions, m_pDemuxer->GetStreamLength()).size() >= 2;
    if (choice.play)
      m_editionStateTag = MKV_EDITIONS::StateTag({true, editions.editions[choice.index].uid});
  }

  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NAV);
  m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
  m_pDemuxer->GetPrograms(m_programs);
  UpdateContent();
  m_demuxerSpeed = DVD_PLAYSPEED_NORMAL;
  m_processInfo->SetStateRealtime(false);

  int64_t len = m_pInputStream->GetLength();
  int64_t tim = m_pDemuxer->GetStreamLength();
  if (len > 0 && tim > 0)
    m_pInputStream->SetReadRate(static_cast<uint32_t>(len * 1000 / tim));
  // Hades: ... and the average bitrate of the whole file, for the player information, where both are
  // known (FileBitRate()); set with each demuxer, also to "not known"
  CServiceBroker::GetDataCacheCore().SetFileBitRate(
      KODI::VIDEOPLAYER::FileBitRate(len, tim, m_pInputStream->IsRealtime()));

  m_offset_pts = 0;
  m_timeline.Reset(); // (Hades)
  OffsetReadAnew(); // (Hades)
  m_timelineSeeded = false; // (Hades)
  m_timelineFoundApart = true; // (Hades)
  SeedTimeline();

  SaveInputStreamState();

  return true;
}

void CVideoPlayer::SaveInputStreamState()
{
  if (m_updateStreamDetails)
  {
    CFileItem item;
    UpdateFileItemStreamDetails(item, UpdateStreamDetails::ALWAYS_UPDATE);
    if (item.HasVideoInfoTag())
      m_pInputStream->SaveCurrentState(item.GetVideoInfoTag()->m_streamDetails);
  }
  else
    m_pInputStream->SaveCurrentState({});
}

void CVideoPlayer::CloseDemuxer()
{
  // the demuxer owns the remux offset store; the Blu-ray one outlives the demuxer
  if (!IsBlurayInput())
  {
    std::unique_lock lock(m_offsetMetadataSection);
    m_offsetMetadata.reset();
    m_sequenceRead.Reset(-1); // (Hades)
    m_subtitleOffsetSequence = -1;
    m_subtitleOffsetCarried = -1;
    m_subtitleOffsetLogStream = -1;
  }

  m_pDemuxer.reset();
  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);

  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
}

void CVideoPlayer::UpdateHasVideoAudio()
{
  // a playlist item transition (e.g. music video to audio-only track) reuses this
  // running player instance without a CloseFile(), so a stale true from the previous
  // item must be cleared here if no stream was opened for the current item
  if (m_CurrentVideo.id < 0)
    m_HasVideo = false;
  if (m_CurrentAudio.id < 0)
    m_HasAudio = false;
}

void CVideoPlayer::RetryAudioOutput()
{
  if (!m_audioOutputFailed || !m_audioRetryArmed || !m_audioRetryTimer.IsTimePast())
    return;

  if (CServiceBroker::GetActiveAE()->HasNoSink())
  {
    m_audioRetryTimer.Set(500ms);
    return;
  }

  m_audioRetryArmed = false;
  const int index = m_SelectionStreams.TypeIndexOf(StreamType::AUDIO, m_audioFailedSource,
                                                   m_audioFailedDemuxerId, m_audioFailedId);
  if (index < 0)
    return;

  // the stream is chosen as the user would do it, which puts sound and picture in step
  CLog::Log(LOGINFO, "CVideoPlayer - the audio engine has a sink again: choosing audio stream {} "
                     "again (attempt {} of {})",
            index, m_audioRetries + 1, MAX_AUDIO_RETRIES);
  m_audioRetries++;
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetAudioStream>(index, true));
}

void CVideoPlayer::OpenDefaultStreams(bool reset)
{
  // if input stream dictate, we will open later
  // unless we are loading a bluray playlist directly in which case set now
  const bool noBlurayMenu{m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
                          m_State.menuType == MenuType::NONE};
  if (!noBlurayMenu && (m_dvd.iSelectedAudioStream >= 0 || m_dvd.iSelectedSPUStream >= 0))
    return;

  bool valid;

  // Hades: of a Blu-ray, the picture-in-picture streams come after the others, unless the user chose
  // one for this file (BluraySecondaryStreams.h)
  const auto secondaryLast = [this](std::vector<SelectionStream> streams, int chosenIndex)
  {
    if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) && m_pDemuxer)
      KODI::BLURAYSTREAMS::SecondaryLast(
          streams,
          [this](const SelectionStream& s)
          {
            const CDemuxStream* stream = STREAM_SOURCE_MASK(s.source) == STREAM_SOURCE_DEMUX
                                             ? m_pDemuxer->GetStream(s.demuxerId, s.id)
                                             : nullptr;
            return stream ? stream->dvdNavId : 0;
          },
          [chosenIndex](const SelectionStream& s) { return s.type_index == chosenIndex; });
    return streams;
  };

  // open video stream
  valid   = false;

  int videoStream = m_processInfo->GetVideoSettings().m_VideoStream;
#ifdef HAVE_DVBRIDGE
  // Hades: a file that carries the picture twice, as Dolby Vision and as HDR10+: the stream that the
  // settings and the display choose (CDVDDemuxFFmpeg::ChooseHdrStream()), where the user chose none
  if (videoStream < 0 && m_pDemuxer && m_pDemuxer->GetPreferredVideoStream() >= 0)
  {
    for (const auto& stream : m_SelectionStreams.Get(StreamType::VIDEO))
    {
      if (stream.id == m_pDemuxer->GetPreferredVideoStream() &&
          STREAM_SOURCE_MASK(stream.source) == STREAM_SOURCE_DEMUX &&
          stream.demuxerId == m_pDemuxer->GetDemuxerId())
      {
        videoStream = stream.type_index;
        break;
      }
    }
  }
#endif
  PredicateVideoFilter vf(videoStream);
  for (const auto& stream :
       secondaryLast(m_SelectionStreams.Get(StreamType::VIDEO, vf), videoStream))
  {
    if (OpenStream(m_CurrentVideo, stream.demuxerId, stream.id, stream.source, reset))
    {
      valid = true;
      break;
    }
  }
  if (!valid)
  {
    CloseStream(m_CurrentVideo, true);
    m_processInfo->ResetVideoCodecInfo();
  }

  // open audio stream
  valid = false;
  if (!m_playerOptions.videoOnly && !m_audioOutputFailed)
  {
    PredicateAudioFilter af(m_processInfo->GetVideoSettings().m_AudioStream, m_playerOptions.preferStereo);
    for (const auto& stream : secondaryLast(m_SelectionStreams.Get(StreamType::AUDIO, af),
                                            m_processInfo->GetVideoSettings().m_AudioStream))
    {
      if(OpenStream(m_CurrentAudio, stream.demuxerId, stream.id, stream.source, reset))
      {
        valid = true;
        // Hades: the variety of the stream chosen, where one is wanted (castellano or latino)
        LogLanguageVariety("audio", stream, m_processInfo->GetVideoSettings().m_AudioStream,
                           StreamUtils::AudioPreferences::Current().variety);
        break;
      }
    }
  }

  if(!valid)
  {
    CloseStream(m_CurrentAudio, true);
    m_processInfo->ResetAudioCodecInfo();
  }

  UpdateHasVideoAudio();

  // enable or disable subtitles
  bool visible = m_processInfo->GetVideoSettings().m_SubtitleOn;
  const bool isDefaultVideosettings =
      m_processInfo->GetVideoSettings().m_isDefaultVideoSettings.value_or(true);

  // open subtitle stream
  // Hades: chosen anew, no stream stands in for another (ReadForcedInAudioLanguage())
  m_subtitleStandInFor = {};
  SelectionStream as = m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream());
  PredicateSubtitlePriority psp(as.language, m_processInfo->GetVideoSettings().m_SubtitleStream);
  valid = false;
  // We need to close CC subtitles to avoid conflicts with external sub stream
  if (m_CurrentSubtitle.source == STREAM_SOURCE_VIDEOMUX)
    CloseStream(m_CurrentSubtitle, false);

  for (const auto& stream : m_SelectionStreams.Get(StreamType::SUBTITLE, psp))
  {
    if (OpenStream(m_CurrentSubtitle, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      // Hades: (as for the audio) the variety of the subtitles chosen
      LogLanguageVariety("subtitle", stream, m_processInfo->GetVideoSettings().m_SubtitleStream,
                         psp.Variety());
      // default settings: let the predicates control sub visibility
      // video specific settings: respect the user's choice
      if (isDefaultVideosettings)
      {
        if (!psp.relevant(stream))
          visible = false;

        // Hades: hidden, the picture stream in the language of the audio is read in place of this
        // one, for the forced objects of its pictures (ForcedSubtitleStandIn.h); where there is
        // none, Kodi's rule below
        const bool forcedRead{!visible && ReadForcedInAudioLanguage(stream)};

        // Image type subtitles (e.g. VOBSUB) can support "forced" flag on overlays (images)
        // so you need to keep the stream open to parse "forced" flag on each image
        // since we leave the stream open by default, it is necessary to close it
        // if the language does not match the preferences.
        if (!forcedRead && !visible && StreamUtils::IsCodecSupportForcedOverlay(stream.codecId) &&
            !stream.language.Matches(as.language))
        {
          KeepHiddenChoice(stream);
          valid = false;
        }
      }
      break;
    }
  }

  if (!valid)
  {
    CloseStream(m_CurrentSubtitle, false);
    m_processInfo->ResetSubtitleCodecInfo();
  }

  // only set subtitle visibility if state not stored by dvd navigator, because navigator will restore it (if visible)
  if (!std::dynamic_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream) ||
      m_playerOptions.state.empty())
  {
    // SetEnableStream only if not visible, when visible OpenStream already implied that stream is enabled
    if (valid && !visible)
      SetEnableStream(m_CurrentSubtitle, false);

    SetSubtitleVisibleInternal(visible);
  }

  // open teletext stream
  valid   = false;
  for (const auto& stream : m_SelectionStreams.Get(StreamType::TELETEXT))
  {
    if (OpenStream(m_CurrentTeletext, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      break;
    }
  }
  if(!valid)
    CloseStream(m_CurrentTeletext, false);

  // open RDS stream
  valid   = false;
  for (const auto& stream : m_SelectionStreams.Get(StreamType::RADIO_RDS))
  {
    if (OpenStream(m_CurrentRadioRDS, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      break;
    }
  }
  if(!valid)
    CloseStream(m_CurrentRadioRDS, false);

  // open ID3 stream
  valid = false;
  for (const auto& stream : m_SelectionStreams.Get(StreamType::AUDIO_ID3))
  {
    if (OpenStream(m_CurrentAudioID3, stream.demuxerId, stream.id, stream.source))
    {
      valid = true;
      break;
    }
  }
  if (!valid)
    CloseStream(m_CurrentAudioID3, false);

  // disable demux streams
  if (NETWORK::IsRemote(m_item) && m_pDemuxer)
  {
    for (auto &stream : m_SelectionStreams.m_Streams)
    {
      if (STREAM_SOURCE_MASK(stream.source) == STREAM_SOURCE_DEMUX)
      {
        if (stream.id != m_CurrentVideo.id && stream.id != m_CurrentAudio.id &&
            stream.id != m_CurrentSubtitle.id && stream.id != m_CurrentTeletext.id &&
            stream.id != m_CurrentRadioRDS.id && stream.id != m_CurrentAudioID3.id)
        {
          m_pDemuxer->EnableStream(stream.demuxerId, stream.id, false);
        }
      }
    }
  }

  if (noBlurayMenu)
  {
    // Hades: the streams opened here are the ones the player plays (TellDiscDefaultStreams())
    TellDiscDefaultStreams();
    SynchronizeDemuxer();
  }
}

void CVideoPlayer::ReadSubtitleFileWhileFull(const std::function<bool()>& queuesFull)
{
  // as long as the queues stay full and no message waits (a seek, a stop, another stream)
  while (m_pSubtitleDemuxer && !m_bAbortRequest && m_VideoPlayerSubtitle->AcceptsData() &&
         m_messenger.IsEmpty() && queuesFull())
  {
    DemuxPacket* packet = m_pSubtitleDemuxer->Read();
    if (!packet)
      return;

    UpdateCorrection(packet, m_offset_pts);
    CDemuxStream* stream = nullptr;
    if (packet->iStreamId >= 0)
    {
      stream = m_pSubtitleDemuxer->GetStream(packet->demuxerId, packet->iStreamId);
      if (!stream)
        CLog::Log(LOGERROR, "{} - Error demux packet doesn't belong to a valid stream",
                  __FUNCTION__);
    }
    if (!stream)
    {
      CDVDDemuxUtils::FreeDemuxPacket(packet);
      return;
    }
    if (stream->source == STREAM_SOURCE_NONE)
    {
      RestoreSubtitleFileStreams(m_SelectionStreams, *m_pSubtitleDemuxer);
      UpdateContent();
    }
    ProcessPacket(stream, packet);
  }
}

bool CVideoPlayer::ReadPacket(DemuxPacket*& packet, CDemuxStream*& stream)
{

  // check if we should read from subtitle demuxer
  if (m_pSubtitleDemuxer && m_VideoPlayerSubtitle->AcceptsData())
  {
    packet = m_pSubtitleDemuxer->Read();

    if(packet)
    {
      UpdateCorrection(packet, m_offset_pts);
      if(packet->iStreamId < 0)
        return true;

      stream = m_pSubtitleDemuxer->GetStream(packet->demuxerId, packet->iStreamId);
      if (!stream)
      {
        CLog::Log(LOGERROR, "{} - Error demux packet doesn't belong to a valid stream",
                  __FUNCTION__);
        return false;
      }
      if (stream->source == STREAM_SOURCE_NONE)
      {
        RestoreSubtitleFileStreams(m_SelectionStreams, *m_pSubtitleDemuxer);
        UpdateContent();
      }
      return true;
    }
  }

  // read a data frame from stream.
  if (m_pDemuxer)
  {
    // Hades: a read that waits for its source (a network stream that stopped sending) keeps this
    // thread inside it: meanwhile the input calls OnInputWait(), which does what this loop would
    // have done while the players run dry (CFileCache, IOControl::READ_WAIT)
    if (m_pInputStream)
      m_pInputStream->SetReadWait(&m_inputWaitFn);
    // (and since when the read lasts: SupersedeHeldFile())
    m_packetReadSince = std::chrono::steady_clock::now().time_since_epoch().count();
    packet = m_pDemuxer->Read();
    m_packetReadSince = 0;
    if (m_pInputStream)
      m_pInputStream->SetReadWait(nullptr);
    InputWaitEnded();
  }

  if (packet)
  {
    // a play item wait ends once the main demuxer reads again
    m_syncWait.reset();

    // stream changed, update and open defaults
    if (packet->iStreamId == DMX_SPECIALID_STREAMCHANGE)
    {
      m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
      m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
      m_pDemuxer->GetPrograms(m_programs);
      UpdateContent();
      OpenDefaultStreams(false);

      // OpenDefaultStreams() returns early while DVD/BD navigation controls stream
      // selection, so reevaluate here as well (we may have switched from/to a radio
      // channel)
      UpdateHasVideoAudio();

      return true;
    }

    UpdateCorrection(packet, m_offset_pts);

    if(packet->iStreamId < 0)
      return true;

    if(m_pDemuxer)
    {
      stream = m_pDemuxer->GetStream(packet->demuxerId, packet->iStreamId);
      if (!stream)
      {
        CLog::Log(LOGERROR, "{} - Error demux packet doesn't belong to a valid stream",
                  __FUNCTION__);
        return false;
      }
      if(stream->source == STREAM_SOURCE_NONE)
      {
        m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
        m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
        UpdateContent();
      }
    }
    return true;
  }
  return false;
}

bool CVideoPlayer::IsValidStream(const CCurrentStream& stream)
{
  if(stream.id<0)
    return true; // we consider non selected as valid

  int source = STREAM_SOURCE_MASK(stream.source);
  if(source == STREAM_SOURCE_TEXT)
    return true;
  if (source == STREAM_SOURCE_DEMUX_SUB)
  {
    CDemuxStream* st = m_pSubtitleDemuxer->GetStream(stream.demuxerId, stream.id);
    if(st == NULL || st->disabled)
      return false;
    if(st->type != stream.type)
      return false;
    return true;
  }
  if (source == STREAM_SOURCE_DEMUX)
  {
    CDemuxStream* st = m_pDemuxer->GetStream(stream.demuxerId, stream.id);
    if(st == NULL || st->disabled)
      return false;
    if(st->type != stream.type)
      return false;

    if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
    {
      if (stream.type == StreamType::AUDIO && st->dvdNavId != m_dvd.iSelectedAudioStream)
        return false;
      if (stream.type == StreamType::SUBTITLE && st->dvdNavId != m_dvd.iSelectedSPUStream)
        return false;
    }

    return true;
  }
  if (source == STREAM_SOURCE_VIDEOMUX)
  {
    CDemuxStream* st = m_pCCDemuxer->GetStream(stream.id);
    if (st == NULL || st->disabled)
      return false;
    if (st->type != stream.type)
      return false;
    return true;
  }

  return false;
}

bool CVideoPlayer::IsBetterStream(const CCurrentStream& current, CDemuxStream* stream)
{
  // Do not reopen non-video streams if we're in video-only mode
  if (m_playerOptions.videoOnly && current.type != StreamType::VIDEO)
    return false;

  // nor an audio stream after the audio output failed (see m_audioOutputFailed)
  if (m_audioOutputFailed && current.type == StreamType::AUDIO)
    return false;

  if(stream->disabled)
    return false;

  if (m_pInputStream && (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) ||
                         m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY)))
  {
    int source_type;

    source_type = STREAM_SOURCE_MASK(current.source);
    if (source_type != STREAM_SOURCE_DEMUX &&
        source_type != STREAM_SOURCE_NONE)
      return false;

    source_type = STREAM_SOURCE_MASK(stream->source);
    if(source_type != STREAM_SOURCE_DEMUX ||
       stream->type != current.type ||
       stream->uniqueId == current.id)
      return false;

    if (current.type == StreamType::AUDIO && stream->dvdNavId == m_dvd.iSelectedAudioStream)
      return true;
    if (current.type == StreamType::SUBTITLE && stream->dvdNavId == m_dvd.iSelectedSPUStream)
      return true;
    // Hades: never the picture-in-picture video of a Blu-ray, which can come first
    // (BluraySecondaryStreams.h)
    if (current.type == StreamType::VIDEO && current.id < 0 &&
        !(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
          KODI::BLURAYSTREAMS::IsSecondary(stream->dvdNavId)))
      return true;
  }
  else
  {
    if(stream->source == current.source &&
       stream->uniqueId == current.id &&
       stream->demuxerId == current.demuxerId)
      return false;

    if(stream->type != current.type)
      return false;

    if (current.type == StreamType::SUBTITLE)
      return false;

    if(current.id < 0)
      return true;
  }
  return false;
}

void CVideoPlayer::CheckBetterStream(CCurrentStream& current, CDemuxStream* stream)
{
  IDVDStreamPlayer* player = GetStreamPlayer(current.player);
  if (!IsValidStream(current) && (player == NULL || player->IsStalled()))
    CloseStream(current, true, true); // (Hades: the stream that replaces it, as at a join of a disc)

  if (IsBetterStream(current, stream))
    OpenStream(current, stream->demuxerId, stream->uniqueId, stream->source);
}

void CVideoPlayer::TellDiscStreamChoice(
    StreamType type, int64_t demuxerId, int id, int source, bool visible)
{
#if defined(HAVE_LIBBLURAY)
  // Hades: the disc's choice is what IsBetterStream() opens, packet after packet: a stream chosen
  // here without it would give way to the disc's at the next packet of that one. So the stream the
  // player plays from now on is the one kept there, and the disc is told, as a player's own menu
  // tells it: its program and the play items after this one keep it, until the disc or the user
  // chooses again (each choice reaches the player in the order it was made)
  if (!m_pInputStream || !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) || !m_pDemuxer ||
      STREAM_SOURCE_MASK(source) != STREAM_SOURCE_DEMUX)
    return;
  const CDemuxStream* stream = m_pDemuxer->GetStream(demuxerId, id);
  if (!stream || stream->type != type || stream->dvdNavId <= 0)
    return;
  const auto bluray = std::static_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
  if (type == StreamType::AUDIO)
  {
    m_dvd.iSelectedAudioStream = stream->dvdNavId;
    bluray->SelectAudioStream(stream->dvdNavId);
  }
  else if (type == StreamType::SUBTITLE)
  {
    m_dvd.iSelectedSPUStream = stream->dvdNavId;
    bluray->SelectSubtitleStream(stream->dvdNavId, visible);
  }
#endif
}

void CVideoPlayer::ReopenSubtitleFileKept()
{
  // Hades: the subtitle file that was shown when the player went on to the disc's next stream
  // (Process()). Of the disc, it is the user's choice until the user chooses again: opened, it is
  // sought to where the new stream starts, as when it is chosen, and IsBetterStream() leaves it alone
  if (!m_subtitleFileKept)
    return;
  const SSubtitleFileKept kept = *m_subtitleFileKept;
  m_subtitleFileKept.reset();
  if (m_CurrentSubtitle.id == kept.id && m_CurrentSubtitle.demuxerId == kept.demuxerId &&
      m_CurrentSubtitle.source == kept.source)
    return;
  if (OpenStream(m_CurrentSubtitle, kept.demuxerId, kept.id, kept.source))
    CLog::Log(LOGINFO,
              "CVideoPlayer::{} - the subtitle file shown goes on over the disc's next "
              "stream",
              __FUNCTION__);
  else
    CLog::Log(LOGWARNING,
              "CVideoPlayer::{} - the subtitle file shown could not be opened again "
              "for the disc's next stream",
              __FUNCTION__);
}

void CVideoPlayer::TellDiscDefaultStreams()
{
#if defined(HAVE_LIBBLURAY)
  // Hades: a playlist played directly: the streams Kodi opened for it by its own preferences (and
  // the user's choice for this file) are the ones it plays, not the ones libbluray chose by language
  // alone; a subtitle stream Kodi left closed is not opened by itself either
  if (!m_pInputStream || !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
    return;
  if (m_CurrentAudio.id >= 0)
    TellDiscStreamChoice(StreamType::AUDIO, m_CurrentAudio.demuxerId, m_CurrentAudio.id,
                         m_CurrentAudio.source, true);
  if (m_CurrentSubtitle.id >= 0)
    TellDiscStreamChoice(StreamType::SUBTITLE, m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id,
                         m_CurrentSubtitle.source, m_VideoPlayerVideo->IsSubtitleEnabled());
  else
    m_dvd.iSelectedSPUStream = -1;
#endif
}

void CVideoPlayer::Prepare()
{
  m_chapterTarget.Forget(); // (Hades: a step to a chapter is of the file before)
  m_subtitleFileKept.reset(); // (Hades: and so is a subtitle file kept for a disc's next stream)
  // Hades: while the file opens, another one asked for ends its open (SupersedeHeldFile())
  m_preparing = true;
  struct PreparingEnds
  {
    std::atomic<bool>& preparing;
    ~PreparingEnds() { preparing = false; }
  } preparingEnds{m_preparing};

  // a new file: whether its video is progressive, and its display mode, are chosen again
  m_renderManager.NewFile();
  // and its audio output is tried from scratch
  m_audioOutputFailed = false;
  m_audioOutputNotified = false;
  m_audioRetries = 0;
  m_audioRetryArmed = false;
  // Hades: a film or an episode that an add-on plays keeps its settings by what it is, not by its
  // path (FilmMemory.h): which one it is, if any
  {
    m_film = {};
    std::string why;
    m_film.identity = KODI::FILMMEMORY::IdentityOfItem(m_item, why);
    if (m_film.identity)
      CLog::Log(LOGINFO,
                "VideoPlayer: the settings of this video are kept for the {} (\"Remember the "
                "settings of films from add-ons\"), not for its path",
                m_film.identity->Describe());
    else if (!why.empty())
      CLog::Log(LOGINFO,
                "VideoPlayer: the settings of this video are kept for its path, as in Kodi: {}", why);
  }
#ifdef HAVE_DVBRIDGE
  // a new video, before its input and streams open: the display is looked at again and, when it
  // changed, native Dolby Vision output disabled by a failure is tried with it (never during a
  // video). The Dolby Vision intent of the previous file went with NewFile() above, and the
  // one of this file is not known until its video stream opens (a file that is opened while
  // another still plays reuses this player without closing its video stream; at the natural
  // end of a file the player's thread ends, and the next item of a playlist is opened as a
  // first file)
  DVBRIDGE::NewVideo();
  m_videoOnly = VideoOnlyState{};
  // Hades: and the output chosen for this file before, if any, is chosen again (the video settings
  // of the player; it is checked when its video stream opens); for a film or an episode that keeps
  // its settings by what it is, the one chosen for it from any source (FilmMemoryItem.h)
  const std::string keptBy = m_film.identity ? KODI::FILMMEMORY::OutputMemoryKey(*m_film.identity)
                             : m_item.GetPath().empty() ? m_item.GetDynPath()
                                                        : m_item.GetPath();
  const auto directory = CSpecialProtocol::ProfileDirectory();
  DVBRIDGE::FileOpened(keptBy, directory);
  // ... and the picture profile chosen for it by hand before, if any, by the same key
  // (settings/HadesProfilesKodi.h)
  const auto pictureFolder =
      m_film.identity ? std::string{}
                      : KODI::SETTINGS::PROFILES::PictureFolder(
                            m_item.GetPath(), m_item.GetDynPath(),
                            m_item.GetProperty("original_listitem_url").asString());
  KODI::SETTINGS::PROFILES::FileOpened(keptBy, directory, pictureFolder);
  // Hades: the clip of a moving photo goes out as SDR, as the photo that it plays in place of
  if (m_item.GetProperty(KODI::PICTURE::PLAY_AS_SDR).asBoolean(false))
    DVBRIDGE::PlayFileAsSdr();
  m_dvNewFile = true;
  // Hades: and whether it is animation, by its genres or by the folder of animation of the settings
  // (2.0), for the upscaler of animation (videoplayer.hadesupscaleranime, UpscalerChoice.h)
  {
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    const std::string folder =
        settings && settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERANIMEFOLDER)
            ? settings->GetString(CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERANIMEFOLDER)
            : std::string{};
    const bool byGenre = m_item.HasVideoInfoTag() &&
                         KODI::UPSCALER::IsAnimation(m_item.GetVideoInfoTag()->m_genre);
    const bool byFolder = KODI::UPSCALER::InFolder(m_item.GetPath(), folder) ||
                          KODI::UPSCALER::InFolder(m_item.GetDynPath(), folder);
    if (byFolder && !byGenre)
      CLog::Log(LOGINFO, "Upscaler: the video is in the folder of animation of the settings ({})",
                CURL::GetRedacted(folder));
    KODI::UPSCALER::PlayingAnimation().store(byGenre || byFolder);
  }
#endif
  CFFmpegLog::SetLogLevel(1);
  SetPlaySpeed(DVD_PLAYSPEED_NORMAL);
  m_processInfo->SetSpeed(1.0);
  m_processInfo->SetTempo(1.0);
  m_processInfo->SetFrameAdvance(false);
  m_State.Clear();
  m_discMenuOnly = false;
  m_menuOnlyCandidateSince = {};
  m_CurrentVideo.hint.Clear();
  m_CurrentAudio.hint.Clear();
  m_CurrentSubtitle.hint.Clear();
  m_CurrentTeletext.hint.Clear();
  m_CurrentRadioRDS.hint.Clear();
  m_CurrentAudioID3.hint.Clear();
  m_SpeedState.Reset(DVD_NOPTS_VALUE);
  m_offset_pts = 0;
  m_timeline.Reset(); // (Hades)
  m_timelineSeeded = false; // (Hades)
  m_timelineFoundApart = true; // (Hades)
  OffsetReadAnew(); // (Hades)
  m_titleShift.Forget(); // (Hades)
  m_titleShiftTold = 0.0; // (Hades)
  m_subtitleFilePlaced.reset(); // (Hades)
  m_CurrentAudio.lastdts = DVD_NOPTS_VALUE;
  m_CurrentVideo.lastdts = DVD_NOPTS_VALUE;
  m_CurrentAudio.dispTime = 0;
  m_CurrentVideo.dispTime = 0;

  // Hades: another file asked for already: the loop opens that one, and this one is not opened at
  // all (its state is clear: no position of it is saved when it is replaced)
  if (OpenFilePending())
  {
    CLog::Log(LOGINFO,
              "VideoPlayer: another file was asked for before {} opened: that one is opened",
              CURL::GetRedacted(m_item.GetPath()));
    return;
  }

  IPlayerCallback *cb = &m_callback;
  CFileItem fileItem = m_item;
  // (Hades: the settings kept for a film are taken after these, RestoreFilmSettings())
  auto settingsLoaded = std::make_shared<CEvent>(true);
  m_film.settingsLoaded = settingsLoaded;
  m_outboundEvents->Submit([=]() {
    cb->RequestVideoSettings(fileItem);
    settingsLoaded->Set();
  });

  if (!OpenInputStream())
  {
    PrepareFailed();
    return;
  }

  bool discStateRestored = false;
  if (std::shared_ptr<CDVDInputStream::IMenus> ptr =
          std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream))
  {
    CLog::Log(LOGINFO, "VideoPlayer: playing a file with menus");

    if (!m_playerOptions.state.empty() && !(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
                                            m_State.menuType == MenuType::NONE))

    {
      discStateRestored = ptr->SetState(m_playerOptions.state);
    }
    else if (std::shared_ptr<CDVDInputStreamNavigator> nav =
                 std::dynamic_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream))
    {
      nav->EnableSubtitleStream(m_processInfo->GetVideoSettings().m_SubtitleOn);
    }
  }

  // Hades: a BD-J title can open on a screen with no playlist (a disc's own resume prompt, a
  // menu over its background plane). Probing a demuxer then would keep this thread in the input
  // stream's idle loop, where no key reaches the disc and nothing is shown, until the disc
  // starts a playlist. The main loop opens the demuxer then (SamuriHL's design).
  bool deferDemux = DiscWaitState(false) != 0;
  if (deferDemux)
    CLog::Log(LOGINFO, "VideoPlayer: the disc shows a screen with no playlist, the demuxer is "
                       "opened when it starts one");
  else if (!OpenDemuxStream())
  {
    if (!m_bdjStillWait)
    {
      PrepareFailed();
      return;
    }
    // (Hades, point 32: a BD-J title held at a still: the main loop opens it, as above)
    deferDemux = true;
  }

#ifdef HAVE_DVBRIDGE
  // the video opened: after an earlier failure, it counts towards trying native output again
  DVBRIDGE::VideoOpened();
#endif

  if (m_processInfo)
    m_processInfo->SetStateStreaming(EvaluateIsStreaming());

  // give players a chance to reconsider now codecs are known
  CreatePlayers();

  if (!discStateRestored && !deferDemux)
  {
    // Hades: the settings kept for the film or episode, now that its streams are known
    RestoreFilmSettings();
    OpenDefaultStreams();
    if (m_film.identity)
      m_film.subtitleVisibleAtStart = m_VideoPlayerVideo->IsSubtitleEnabled();
  }

  // Update stack and offsets in fileItem (for Blurays/DVDs)
  m_pInputStream->UpdateStack(fileItem);

  /*
   * Check to see if the demuxer should start at something other than time 0. This will be the case
   * if there was a start time specified as part of the "Start from where last stopped" (aka
   * auto-resume) feature or if there is an EDL cut or commercial break that starts at time 0.
   */
  std::chrono::milliseconds starttime = 0ms;
  if (m_playerOptions.starttime > 0 || m_playerOptions.startpercent > 0)
  {
    if (m_playerOptions.startpercent > 0 && m_pDemuxer)
    {
      std::chrono::milliseconds playerStartTime =
          std::chrono::milliseconds(static_cast<int>((static_cast<double>(
              m_pDemuxer->GetStreamLength() * (m_playerOptions.startpercent / 100.0)))));
      starttime = m_Edl.GetTimeAfterRestoringCuts(playerStartTime);
    }
    else
    {
      const std::chrono::milliseconds saved{std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::seconds(static_cast<int>(m_playerOptions.starttime)))};
      starttime = m_Edl.GetTimeAfterRestoringCuts(saved);
      // Hades: a resume point saved with another edition of the file (or with none)
      if (const auto fileTime = EditionSavedPosition(m_playerOptions.state, saved))
        starttime = *fileTime;
    }
    CLog::Log(LOGDEBUG, "{} - Start position set to last stopped position: {}", __FUNCTION__,
              starttime.count());
  }
  else
  {
    const auto hasEdit = m_Edl.InEdit(starttime);
    if (hasEdit)
    {
      const auto& edit = hasEdit.value();
      // save last edit times
      m_Edl.SetLastEditTime(edit->start);
      m_Edl.SetLastEditActionType(edit->action);

      if (edit->action == EDL::Action::CUT)
      {
        starttime = edit->end;
        CLog::Log(LOGDEBUG, "{} - Start position set to end of first cut: {}", __FUNCTION__,
                  starttime.count());

        // If the cut end lands at the start of a commercial break and auto-skip
        // is enabled, advance past it now
        if (m_SkipCommercials)
        {
          const auto commEdit = m_Edl.InEdit(starttime);
          if (commEdit && commEdit.value()->action == EDL::Action::COMM_BREAK)
          {
            CLog::Log(LOGDEBUG,
                      "{} - Start position advanced past commercial break [{} - {}] to: {}",
                      __FUNCTION__, StringUtils::MillisecondsToTimeString(commEdit.value()->start),
                      StringUtils::MillisecondsToTimeString(commEdit.value()->end),
                      commEdit.value()->end.count());
            m_Edl.SetLastEditTime(commEdit.value()->end);
            m_Edl.SetLastEditActionType(EDL::Action::COMM_BREAK);
            starttime = commEdit.value()->end;
          }
        }
      }
      else if (edit->action == EDL::Action::COMM_BREAK)
      {
        if (m_SkipCommercials)
        {
          starttime = edit->end;
          CLog::Log(LOGDEBUG, "{} - Start position set to end of first commercial break: {}",
                    __FUNCTION__, starttime.count());
        }

        CVariant announcement(
            StringUtils::SecondsToTimeString(edit->end.count(), TIME_FORMAT_MM_SS));
        CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnCommercial",
                                                           announcement);
      }
    }
  }

  // Hades: nothing to seek yet; the disc decides where its playback starts
  if (starttime > 0ms && deferDemux)
  {
    CLog::Log(LOGINFO, "{} - start position {} ms not applied: the disc has no playlist yet",
              __FUNCTION__, starttime.count());
    starttime = 0ms;
  }

  if (starttime > 0ms)
  {
    double startpts = DVD_NOPTS_VALUE;
    if (m_pDemuxer)
    {
      // Hades: a start in a part of a file whose times jump, which playback has not read yet: on the
      // demuxer's time of that part, as a seek during playback (KODI::VIDEOPLAYER::TIMELINE_MAP)
      double demuxMs = static_cast<double>(starttime.count());
      double partOffset = 0.0;
      bool mapped = false;
      if (!m_pInputStream->GetIPosTime())
      {
        if (auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get()))
          ffmpeg->PrepareTimeline();
        SeedTimeline(true);
        if (m_timeline.HasJumps())
        {
          partOffset = m_timeline.At(DVD_MSEC_TO_TIME(demuxMs)).offset;
          demuxMs += DVD_TIME_TO_MSEC(partOffset);
          mapped = true;
        }
      }
      if ((mapped && SeekPartBytes(DVD_MSEC_TO_TIME(starttime.count()), demuxMs, &startpts)) ||
          m_pDemuxer->SeekTime(demuxMs, true, &startpts))
      {
        if (mapped)
          SeekIntoPart(DVD_MSEC_TO_TIME(starttime.count()), demuxMs, startpts, partOffset);
        FlushBuffers(starttime.count() / 1000 * AV_TIME_BASE, true, true);
        CLog::Log(LOGDEBUG, "{} - starting demuxer from: {}", __FUNCTION__, starttime.count());
      }
      else
        CLog::Log(LOGDEBUG, "{} - failed to start demuxing from: {}", __FUNCTION__,
                  starttime.count());
    }

    if (m_pSubtitleDemuxer)
    {
      if (m_pSubtitleDemuxer->SeekTime(starttime.count(), true, &startpts))
        CLog::Log(LOGDEBUG, "{} - starting subtitle demuxer from: {}", __FUNCTION__,
                  starttime.count());
      else
        CLog::Log(LOGDEBUG, "{} - failed to start subtitle demuxing from: {}", __FUNCTION__,
                  starttime.count());
    }

    m_clock.Discontinuity(DVD_MSEC_TO_TIME(starttime.count()));
  }

  UpdatePlayState(0);

  SetCaching(CACHESTATE_FLUSH);
}

void CVideoPlayer::Process()
{
  // Try to resolve the correct mime type. This can take some time, for example if a requested
  // item is located at a slow/not reachable remote source. So, do mime type detection in vp worker
  // thread, not directly when initializing the player to keep GUI responsible.
  // (Hades: on a copy, given to m_item at once: other threads read it, PlaylistTypeHint())
  {
    CFileItem item{m_item};
    item.SetMimeTypeForInternetFile();
    std::unique_lock itemLock(m_itemSection);
    m_item = std::move(item);
  }

  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);

  Prepare();

  // Hades: the loop plays the file, and the files asked for meanwhile (HandleMessages()); as it
  // ends, one asked for at that moment is played too (TakeOpensNoMore())
  do
    PlayLoop();
  while (!TakeOpensNoMore());
}

bool CVideoPlayer::TakeOpensNoMore()
{
  // Hades: decided in one step with OpenFile()'s decision to give the thread a request: a request
  // given to it before is played (the loop again: HandleMessages() opens it), and one asked for
  // after waits for this thread to end and is played by another one. Not after a close.
  std::unique_lock lock(m_openSection);
  if (!m_bCloseRequest && !m_bStop && OpenFilePending())
  {
    CLog::Log(LOGINFO, "VideoPlayer: another file was asked for as this one ended: it is opened");
    m_bAbortRequest = false;
    m_error = false;
    return false;
  }
  m_takingOpens = false;
  return true;
}

void CVideoPlayer::PlayLoop()
{
  std::optional<std::chrono::steady_clock::time_point> emptySince;

  while (!m_bAbortRequest)
  {
    // check display lost
    if (m_displayLost)
    {
      emptySince.reset();
      CThread::Sleep(50ms);
      continue;
    }

    // check if in an edit (cut or commercial break) that should be automatically skipped
    CheckAutoSceneSkip();

    // handle messages send to this thread, like seek or demuxer reset requests
    HandleMessages();

    if (m_bAbortRequest)
      break;

    // should we open a new input stream?
    if (!m_pInputStream)
    {
      if (OpenInputStream() == false)
      {
        m_bAbortRequest = true;
        break;
      }
    }

    // should we open a new demuxer?
    if (!m_pDemuxer)
    {
      // Hades: a BD-J screen with no playlist: keep handling input and showing the disc's
      // graphics until it starts one (see Prepare())
      if (const int waitState = DiscWaitState(true))
      {
        UpdatePlayState(200);
        CheckMenuOnlyStart(waitState == 1);
        // no picture: the latest composition of the disc is drawn by itself
        m_renderManager.SetDiscMenuWithoutPicture(m_discMenuOnly
                                                      ? m_overlayContainer.GetLatestDiscMenu()
                                                      : nullptr);
        CThread::Sleep(20ms);
        continue;
      }
      m_menuOnlyCandidateSince = {};

      // Hades (point 32): a BD-J title held at a still with nothing to play: wait until the disc
      // plays again (NextStream() says OPEN), the still's deadline applied, no demuxer probed
      bool playsAgain = false;
      if (m_bdjStillWait)
      {
        using namespace KODI::VIDEOPLAYER::BLURAY_STILL;
        const WaitStep step = StillWaitStep(m_pInputStream->NextStream());
        if (step == WaitStep::WAIT)
        {
          if (m_playSpeed != DVD_PLAYSPEED_PAUSE)
            SkipStillAtDeadline();
          UpdatePlayState(200);
          CThread::Sleep(100ms);
          continue;
        }
        m_bdjStillWait = false;
        if (step == WaitStep::END)
          break;
        playsAgain = true;
        CLog::Log(LOGINFO, "VideoPlayer: the disc plays again after the still: the demuxer is "
                           "opened");
      }

      if (!playsAgain && m_pInputStream->NextStream() == CDVDInputStream::NEXTSTREAM_NONE)
        break;

      if (m_pInputStream->IsEOF())
        break;

      if (OpenDemuxStream() == false)
      {
        // (Hades, point 32: a still again with nothing to play: waited for, as above)
        if (m_bdjStillWait)
          continue;
        m_bAbortRequest = true;
        break;
      }

      if (m_processInfo)
        m_processInfo->SetStateStreaming(EvaluateIsStreaming());

      // on channel switch we don't want to close stream players at this
      // time. we'll get the stream change event later
      if (!m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER) ||
          !m_SelectionStreams.m_Streams.empty())
        OpenDefaultStreams();

      // Hades: the subtitle file shown before the disc's next stream, before a packet of the disc's
      // own subtitle can take its place
      ReopenSubtitleFileKept();

      UpdatePlayState(0);
    }

    RetryAudioOutput();

    // handle eventual seeks due to playspeed
    HandlePlaySpeed();

    // Hades: what the BD-J application waits for, released as the picture gets there
    ReleaseBdjPresented(false);

    // Hades: a BD-J screen shown with no picture that goes on without video (an audio-only
    // playlist): its graphics are still drawn by themselves
    if (m_discMenuOnly && m_CurrentVideo.id < 0)
      m_renderManager.SetDiscMenuWithoutPicture(m_overlayContainer.GetLatestDiscMenu());

    // update player state
    UpdatePlayState(200);

    // make sure we run subtitle process here
    m_VideoPlayerSubtitle->Process(m_clock.GetClock() + m_State.time_offset - m_VideoPlayerVideo->GetSubtitleDelay(), m_State.time_offset,
                                   m_titleShift.At(m_clock.GetClock())); // (Hades)
    // Hades: and the lines of a subtitle file of pictures
    UpdateSubtitleFileTime();
    // Hades: the lines a search after the latest seek found
    DeliverFoundSubtitles();

    // tell demuxer if we want to fill buffers
    if (m_demuxerSpeed != DVD_PLAYSPEED_PAUSE)
    {
      int audioLevel = 90;
      int videoLevel = 90;
      bool fillBuffer = false;
      if (m_CurrentAudio.id >= 0)
        audioLevel = m_VideoPlayerAudio->GetLevel();
      if (m_CurrentVideo.id >= 0)
        videoLevel = m_processInfo->GetLevelVQ();
      if (videoLevel < 85 && audioLevel < 85)
      {
        fillBuffer = true;
      }
      if (m_pDemuxer)
        m_pDemuxer->FillBuffer(fillBuffer);
    }

    // If the queues are full, no need to read more, unless the full queue belongs
    // to a stream that replays: its replayed packets are dropped and never reach it
    const auto queuesFull = [this]
    {
      return (!m_VideoPlayerAudio->AcceptsData() && m_CurrentAudio.id >= 0 &&
              !m_CurrentAudio.replaying) ||
             (!m_VideoPlayerVideo->AcceptsData() && m_CurrentVideo.id >= 0 &&
              !m_CurrentVideo.replaying);
    };
    if (queuesFull())
    {
      if (m_playSpeed == DVD_PLAYSPEED_PAUSE &&
          m_demuxerSpeed != DVD_PLAYSPEED_PAUSE)
      {
        if (m_pDemuxer)
          m_pDemuxer->SetSpeed(DVD_PLAYSPEED_PAUSE);
        m_demuxerSpeed = DVD_PLAYSPEED_PAUSE;
      }
      emptySince.reset();
      // Hades: ... except a subtitle file, which is read only here (ReadPacket()) and otherwise
      // only when the queues have room: with them full most of the time, dense PGS and VobSub fell
      // seconds behind what was shown
      ReadSubtitleFileWhileFull(queuesFull);
      CThread::Sleep(10ms);
      continue;
    }

    // adjust demuxer speed; some rtsp servers wants to know for i.e. ff
    // delay pause until queue is full
    if (m_playSpeed != DVD_PLAYSPEED_PAUSE &&
        m_demuxerSpeed != m_playSpeed)
    {
      if (m_pDemuxer)
        m_pDemuxer->SetSpeed(m_playSpeed);
      m_demuxerSpeed = m_playSpeed;
    }

    DemuxPacket* pPacket = NULL;
    CDemuxStream *pStream = NULL;
    const auto readStart = std::chrono::steady_clock::now();
    ReadPacket(pPacket, pStream);
    if (pPacket && !pStream)
    {
      const auto now = std::chrono::steady_clock::now();
      // nothing yet; special packets, dropped input and reads that blocked are progress
      const bool waiting = pPacket->iStreamId == -1 && !pPacket->m_inputDropped &&
                           now - readStart <= EMPTY_PACKET_GRACE;

      /* probably a empty packet, just free it and move on */
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);

      if (!waiting)
      {
        emptySince.reset();
        continue;
      }

      // back off in proportion to how long the demuxer has had nothing
      if (!emptySince)
        emptySince = now;
      else if (now - *emptySince > EMPTY_PACKET_GRACE)
        CThread::Sleep(std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      (now - *emptySince) / EMPTY_PACKET_SLEEP_DIVISOR),
                                  1ms, EMPTY_PACKET_MAX_SLEEP));

      continue;
    }

    emptySince.reset();

    if (!pPacket)
    {
      // when paused, demuxer could be be returning empty
      // Hades: as it does at the end of the input (the last queue's worth of a file), where the
      // retry spun a core for as long as the pause lasted: wait for the next message (a resume, a
      // seek, another file to play) or a stop, at most as long as a pause with full queues waits
      // (above), and then go round as before
      if (m_playSpeed == DVD_PLAYSPEED_PAUSE)
      {
        AbortableWait(m_messenger.PrepareMessageWait(), 10ms);
        continue;
      }

      // Hades: the end of the file of the test patterns: its last pictures (the last dozen or so
      // patterns, after a seek near the end) are in the decoder and the renderer, waiting for their
      // time an hour apart, and the queues are empty. Ending here would show them at once and stop:
      // the player waits for the time of the end, as it plays (a seek, a stop or another file is
      // handled meanwhile), and then ends as any file does. The same for the still of a photo of HDR:
      // its two pictures are read at once, and it stays as long as its time says.
      if (m_hadesStills)
      {
        // (once after each seek, as at the end of any file: the decoder gives the pictures that it
        // keeps back, its frame threads' among them; ending is what waits)
        if (!m_hadesStillsDrained && m_CurrentVideo.inited)
        {
          m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::VIDEO_DRAIN));
          m_hadesStillsDrained = true;
        }
        double now = 0;
        double end = 0;
        {
          std::unique_lock lock(m_StateSection);
          now = m_State.time;
          end = m_State.timeMax;
        }
        if (end > 0 && now + 100 < end)
        {
          AbortableWait(m_messenger.PrepareMessageWait(), 100ms);
          continue;
        }
      }

      // check for a still frame state (Hades: SkipStillAtDeadline(), which the wait of a BD-J
      // title held at a still applies too)
      if (SkipStillAtDeadline())
        continue;

      // closing the old streams drops the queue of a player that is not in sync
      if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) &&
          m_State.menuType == MenuType::NATIVE &&
          ShouldWaitForSync(std::chrono::steady_clock::now()))
      {
        CThread::Sleep(10ms);
        continue;
      }

      // if there is another stream available, reopen demuxer
      CDVDInputStream::ENextStream next = m_pInputStream->NextStream();
      if(next == CDVDInputStream::NEXTSTREAM_OPEN)
      {
        CloseDemuxer();

        SetCaching(CACHESTATE_DONE);
        CLog::Log(LOGINFO, "VideoPlayer: next stream, wait for old streams to be finished");
        CloseStream(m_CurrentAudio, true, true); // (Hades: nextFollows)
        CloseStream(m_CurrentVideo, true);

        m_syncStartPtsWait.reset();
        m_CurrentAudio.Clear();
        m_CurrentVideo.Clear();
        // Hades: a subtitle file shown over a Blu-ray is the disc's, not this stream's: it is shown
        // again once the next stream has opened (ReopenSubtitleFileKept()). Cleared alone, the disc's
        // own subtitle took its place there (IsBetterStream() gives way to it while none is
        // current), and after a join of play items that is not seamless no subtitle showed at all
        m_subtitleFileKept.reset();
        if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) && m_CurrentSubtitle.id >= 0 &&
            STREAM_SOURCE_MASK(m_CurrentSubtitle.source) == STREAM_SOURCE_DEMUX_SUB)
          m_subtitleFileKept = SSubtitleFileKept{m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id,
                                                 m_CurrentSubtitle.source};
        m_CurrentSubtitle.Clear();
        // (the subtitle file of the stream cleared is read no more)
        m_pSubtitleDemuxer.reset();
        continue;
      }

      // input stream asked us to just retry
      if(next == CDVDInputStream::NEXTSTREAM_RETRY)
      {
        CThread::Sleep(100ms);
        continue;
      }

      if (m_CurrentVideo.inited)
      {
        m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::VIDEO_DRAIN));
      }

      m_CurrentAudio.inited = false;
      m_CurrentVideo.inited = false;
      m_CurrentSubtitle.inited = false;
      m_CurrentTeletext.inited = false;
      m_CurrentRadioRDS.inited = false;
      m_CurrentAudioID3.inited = false;

      // if we are caching, start playing it again
      SetCaching(CACHESTATE_DONE);

      // while players are still playing, keep going to allow seekbacks
      if (m_VideoPlayerAudio->HasData() ||
          m_VideoPlayerVideo->HasData())
      {
        CThread::Sleep(100ms);
        continue;
      }

      // Hades: another file is asked for (the reads of this one ended for it, or it ended
      // meanwhile): the loop opens that one; before, the thread ended here and the request was
      // lost (issue #21)
      if (OpenFilePending())
        continue;

      // Hades: the input did not end, its source was given up on before the end of the file (no
      // data for minutes, or a server that refuses the file): playback ends with an error, which
      // keeps the position, and not as if the whole video had been played
      if (m_pInputStream->SourceFailed())
      {
        m_error = true;
        CLog::Log(LOGERROR,
                  "VideoPlayer: the source of the video was given up on before its end, at {} ms: "
                  "playback ends with an error and the position is kept",
                  static_cast<int64_t>(GetTime()));
        CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error,
                                              CGUIUtils::GetHadesString(59888, 51616),
                                              CGUIUtils::GetHadesString(59953, 51618), 15000);
        break;
      }

      if (!m_pInputStream->IsEOF())
        CLog::Log(LOGINFO, "{} - eof reading from demuxer", __FUNCTION__);

      break;
    }

    // Drop the packets the demuxer replays after a subtitle stream change
    if (IsReplayedPacket(pStream, pPacket))
    {
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      continue;
    }

    // see if we can find something better to play
    CheckBetterStream(m_CurrentAudio,    pStream);
    CheckBetterStream(m_CurrentVideo,    pStream);
    CheckBetterStream(m_CurrentSubtitle, pStream);
    CheckBetterStream(m_CurrentTeletext, pStream);
    CheckBetterStream(m_CurrentRadioRDS, pStream);
    CheckBetterStream(m_CurrentAudioID3, pStream);

    // demux video stream
    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_SUBTITLES_PARSECAPTIONS) && CheckIsCurrent(m_CurrentVideo, pStream, pPacket))
    {
      if (m_pCCDemuxer)
      {
        bool first = true;
        while (!m_bAbortRequest)
        {
          DemuxPacket *pkt = m_pCCDemuxer->Read(first ? pPacket : NULL);
          if (!pkt)
            break;

          first = false;
          // The number alone misses the 708 stream replacing the 608 one in a single read
          if (!m_SelectionStreams.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX,
                                          m_pCCDemuxer->GetStreams()))
          {
            m_SelectionStreams.Clear(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX);
            m_SelectionStreams.Update(NULL, m_pCCDemuxer.get(), "");
            UpdateContent();
            OpenDefaultStreams(false);
          }
          CDemuxStream *pSubStream = m_pCCDemuxer->GetStream(pkt->iStreamId);
          if (pSubStream && m_CurrentSubtitle.id == pkt->iStreamId && m_CurrentSubtitle.source == STREAM_SOURCE_VIDEOMUX)
            ProcessSubData(pSubStream, pkt);
          else
            CDVDDemuxUtils::FreeDemuxPacket(pkt);
        }
      }
    }

    if (IsInMenuInternal())
    {
      if (std::shared_ptr<CDVDInputStream::IMenus> menu = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream))
      {
        double correction = menu->GetTimeStampCorrection();
        if (pPacket->dts != DVD_NOPTS_VALUE && pPacket->dts > correction)
          pPacket->dts -= correction;
        if (pPacket->pts != DVD_NOPTS_VALUE && pPacket->pts > correction)
          pPacket->pts -= correction;
      }
      if (m_dvd.syncClock)
      {
        m_clock.Discontinuity(pPacket->dts);
        m_dvd.syncClock = false;
      }
    }

    // Hades: the packets of every subtitle stream, for a switch to another (CSubtitleTrackMemory)
    KeepSubtitlePacket(pStream, pPacket);

    // process the packet
    ProcessPacket(pStream, pPacket);
  }
}

bool CVideoPlayer::SubtitleTracksKept() const
{
  return m_pDemuxer && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_FILE) &&
         !m_pInputStream->IsRealtime() && m_offset_pts == 0.0;
}

namespace
{
//! Hades: the kind of a subtitle codec that CSubtitleTrackMemory keeps; false for the others
bool KeptSubtitleKind(AVCodecID codec, CSubtitleTrackMemory::Kind& kind)
{
  switch (codec)
  {
    case AV_CODEC_ID_HDMV_PGS_SUBTITLE:
      kind = CSubtitleTrackMemory::Kind::PGS;
      return true;
    case AV_CODEC_ID_SUBRIP:
    case AV_CODEC_ID_TEXT:
    case AV_CODEC_ID_MOV_TEXT:
    case AV_CODEC_ID_ASS:
    case AV_CODEC_ID_SSA:
      kind = CSubtitleTrackMemory::Kind::TEXT;
      return true;
    default:
      return false;
  }
}
} // namespace

void CVideoPlayer::KeepSubtitlePacket(const CDemuxStream* stream, const DemuxPacket* packet)
{
  if (!packet || !SubtitleTracksKept())
    return;
  CSubtitleTrackMemory::Kind kind;
  if (!stream || stream->type != StreamType::SUBTITLE ||
      STREAM_SOURCE_MASK(stream->source) != STREAM_SOURCE_DEMUX ||
      !KeptSubtitleKind(stream->codec, kind))
  {
    m_subtitleTracks.NoteRead(packet->dts != DVD_NOPTS_VALUE ? packet->dts : packet->pts);
    return;
  }
  m_subtitleTracks.Remember(stream->demuxerId, packet->iStreamId, kind, packet->pts, packet->dts,
                            packet->duration, packet->pData,
                            packet->iSize > 0 ? static_cast<size_t>(packet->iSize) : 0,
                            m_clock.GetClock() - m_VideoPlayerVideo->GetSubtitleDelay());
}

bool CVideoPlayer::GiveBackSubtitles()
{
  if (!SubtitleTracksKept() || m_CurrentSubtitle.id < 0)
    return false;
#ifdef HAVE_DVBRIDGE
  // the demuxer reads again for the video alone: its packets are being told apart from new ones
  if (m_videoOnly.active)
    return false;
#endif
  CDemuxStream* stream = m_pDemuxer->GetStream(m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id);
  CSubtitleTrackMemory::Kind kind;
  if (!stream || !KeptSubtitleKind(stream->codec, kind))
    return false;

  const double now = m_clock.GetClock() - m_VideoPlayerVideo->GetSubtitleDelay();
  std::vector<CSubtitleTrackMemory::Packet> packets;
  double from = DVD_NOPTS_VALUE;
  std::string why;
  if (!m_subtitleTracks.Recall(m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id, kind, now,
                               packets, from, why))
  {
    CLog::Log(LOGINFO,
              "CVideoPlayer: subtitle stream {} at {:.3f} s: not shown from what was read ({}): "
              "it is read again from the file",
              m_CurrentSubtitle.id, now / DVD_TIME_BASE, why);
    return false;
  }

  for (const CSubtitleTrackMemory::Packet& p : packets)
  {
    DemuxPacket* pkt = CDVDDemuxUtils::AllocateDemuxPacket(static_cast<int>(p.data.size()));
    if (!pkt)
      break;
    std::memcpy(pkt->pData, p.data.data(), p.data.size());
    pkt->iSize = static_cast<int>(p.data.size());
    pkt->pts = p.pts;
    pkt->dts = p.dts;
    pkt->duration = p.duration;
    pkt->iStreamId = m_CurrentSubtitle.id;
    pkt->demuxerId = m_CurrentSubtitle.demuxerId;
    ProcessSubData(stream, pkt);
  }
  CLog::Log(LOGINFO,
            "CVideoPlayer: subtitle stream {} ({}) at {:.3f} s shown from what was read: {} "
            "packet(s) from {:.3f} s on, the file not read again ({} KiB kept for {} stream(s))",
            m_CurrentSubtitle.id, kind == CSubtitleTrackMemory::Kind::PGS ? "PGS" : "text",
            now / DVD_TIME_BASE, packets.size(), from / DVD_TIME_BASE,
            m_subtitleTracks.Bytes() / 1024, m_subtitleTracks.Streams());
  return true;
}

bool CVideoPlayer::CheckIsCurrent(const CCurrentStream& current,
                                  CDemuxStream* stream,
                                  DemuxPacket* pkg)
{
  if(current.id == pkg->iStreamId &&
     current.demuxerId == stream->demuxerId &&
     current.source == stream->source &&
     current.type == stream->type)
    return true;
  else
    return false;
}

bool CVideoPlayer::IsReplayedPacket(CDemuxStream* stream, DemuxPacket* packet)
{
  for (CCurrentStream* current : {&m_CurrentAudio, &m_CurrentVideo})
  {
    if (!current->replaying || !CheckIsCurrent(*current, stream, packet))
      continue;

    // A packet without timestamps can't be told from a new one, the stream keeps replaying
    const double dts{packet->dts != DVD_NOPTS_VALUE ? packet->dts : packet->pts};
    if (dts == DVD_NOPTS_VALUE)
      return false;

    // current->dts is the last dts the stream got, up to it the packets are replayed and
    // the first one past it ends the replay
    if (current->dts != DVD_NOPTS_VALUE && dts <= current->dts)
      return true;

    current->replaying = false;
    return false;
  }

  return false;
}

void CVideoPlayer::ProcessPacket(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  // process packet if it belongs to selected stream.
  // for dvd's don't allow automatic opening of streams*/

  if (CheckIsCurrent(m_CurrentAudio, pStream, pPacket))
    ProcessAudioData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentVideo, pStream, pPacket))
    ProcessVideoData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentSubtitle, pStream, pPacket))
    ProcessSubData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentTeletext, pStream, pPacket))
    ProcessTeletextData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentRadioRDS, pStream, pPacket))
    ProcessRadioRDSData(pStream, pPacket);
  else if (CheckIsCurrent(m_CurrentAudioID3, pStream, pPacket))
    ProcessAudioID3Data(pStream, pPacket);
  else if (!GiveDiscPip(*pStream, pPacket)) // (Hades)
  {
    CDVDDemuxUtils::FreeDemuxPacket(pPacket); // free it since we won't do anything with it
  }
}

bool CVideoPlayer::GiveDiscPip(const CDemuxStream& stream, DemuxPacket* packet)
{
  UpdateDiscPip();
  if (!m_discPip || !m_discPip->Takes(stream.dvdNavId) ||
      STREAM_SOURCE_MASK(stream.source) != STREAM_SOURCE_DEMUX || m_CurrentVideo.id < 0)
    return false;

  // (read before the packet of the film that tells of a jump of the clock: it is of neither side)
  const double dts{packet->dts != DVD_NOPTS_VALUE ? packet->dts : packet->pts};
  if (dts != DVD_NOPTS_VALUE && m_CurrentVideo.dts != DVD_NOPTS_VALUE &&
      std::abs(dts - m_CurrentVideo.dts) > 5.0 * DVD_TIME_BASE)
    return false;

  m_discPip->Add(stream, packet, TitleShiftOf(*packet), m_CurrentVideo.hint.width,
                 m_CurrentVideo.hint.height);
  return true;
}

namespace
{
//! Hades: what the commentary of a disc needs of it. The disc outlives them:
//! CVideoPlayer::EndDiscPip() comes before it goes
KODI::DISCPIP::Disc DiscPipDisc(const CDVDInputStream* input)
{
#if defined(HAVE_LIBBLURAY)
  if (const auto* disc{dynamic_cast<const CDVDInputStreamBluray*>(input)})
    return {.open = [disc](const std::string& clip) { return disc->OpenPipClip(clip); },
            .index = [disc](const std::string& clip) { return disc->ReadPipClipInfo(clip); },
            .tell = [disc](std::optional<double> time) { disc->TellPipTime(time); }};
#endif
  return {.open = [](const std::string&) { return nullptr; },
          .index = [](const std::string&) { return std::vector<uint8_t>{}; },
          .tell = [](std::optional<double>) {}};
}
} // unnamed namespace

void CVideoPlayer::UpdateDiscPip()
{
  if (m_discPipTold.exchange(false))
  {
    KODI::BLURAYPIP::State state;
    {
      std::unique_lock lock(m_discPipSection);
      state = m_discPipState;
    }
    // (from the start of a playlist that has one, on or not: it may be turned on at any time)
    if (!m_discPip && state.playlist && state.playlist->Any())
    {
      m_discPip = std::make_unique<CDiscPip>(m_clock, m_overlayContainer, *m_VideoPlayerAudio,
                                             m_titleShift, DiscPipDisc(m_pInputStream.get()));
      m_discPip->SetSpeed(m_playSpeed, m_processInfo->IsTempoAllowed(
                                           static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL));
    }
    if (m_discPip)
      m_discPip->Choose(state);

    auto told{CServiceBroker::GetDataCacheCore().GetDiscCommentary()};
    told.offered = static_cast<unsigned int>(state.OffersNow().size());
    told.chosen = state.ChosenNow();
    CServiceBroker::GetDataCacheCore().SetDiscCommentary(told);
  }
  if (m_discPip)
  {
    const auto plays{
        [](const CCurrentStream& stream)
        { return stream.id < 0 || stream.syncState == IDVDStreamPlayer::SYNC_INSYNC; }};
    m_discPip->Look(
        {.read = m_CurrentVideo.id < 0 ? DVD_NOPTS_VALUE : m_CurrentVideo.dts,
         .inSync = m_caching == CACHESTATE_DONE && plays(m_CurrentVideo) && plays(m_CurrentAudio),
         .ownSubtitles = m_CurrentSubtitle.id >= 0 &&
                         STREAM_SOURCE_MASK(m_CurrentSubtitle.source) != STREAM_SOURCE_DEMUX,
         .video = m_CurrentVideo.hint});
  }
}

void CVideoPlayer::EndDiscPip()
{
  m_discPipTold = false;
  if (!m_discPip)
    return;
  m_discPip.reset();
  CServiceBroker::GetDataCacheCore().SetDiscCommentary({});
}

void CVideoPlayer::NextDiscCommentary()
{
#if defined(HAVE_LIBBLURAY)
  const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
  if (!bluray)
    return;
  using Answer = CDVDInputStreamBluray::Commentary;
  int subtitles{-1};
  if (m_CurrentSubtitle.id >= 0 && m_VideoPlayerVideo->IsSubtitleEnabled() && m_pDemuxer &&
      STREAM_SOURCE_MASK(m_CurrentSubtitle.source) == STREAM_SOURCE_DEMUX)
  {
    if (const CDemuxStream* shown{
            m_pDemuxer->GetStream(m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id)})
      subtitles = shown->dvdNavId;
  }
  const Answer answer{bluray->NextCommentary(subtitles)};
  if (answer == Answer::CHANGED)
  {
    UpdateDiscPip();
    return;
  }
  const auto& strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(66664),
                                        strings.Get(answer == Answer::OFF    ? 66676
                                                    : answer == Answer::NONE ? 66674
                                                                             : 66675));
#endif
}

void CVideoPlayer::CheckStreamChanges(CCurrentStream& current, CDemuxStream* stream)
{
  if (current.stream  != (void*)stream
  ||  current.changes != stream->changes)
  {
    /* check so that dmuxer hints or extra data hasn't changed */
    /* if they have, reopen stream */

    if (current.hint != CDVDStreamInfo(*stream, true))
    {
#ifdef HAVE_DVBRIDGE
      // A video stream that became Dolby Vision while it plays (its RPUs, or the packets of its two
      // tracks, said so: CDVDDemuxFFmpeg): its output is chosen as for a new file when it is
      // opened again (OpenVideoStream()).
      if (current.type == StreamType::VIDEO && current.stream == static_cast<void*>(stream) &&
          current.hint.hdrType != StreamHdrType::HDR_TYPE_DOLBYVISION &&
          CDVDStreamInfo(*stream, true).hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
        m_dvNewFile = true;
      // Hades: ... or one with HDR10+ of its own beside its Dolby Vision that is sent as the other one
      // from now on (CDVDDemuxFFmpeg::ProbeDualHdr10Plus(), videoscreen.hadesdualhdr)
      if (current.type == StreamType::VIDEO && current.stream == static_cast<void*>(stream) &&
          current.hint.doviHdr10PlusWins != CDVDStreamInfo(*stream, true).doviHdr10PlusWins)
        m_dvNewFile = true;
      // Hades: ... or one taken for 3D that plays one view (CDVDDemuxFFmpeg::LookForSecondViewSets())
      if (current.type == StreamType::VIDEO && current.stream == static_cast<void*>(stream) &&
          KODI::MULTIVIEW::OneViewIs2D(current.hint.stereo_mode) &&
          CDVDStreamInfo(*stream, true).stereo_mode.empty())
        m_dvNewFile = true;
#endif
      m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_DEMUX);
      m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
      UpdateContent();
      OpenDefaultStreams(false);
    }

    current.stream = (void*)stream;
    current.changes = stream->changes;
  }
}

void CVideoPlayer::ProcessAudioData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
#ifdef HAVE_DVBRIDGE
  // Hades: read again after the demuxer went back for the video alone, and sent before
  if (m_videoOnly.active && DropRequeued(m_videoOnly.audio, pPacket))
    return;
#endif
  CheckStreamChanges(m_CurrentAudio, pStream);

  bool checkcont = CheckContinuity(m_CurrentAudio, pPacket);
  UpdateTimestamps(m_CurrentAudio, pPacket);

  if (checkcont && (m_CurrentAudio.avsync == CCurrentStream::AV_SYNC_CHECK))
    m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_NONE;

  bool drop = false;
  if (CheckPlayerInit(m_CurrentAudio))
    drop = true;

  /*
   * If CheckSceneSkip() returns true then demux point is inside an EDL cut and the packets are dropped.
   */
  if (CheckSceneSkip(m_CurrentAudio))
  {
    drop = true;
  }
  else
  {
    const auto hasEdit = m_Edl.InEdit(GetEdlTime(m_CurrentAudio));
    if (hasEdit && hasEdit.value()->action == EDL::Action::MUTE)
      drop = true;
  }

  // Hades: the speech sync of subtitles hears the same packets (a copy, while it listens)
  if (!drop)
    m_speechSync->AddAudio(*pPacket, TitleShiftOf(*pPacket));

  m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));

  if (!drop)
    m_CurrentAudio.packets++;
}

void CVideoPlayer::ProcessVideoData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
  CheckStreamChanges(m_CurrentVideo, pStream);
  bool checkcont = false;

  if( pPacket->iSize != 4) //don't check the EOF_SEQUENCE of stillframes
  {
    checkcont = CheckContinuity(m_CurrentVideo, pPacket);
    UpdateTimestamps(m_CurrentVideo, pPacket);
  }
  if (checkcont && (m_CurrentVideo.avsync == CCurrentStream::AV_SYNC_CHECK))
    m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_NONE;

  // Hades: the depth of the subtitles of a 3D Blu-ray, as the play item of this picture names it
  FollowSubtitleOffsetPlayItem(*pPacket);

  // Hades: on the title's timeline (a Blu-ray), for the lines of a subtitle file; told where it
  // differs by a frame or more from what was told (from the disc's menus, the clock of the clip).
  // A picture before the IN time of its play item is not presented (put at the start when played
  // directly): it tells nothing.
  if (pPacket->titleShift != DVD_NOPTS_VALUE && pPacket->dts != DVD_NOPTS_VALUE &&
      !pPacket->decodeOnly)
  {
    const double shift = TitleShiftOf(*pPacket);
    m_titleShift.Note(pPacket->dts, shift, DVD_MSEC_TO_TIME(1));
    if (std::abs(shift - m_titleShiftTold) >= DVD_MSEC_TO_TIME(40))
    {
      m_titleShiftTold = shift;
      CLog::Log(LOGINFO,
                "CVideoPlayer - the title's time is {:+.3f} s from the player's clock: the lines of "
                "a subtitle file are drawn at the title's time",
                shift / DVD_TIME_BASE);
    }
  }

  bool drop = false;
  if (CheckPlayerInit(m_CurrentVideo))
    drop = true;

  if (CheckSceneSkip(m_CurrentVideo))
    drop = true;

  m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));

  if (!drop)
    m_CurrentVideo.packets++;
}

void CVideoPlayer::ProcessSubData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
#ifdef HAVE_DVBRIDGE
  // Hades: read again after the demuxer went back for the video alone, and sent before
  if (m_videoOnly.active && DropRequeued(m_videoOnly.subtitle, pPacket))
    return;
#endif
  CheckStreamChanges(m_CurrentSubtitle, pStream);

  UpdateTimestamps(m_CurrentSubtitle, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentSubtitle))
    drop = true;

  if (CheckSceneSkip(m_CurrentSubtitle))
    drop = true;

  // Subtitle decoding is synchronous. Keep the packet alive through the
  // decode and publish the observation only after the decoder lock is free.
  if (CDVDMsgDemuxerPacket packet(pPacket, drop);
      m_VideoPlayerSubtitle->ProcessPacket(packet) &&
      m_SelectionStreams.MarkForcedPgs(m_CurrentSubtitle))
  {
    {
      std::unique_lock lock(m_content.m_section);
      m_content.m_selectionStreams.MarkForcedPgs(m_CurrentSubtitle);
    }
    CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
  }

  if(m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
    m_VideoPlayerSubtitle->UpdateOverlayInfo(std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream), LIBDVDNAV_BUTTON_NORMAL);
}

void CVideoPlayer::ProcessTeletextData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
#ifdef HAVE_DVBRIDGE
  // Hades: read again after the demuxer went back for the video alone, and sent before
  if (m_videoOnly.active && DropRequeued(m_videoOnly.teletext, pPacket))
    return;
#endif
  CheckStreamChanges(m_CurrentTeletext, pStream);

  UpdateTimestamps(m_CurrentTeletext, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentTeletext))
    drop = true;

  if (CheckSceneSkip(m_CurrentTeletext))
    drop = true;

  m_VideoPlayerTeletext->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));
}

void CVideoPlayer::ProcessRadioRDSData(CDemuxStream* pStream, DemuxPacket* pPacket)
{
#ifdef HAVE_DVBRIDGE
  // Hades: read again after the demuxer went back for the video alone, and sent before
  if (m_videoOnly.active && DropRequeued(m_videoOnly.rds, pPacket))
    return;
#endif
  CheckStreamChanges(m_CurrentRadioRDS, pStream);

  UpdateTimestamps(m_CurrentRadioRDS, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentRadioRDS))
    drop = true;

  if (CheckSceneSkip(m_CurrentRadioRDS))
    drop = true;

  m_VideoPlayerRadioRDS->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));
}

void CVideoPlayer::ProcessAudioID3Data(CDemuxStream* pStream, DemuxPacket* pPacket)
{
#ifdef HAVE_DVBRIDGE
  // Hades: read again after the demuxer went back for the video alone, and sent before
  if (m_videoOnly.active && DropRequeued(m_videoOnly.id3, pPacket))
    return;
#endif
  CheckStreamChanges(m_CurrentAudioID3, pStream);

  UpdateTimestamps(m_CurrentAudioID3, pPacket);

  bool drop = false;
  if (CheckPlayerInit(m_CurrentAudioID3))
    drop = true;

  if (CheckSceneSkip(m_CurrentAudioID3))
    drop = true;

  m_VideoPlayerAudioID3->SendMessage(std::make_shared<CDVDMsgDemuxerPacket>(pPacket, drop));
}

CacheInfo CVideoPlayer::GetCachingTimes()
{
  CacheInfo info{};

  if (!m_pInputStream || !m_pDemuxer)
    return info;

  XFILE::SCacheStatus status;
  if (!m_pInputStream->GetCacheStatus(&status))
    return info;

  const uint64_t& maxforward = status.maxforward;
  const uint64_t& cached = status.forward;
  const uint32_t& currate = status.currate;
  const uint32_t& maxrate = status.maxrate;
  const uint32_t& lowrate = status.lowrate;

  int64_t length = m_pInputStream->GetLength();
  int64_t remain = length - m_pInputStream->Seek(0, SEEK_CUR);

  if (length <= 0 || remain < 0)
    return info;

  double queueTime = GetQueueTime();
  double play_sbp = DVD_MSEC_TO_TIME(DemuxStreamLength()) / length; // (Hades: DemuxStreamLength())
  double queued = 1000.0 * queueTime / play_sbp;

  info.level = 0.0;
  info.offset = (cached + queued) / length;
  info.time = 0.0;
  info.valid = true;

  if (currate == 0)
    return info;

  // estimated playback time of current cached bytes
  const double cacheTime = (static_cast<double>(cached) / currate) + (queueTime / 1000.0);

  // cache level as current forward bytes / max forward bytes [0.0 - 1.0]
  const double cacheLevel = (maxforward > 0) ? static_cast<double>(cached) / maxforward : 0.0;

  info.time = cacheTime;

  if (lowrate > 0)
  {
    // buffer is full & our read rate is too low
    CLog::Log(LOGDEBUG, "Readrate {} was too low with {} required", lowrate, maxrate);
    info.level = -1.0;
  }
  else
    info.level = cacheLevel;

  return info;
}

bool CVideoPlayer::ShouldDeferSync(bool ready, std::chrono::steady_clock::time_point now)
{
  // EOF can report a NOPTS start while the video worker keeps decoding. Ordinary
  // PLAYER_STARTED messages put the worker in WAITSYNC, where waiting cannot help.
  if (!ready || !m_CurrentVideo.starttimePending || m_CurrentAudio.starttime != DVD_NOPTS_VALUE ||
      m_CurrentVideo.starttime != DVD_NOPTS_VALUE)
  {
    m_syncStartPtsWait.reset();
    return false;
  }

  if (!m_syncStartPtsWait)
    m_syncStartPtsWait = now;
  else if (now - *m_syncStartPtsWait >= 2000ms)
  {
    m_syncStartPtsWait.reset();
    CLog::Log(LOGWARNING,
              "VideoPlayer::Sync - no valid start pts after 2000ms, anchoring clock anyway");
    return false;
  }
  return true;
}

void CVideoPlayer::AlignResume(int speed)
{
  if (m_clockAligned || speed != DVD_PLAYSPEED_NORMAL || !m_clock.IsPaused() || m_CurrentVideo.id < 0 ||
      (m_pInputStream && m_pInputStream->IsRealtime()))
    return;
  // The sound that resumes is placed by the clock: it waits as long as the picture does.
  const auto back = m_renderManager.AlignClock(m_clock.GetClock(), std::nullopt, false);
  if (back && *back > 0.0)
  {
    m_clock.Advance(-*back);
    CLog::Log(LOGDEBUG,
              "VideoPlayer: the clock goes on {:.1f} ms back, in step with the refreshes of the "
              "output",
              *back / 1000.0);
  }
}

bool CVideoPlayer::ShouldWaitForSync(std::chrono::steady_clock::time_point now)
{
  // a resync that HandlePlaySpeed deferred ends within its own bound
  if (m_syncStartPtsWait)
    return true;

  const auto starting = [](const CCurrentStream& current)
  {
    return current.id >= 0 && current.packets > 0 &&
           current.syncState == IDVDStreamPlayer::SYNC_STARTING;
  };
  const bool busy = (starting(m_CurrentAudio) && m_VideoPlayerAudio->HasData()) ||
                    (starting(m_CurrentVideo) &&
                     (m_VideoPlayerVideo->HasData() || !m_VideoPlayerVideo->IsStalled())) ||
                    m_messenger.GetPacketCount(CDVDMsg::PLAYER_STARTED) > 0;
  if (!busy)
  {
    m_syncWait.reset();
    return false;
  }

  // a player that does not sync within the bound gets the drop at the close
  constexpr auto NAV_SYNC_WAIT_MAX = 2000ms;
  if (!m_syncWait)
    m_syncWait = now;
  return now - *m_syncWait < NAV_SYNC_WAIT_MAX;
}

void CVideoPlayer::OnInputWait(std::chrono::milliseconds waited)
{
  // Hades: called by the input on this thread, inside m_pDemuxer->Read(), while a read waits for a
  // source that stopped sending (CFileCache, IOControl::READ_WAIT). Only what HandlePlaySpeed()
  // does when the players run dry: the clock stops and the player buffers, which the GUI shows;
  // nothing that seeks, flushes or reads. Messages (a seek, a pause) wait for the read to return; a
  // stop ends the read at once (IOControl::READ_ABORT).
  if (m_bAbortRequest)
    return;
  m_inputWait.active = true;
  m_inputWait.waited = waited;

  // another file is asked for: this read is not waited for, the loop opens that one
  if (OpenFilePending())
  {
    if (!m_supersede.exchange(true))
      CLog::Log(LOGINFO, "VideoPlayer: another file is asked for while a read waits for its "
                         "source: the read ends, and the other one opens");
    m_pInputStream->Abort();
    return;
  }

  const bool tolerateStall =
      IsInMenuInternal() || (m_CurrentVideo.hint.flags & StreamFlags::FLAG_STILL_IMAGES);
  if (m_caching == CACHESTATE_DONE && m_playSpeed == DVD_PLAYSPEED_NORMAL && !tolerateStall &&
      !m_pInputStream->IsRealtime() &&
      ((m_VideoPlayerAudio->IsStalled() && m_CurrentAudio.inited) ||
       (m_VideoPlayerVideo->IsStalled() && m_CurrentVideo.inited)) &&
      m_syncTimer.IsTimePast() && m_VideoPlayerAudio->GetLevel() <= 50 &&
      m_processInfo->GetLevelVQ() <= 50)
  {
    SetCaching(CACHESTATE_FULL);
    m_sourceRead.outOfData++; // (Hades)
    m_buffering.refill.RanDry(); // (Hades)
    m_inputWait.paused = true;
    CLog::Log(LOGINFO,
              "VideoPlayer: the input waits for its source ({} ms so far) and the players ran "
              "dry: playback waits for it as while buffering, at {} ms",
              waited.count(), static_cast<int64_t>(DVD_TIME_TO_MSEC(m_clock.GetClock())));
  }
  if (m_caching != CACHESTATE_FULL && m_caching != CACHESTATE_INIT)
    return;

  // the state of the GUI (caching), which this loop would have updated
  UpdatePlayState(500);
  // what the wait is, on any skin: after 5 s without data, and again every 30 s
  if (waited >= 5s && (!m_inputWait.toldAt || waited - *m_inputWait.toldAt >= 30s))
  {
    m_inputWait.toldAt = waited;
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info, CGUIUtils::GetHadesString(59888, 51616),
        StringUtils::Format(CGUIUtils::GetHadesString(59889, 51617),
                            static_cast<int64_t>(waited.count() / 1000)),
        8000, false);
  }
}

void CVideoPlayer::InputWaitEnded()
{
  // Hades: after a read of a packet (ReadPacket())
  if (!m_inputWait.active)
    return;
  if (m_inputWait.waited >= 1s)
    CLog::Log(LOGINFO, "VideoPlayer: the input waited {} ms for its source{}",
              m_inputWait.waited.count(),
              m_bAbortRequest      ? " (the player closes)"
              : m_inputWait.paused ? "; playback goes on once the buffers have filled again"
                                   : "");
  m_inputWait = InputWaitState{};
}

bool CVideoPlayer::FilledToPlay()
{
  if (!m_buffering.since)
    return false;
  const int audio = m_CurrentAudio.id >= 0 ? m_VideoPlayerAudio->GetLevel() : -1;
  const int video = m_CurrentVideo.id >= 0 ? m_processInfo->GetLevelVQ() : -1;
  const double level = m_messageQueueTimeSize / 100.0;
  const double high = std::max({audio, video, 0}) * level;
  const double low = audio < 0 || video < 0 ? high : std::min(audio, video) * level;
  // (the rate that the cache was given is that of the video where its duration is known)
  return m_buffering.refill.Pass(
      low, high, m_buffering.sourceBytes, DemuxStreamLength() > 0 ? m_buffering.needed : 0,
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                            *m_buffering.since)
          .count());
}

void CVideoPlayer::WatchBuffering(bool ends)
{
  // Hades: SourceRate.h. What came from the source: where the input is, and what the cache holds
  // ahead of it, against the same at the first pass of the buffering.
  XFILE::SCacheStatus status;
  const int64_t position = m_pInputStream ? m_pInputStream->Seek(0, SEEK_CUR) : -1;
  if (position < 0 || !m_pInputStream->GetCacheStatus(&status))
  {
    m_buffering.since.reset();
    return;
  }
  // (what the cache took from the source, where it counts it; else where the input is and what the
  // cache holds ahead of it, which a seek turns into the length of the jump: SourceRate.h)
  const bool counted = status.sourceCounted;
  const int64_t bytes = counted ? static_cast<int64_t>(status.sourceBytes)
                                : position + static_cast<int64_t>(status.forward);
  m_buffering.sourceBytes = counted ? bytes : -1;
  m_buffering.needed = status.maxrate;
  const auto now = std::chrono::steady_clock::now();
  if (!m_buffering.since || m_buffering.counted != counted)
  {
    m_buffering.since.reset();
    if (!ends)
    {
      m_buffering.refill.Begin(m_messageQueueTimeSize, m_buffering.sourceBytes);
      m_buffering.since = now;
      m_buffering.startBytes = bytes;
      m_buffering.startWaitMs = static_cast<int64_t>(status.sourceWaitMs);
      m_buffering.startSeeks = status.sourceSeeks;
      m_buffering.startFillSeeks = status.sourceFillSeeks;
      m_buffering.counted = counted;
    }
    return;
  }
  const int64_t ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - *m_buffering.since).count();
  const int64_t sent = bytes - m_buffering.startBytes;
  const int64_t waited =
      counted ? static_cast<int64_t>(status.sourceWaitMs) - m_buffering.startWaitMs : -1;
  const bool limited = SOURCE_RATE::SourceLimited(ms, waited);
  const double needed = SOURCE_RATE::Mbits(status.maxrate, 1000);
  if (ends)
  {
    m_buffering.since.reset();
    m_buffering.startBytes = -1;
    const double rate = SOURCE_RATE::Mbits(sent, ms);
    const uint32_t seeks = counted ? status.sourceSeeks - m_buffering.startSeeks : 0;
    const uint32_t fills = counted ? status.sourceFillSeeks - m_buffering.startFillSeeks : 0;
    if (ms >= 1000 && sent >= 0)
      CLog::Log(LOGINFO,
                "VideoPlayer: the player buffered for {} ms (its queues hold {:.1f} s); its source "
                "sent {:.1f} MB meanwhile "
                "({:.1f} Mbit/s{}){}, and this video takes {:.1f} Mbit/s on average{}",
                ms, m_messageQueueTimeSize, static_cast<double>(sent) / 1e6, rate,
                counted ? StringUtils::Format(
                              "; the cache waited for the source {} ms of it, {:.1f} Mbit/s while it "
                              "did",
                              waited, SOURCE_RATE::Mbits(sent, waited))
                        : std::string(),
                seeks ? StringUtils::Format(
                            "; source seeks: {} for the reader, {} to refill cache zones",
                            seeks - fills, fills)
                      : std::string(),
                needed,
                rate >= needed ? ""
                : limited      ? ": the source is slower than the video"
                               : ": the cache did not wait for the source most of that time, so the "
                                 "source is not what the player waited for");
    return;
  }
  if (m_buffering.told || !limited || !SOURCE_RATE::Slower(ms, sent, status.maxrate))
    return;
  m_buffering.told = true;
  const double rate = SOURCE_RATE::Mbits(sent, ms);
  CLog::Log(LOGINFO,
            "VideoPlayer: the source sent {:.1f} Mbit/s in the {} ms that the player has buffered, "
            "less than the {:.1f} Mbit/s that this video takes on average: playback waits for it, "
            "and the user is told (once a file)",
            rate, ms, needed);
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                        CGUIUtils::GetHadesString(62869, 54928),
                                        StringUtils::Format(CGUIUtils::GetHadesString(62870, 54929),
                                                            StringUtils::Format("{:.1f}", rate),
                                                            StringUtils::Format("{:.1f}", needed)),
                                        8000, false);
}

void CVideoPlayer::HandlePlaySpeed()
{
  const bool isInMenu = IsInMenuInternal();
  const bool tolerateStall =
      isInMenu || (m_CurrentVideo.hint.flags & StreamFlags::FLAG_STILL_IMAGES);

  if (tolerateStall && m_caching != CACHESTATE_DONE)
    SetCaching(CACHESTATE_DONE);

  if (m_caching == CACHESTATE_FULL)
  {
    // Hades: what the source sends while the player buffers (SourceRate.h)
    WatchBuffering(false);
    const bool filled = FilledToPlay();
    CacheInfo cache = GetCachingTimes();
    if (cache.valid)
    {
      if (cache.level < 0.0)
      {
        CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "SourceSlow");
        SetCaching(CACHESTATE_INIT);
      }
      // Note: Previously used cache.level >= 1 would keep video stalled
      // event after cache was full
      // Talk link: https://github.com/xbmc/xbmc/pull/23760
      if (cache.time > m_messageQueueTimeSize)
        SetCaching(CACHESTATE_INIT);
      // Hades: a source that fills the queues faster than they are played goes on doing it while the
      // video plays: it does not wait for all of them (SourceRate.h)
      else if (filled && !m_pInputStream->IsRealtime())
        SetCaching(CACHESTATE_INIT);
    }
    else
    {
      if ((!m_VideoPlayerAudio->AcceptsData() && m_CurrentAudio.id >= 0) ||
          (!m_VideoPlayerVideo->AcceptsData() && m_CurrentVideo.id >= 0))
        SetCaching(CACHESTATE_INIT);
    }

    // if audio stream stalled, wait until demux queues have filled to 10% before
    // resuming playback. Both audio AND video need to be checked here - checking
    // audio alone means buffering can end while video hasn't recovered at all
    if (m_pInputStream->IsRealtime())
    {
      const bool audioReady = m_CurrentAudio.id < 0 || m_VideoPlayerAudio->GetLevel() > 10;
      const bool videoReady = m_CurrentVideo.id < 0 || m_processInfo->GetLevelVQ() > 10;

      if (audioReady && (videoReady || m_cachingTimer.IsTimePast()))
      {
        if (!videoReady)
        {
          CLog::Log(LOGDEBUG,
                    "Stream stalled, caching timeout reached before video recovered. "
                    "Audio: {} - Video: {}",
                    m_VideoPlayerAudio->GetLevel(), m_processInfo->GetLevelVQ());
        }
        SetCaching(CACHESTATE_INIT);
      }
    }
  }

  if (m_caching == CACHESTATE_INIT)
  {
    // if all enabled streams have been inited we are done
    if ((m_CurrentVideo.id >= 0 || m_CurrentAudio.id >= 0) &&
        (m_CurrentVideo.id < 0 || m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_STARTING) &&
        (m_CurrentAudio.id < 0 || m_CurrentAudio.syncState != IDVDStreamPlayer::SYNC_STARTING))
      SetCaching(CACHESTATE_PLAY);

    // handle exceptions
    if (m_CurrentAudio.id >= 0 && m_CurrentVideo.id >= 0)
    {
      if ((!m_VideoPlayerAudio->AcceptsData() || !m_VideoPlayerVideo->AcceptsData()) &&
          m_cachingTimer.IsTimePast())
      {
        SetCaching(CACHESTATE_DONE);
      }
    }
  }

  if (m_caching == CACHESTATE_PLAY)
  {
    // if all enabled streams have started playing we are done
    if ((m_CurrentVideo.id < 0 || !m_VideoPlayerVideo->IsStalled()) &&
        (m_CurrentAudio.id < 0 || !m_VideoPlayerAudio->IsStalled()))
      SetCaching(CACHESTATE_DONE);
  }

  if (m_caching == CACHESTATE_DONE)
  {
    if (m_playSpeed == DVD_PLAYSPEED_NORMAL && !tolerateStall)
    {
      // take action if audio or video stream is stalled
      if (((m_VideoPlayerAudio->IsStalled() && m_CurrentAudio.inited) ||
           (m_VideoPlayerVideo->IsStalled() && m_CurrentVideo.inited)) &&
          m_syncTimer.IsTimePast())
      {
        if (m_pInputStream->IsRealtime())
        {
          if ((m_CurrentAudio.id >= 0 && m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
               m_VideoPlayerAudio->IsStalled()) ||
              (m_CurrentVideo.id >= 0 && m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
               m_processInfo->GetLevelVQ() == 0))
          {
            CLog::Log(LOGDEBUG, "Stream stalled, start buffering. Audio: {} - Video: {}",
                      m_VideoPlayerAudio->GetLevel(), m_processInfo->GetLevelVQ());

            m_sourceRead.outOfData++; // (Hades)
            if (m_VideoPlayerAudio->AcceptsData() && m_VideoPlayerVideo->AcceptsData())
              SetCaching(CACHESTATE_FULL);
            else
              FlushBuffers(DVD_NOPTS_VALUE, false, true);
          }
        }
        else
        {
          // Keep the video level used to decide whether to buffer. The flush below clears it.
          // As before, skip that read if the first audio sample already rules out buffering.
          const int audioLevel = m_VideoPlayerAudio->GetLevel();
          const int videoLevel = audioLevel <= 50 ? m_processInfo->GetLevelVQ() : -1;
          if (audioLevel <= 50 && videoLevel <= 50)
          {
            SetCaching(CACHESTATE_FULL);
            m_sourceRead.outOfData++; // (Hades)
            m_buffering.refill.RanDry(); // (Hades)
          }
          else if (m_CurrentAudio.id >= 0 && m_CurrentAudio.inited &&
                   m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
                   m_VideoPlayerAudio->GetLevel() == 0)
          {
            CLog::Log(LOGDEBUG,"CVideoPlayer::HandlePlaySpeed - audio stream stalled, triggering re-sync");
            CDVDMsgPlayerSeek::CMode mode;
            if (m_CurrentVideo.id >= 0 && videoLevel >= 0 && videoLevel <= 100)
              mode.resyncVideoLevel = static_cast<int8_t>(videoLevel);
            FlushBuffers(DVD_NOPTS_VALUE, true, true);
            mode.time = (int)GetUpdatedTime();
            mode.backward = false;
            mode.accurate = true;
            mode.sync = true;
            mode.audioResync = true;
            m_sourceRead.resyncs++; // (Hades)
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
      }
      // care for live streams
      else if (m_pInputStream->IsRealtime())
      {
        // Skip SpeedAdjust for passthrough: the message queue level metric is
        // meaningless because passthrough packets are tiny and drain instantly,
        // so GetLevel() stays near 0. This triggers SetSpeedAdjust(-0.05) immediately
        // and the >10 restore threshold is never reached, causing permanent clock
        // drift at -50ms/s and persistent A/V sync oscillation.
        if (m_CurrentAudio.id >= 0 && !IsPassthrough())
        {
          double adjust = -1.0; // a unique value
          if (m_clock.GetSpeedAdjust() >= 0 && m_VideoPlayerAudio->GetLevel() < 5)
            adjust = -0.05;

          if (m_clock.GetSpeedAdjust() < 0 && m_VideoPlayerAudio->GetLevel() > 10)
            adjust = 0.0;

          if (adjust != -1.0)
          {
            m_clock.SetSpeedAdjust(adjust);
          }
        }
        // Hades: a slow-down set while the audio was decoded does not outlive a switch to
        // passthrough, which cannot follow it (the clock would drift from the audio until a
        // correction of 100 ms made it jump)
        else if (m_CurrentAudio.id >= 0 && m_clock.GetSpeedAdjust() != 0)
          m_clock.SetSpeedAdjust(0);
      }
    }
  }

  // sync streams to clock
  if ((m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC) ||
      (m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC))
  {
    unsigned int threshold = 20;
    if (m_pInputStream->IsRealtime())
      threshold = 40;

    bool video = m_CurrentVideo.id < 0 || (m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC) ||
                 (m_CurrentVideo.packets == 0 && m_CurrentAudio.packets > threshold) ||
                 (!m_VideoPlayerAudio->AcceptsData() && m_processInfo->GetLevelVQ() < 10);
    bool audio = m_CurrentAudio.id < 0 || (m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC) ||
                 (m_CurrentAudio.packets == 0 && m_CurrentVideo.packets > threshold) ||
                 (!m_VideoPlayerVideo->AcceptsData() && m_VideoPlayerAudio->GetLevel() < 10);

    const bool syncAudio = m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC &&
                           (m_CurrentAudio.avsync == CCurrentStream::AV_SYNC_CONT ||
                            m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_INSYNC);
    const bool syncVideo = m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC &&
                           (m_CurrentVideo.avsync == CCurrentStream::AV_SYNC_CONT ||
                            m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC);
    const bool deferNoPts = ShouldDeferSync(video && audio && !syncAudio && !syncVideo,
                                            std::chrono::steady_clock::now());

    if (syncAudio)
    {
      m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_NONE;
      m_VideoPlayerAudio->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, m_clock.GetClock()), 1);
    }
    else if (syncVideo)
    {
      m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_NONE;
      m_CurrentVideo.starttimePending = false;
      m_VideoPlayerVideo->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, m_clock.GetClock()), 1);
#ifdef HAVE_DVBRIDGE
      if (m_videoOnly.active && !m_videoOnly.videoBack)
      {
        m_videoOnly.videoBack = true;
        CLog::Log(LOGINFO,
                  "DVBridge: the video is back {} ms after its stream was opened again, in sync "
                  "with the audio, which played on ({} audio packets read again thrown away so far)",
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - m_videoOnly.at)
                      .count(),
                  m_videoOnly.audio.Dropped());
      }
#endif
    }
    else if (video && audio && !deferNoPts)
    {
      double clock = 0;
      if (m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
        CLog::Log(LOGDEBUG, "VideoPlayer::Sync - Audio - pts: {:f}, cache: {:f}, totalcache: {:f}",
                  m_CurrentAudio.starttime, m_CurrentAudio.cachetime, m_CurrentAudio.cachetotal);
      if (m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
        CLog::Log(LOGDEBUG, "VideoPlayer::Sync - Video - pts: {:f}, cache: {:f}, totalcache: {:f}",
                  m_CurrentVideo.starttime, m_CurrentVideo.cachetime, m_CurrentVideo.cachetotal);

      if (m_CurrentVideo.starttime != DVD_NOPTS_VALUE && m_CurrentVideo.packets > 0 &&
          m_playSpeed == DVD_PLAYSPEED_PAUSE)
      {
        clock = m_CurrentVideo.starttime;
      }
      else if (m_CurrentAudio.starttime != DVD_NOPTS_VALUE && m_CurrentAudio.packets > 0)
      {
        if (m_pInputStream->IsRealtime())
          clock = m_CurrentAudio.starttime - m_CurrentAudio.cachetotal - DVD_MSEC_TO_TIME(400);
        else
        {
          // Hades: the delay as it is now, not as it was when the audio was ready
          std::optional<double> delay;
          if (m_playSpeed != DVD_PLAYSPEED_PAUSE &&
              m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
            delay = m_VideoPlayerAudio->GetStartDelay();
          clock = m_CurrentAudio.starttime - delay.value_or(m_CurrentAudio.cachetime);
        }

        if (m_CurrentVideo.starttime != DVD_NOPTS_VALUE && (m_CurrentVideo.packets > 0))
        {
          if (m_CurrentVideo.starttime - m_CurrentVideo.cachetotal < clock)
          {
            clock = m_CurrentVideo.starttime - m_CurrentVideo.cachetotal;
          }
          else if (m_CurrentVideo.starttime > m_CurrentAudio.starttime &&
                   !m_pInputStream->IsRealtime())
          {
            const int audioLevel = m_VideoPlayerAudio->GetLevel();
            const double audioTimeMs = m_messageQueueTimeSize * 1000.0 * audioLevel / 100.0;
            const double maxAudioTime = clock + DVD_MSEC_TO_TIME(audioTimeMs);
            if ((m_CurrentVideo.starttime - m_CurrentVideo.cachetotal) > maxAudioTime)
              clock = maxAudioTime;
            else
              clock = m_CurrentVideo.starttime - m_CurrentVideo.cachetotal;
          }
        }
      }
      else if (m_CurrentVideo.starttime != DVD_NOPTS_VALUE && m_CurrentVideo.packets > 0)
      {
        clock = m_CurrentVideo.starttime - m_CurrentVideo.cachetotal;
      }

      m_syncStartPtsWait.reset();
      // Hades (3.0.1): in step with the refreshes of the output, before any sound is placed by it
      if (m_playSpeed == DVD_PLAYSPEED_NORMAL && !m_pInputStream->IsRealtime() &&
          m_CurrentVideo.id >= 0 && m_CurrentVideo.packets > 0 &&
          m_CurrentVideo.starttime != DVD_NOPTS_VALUE)
      {
        if (const auto back = m_renderManager.AlignClock(clock, m_CurrentVideo.starttime, true))
        {
          clock -= *back;
          CLog::Log(LOGINFO,
                    "VideoPlayer: the clock starts {:.1f} ms back, in step with the refreshes of "
                    "the output",
                    *back / 1000.0);
        }
        else
          CLog::Log(LOGINFO, "VideoPlayer: the clock starts as it comes: the pictures are not shown "
                             "for whole refreshes of this mode, or no refresh of it is known yet");
      }
      m_clock.Discontinuity(clock);
      m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_NONE;
      m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_NONE;
      m_CurrentVideo.starttimePending = false;
      m_VideoPlayerAudio->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, clock), 1);
      m_VideoPlayerVideo->SendMessage(
          std::make_shared<CDVDMsgDouble>(CDVDMsg::GENERAL_RESYNC, clock), 1);
      m_clockAligned = true; // (Hades: what was told is not changed by the end of the wait for data)
      SetCaching(CACHESTATE_DONE);
      m_clockAligned = false;
      UpdatePlayState(0);

      m_syncTimer.Set(3000ms);

      if (!m_State.streamsReady)
        SignalStreamsReady();
    }
    else
    {
      // exceptions for which stream players won't start properly
      // 1. videoplayer has not detected a keyframe within length of demux buffers
      if (m_CurrentAudio.id >= 0 && m_CurrentVideo.id >= 0 &&
          !m_VideoPlayerAudio->AcceptsData() &&
          m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_STARTING &&
          m_VideoPlayerVideo->IsStalled() &&
          m_CurrentVideo.packets > 10)
      {
        m_VideoPlayerAudio->AcceptsData();
        CLog::Log(LOGWARNING, "VideoPlayer::Sync - stream player video does not start, flushing buffers");
        FlushBuffers(DVD_NOPTS_VALUE, true, true);
      }
    }
  }
  else
    m_syncStartPtsWait.reset();

#ifdef HAVE_DVBRIDGE
  // Hades: the video stream opened again alone: once every stream read again has passed what its
  // player had, it is over; a video that is not back in time gets the accurate seek of before
  if (m_videoOnly.active)
  {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - m_videoOnly.at)
                             .count();
    if (KODI::VIDEOPLAYER::VideoLate(elapsed, m_videoOnly.videoBack))
    {
      EndVideoOnly("the video was not back in time");
      CLog::Log(LOGWARNING,
                "DVBridge: the video stream opened again alone was not back in sync within {} "
                "ms: the whole player seeks back to where it is, as before",
                KODI::VIDEOPLAYER::LATE_MS);
      CDVDMsgPlayerSeek::CMode mode;
      mode.time = (int)GetUpdatedTime();
      mode.backward = true;
      mode.accurate = true;
      mode.trickplay = true;
      mode.sync = true;
      m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
    }
    else if (m_videoOnly.videoBack && !m_videoOnly.audio.Armed() &&
             !m_videoOnly.subtitle.Armed() && !m_videoOnly.teletext.Armed() &&
             !m_videoOnly.rds.Armed() && !m_videoOnly.id3.Armed())
      EndVideoOnly(nullptr);
  }
#endif

  // handle ff/rw
  if (m_playSpeed != DVD_PLAYSPEED_NORMAL && m_playSpeed != DVD_PLAYSPEED_PAUSE)
  {
    if (isInMenu)
    {
      // this can't be done in menu
      SetPlaySpeed(DVD_PLAYSPEED_NORMAL);

    }
    else
    {
      bool check = true;

      // only check if we have video
      if (m_CurrentVideo.id < 0 || m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_INSYNC)
        check = false;
      // video message queue either initiated or already seen eof
      else if (m_CurrentVideo.inited == false && m_playSpeed >= 0)
        check = false;
      // don't check if time has not advanced since last check
      else if (m_SpeedState.lasttime == GetTime())
        check = false;
      // skip if frame at screen has no valid timestamp
      else if (m_VideoPlayerVideo->GetCurrentPts() == DVD_NOPTS_VALUE)
        check = false;
      // skip if frame on screen has not changed
      else if (m_SpeedState.lastpts == m_VideoPlayerVideo->GetCurrentPts() &&
               (m_SpeedState.lastpts > m_State.dts || m_playSpeed > 0))
        check = false;

      if (check)
      {
        m_SpeedState.lastpts  = m_VideoPlayerVideo->GetCurrentPts();
        m_SpeedState.lasttime = GetTime();
        m_SpeedState.lastabstime = m_clock.GetAbsoluteClock();

        double error;
        error  = m_clock.GetClock() - m_SpeedState.lastpts;
        error *= m_playSpeed / abs(m_playSpeed);

        // allow a bigger error when going ff, the faster we go
        // the the bigger is the error we allow
        if (m_playSpeed > DVD_PLAYSPEED_NORMAL)
        {
          double errorwin = static_cast<double>(m_playSpeed) / DVD_PLAYSPEED_NORMAL;
          if (errorwin > 8.0)
            errorwin = 8.0;
          error /= errorwin;
        }

        if (error > DVD_MSEC_TO_TIME(1000))
        {
          error  = (m_clock.GetClock() - m_SpeedState.lastseekpts) / 1000;

          // While rewinding, the demuxer resumes from a keyframe before the seek target;
          // seeking again before its read position reaches the clock discards that progress.
          const bool demuxerCatchingUp =
              m_playSpeed < 0 &&
              (m_CurrentVideo.dts == DVD_NOPTS_VALUE || m_CurrentVideo.dts < m_clock.GetClock());

          if (!demuxerCatchingUp &&
              (std::abs(error) > 1000 ||
               (m_VideoPlayerVideo->IsRewindStalled() && std::abs(error) > 100)))
          {
            CLog::Log(LOGDEBUG, "CVideoPlayer::Process - Seeking to catch up, error was: {:f}",
                      error);
            m_SpeedState.lastseekpts = m_clock.GetClock();
            int direction = (m_playSpeed > 0) ? 1 : -1;
            double iTime = (m_clock.GetClock() + m_State.time_offset + 1000000.0 * direction) / 1000;
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = iTime;
            mode.backward = (m_playSpeed < 0);
            mode.accurate = false;
            mode.restore = false;
            mode.trickplay = true;
            mode.sync = false;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
      }
    }
  }

  // reset tempo
  if (!m_State.cantempo)
  {
    float currentTempo = m_processInfo->GetNewTempo();
    if (currentTempo != 1.0f)
    {
      SetTempo(1.0f);
    }
  }
}

bool CVideoPlayer::CheckPlayerInit(CCurrentStream& current)
{
  if (current.inited)
    return false;

  if (current.startpts != DVD_NOPTS_VALUE)
  {
    if(current.dts == DVD_NOPTS_VALUE)
    {
      CLog::Log(LOGDEBUG, "{} - dropping packet type:{} dts:{:f} to get to start point at {:f}",
                __FUNCTION__, current.player, current.dts, current.startpts);
      return true;
    }

    // Hades: only audio and video, which decode from their first packet on to reach the start;
    // the other players keep their early packets, so nothing has to be decoded for them. A
    // subtitle file seeks to its last set before the target, often more than 20 s back, and moved
    // the start of every stream back to it (as could embedded subtitles, teletext, RDS and ID3)
    if ((current.type == StreamType::AUDIO || current.type == StreamType::VIDEO) &&
        (current.startpts - current.dts) > DVD_SEC_TO_TIME(20))
    {
      CLog::Log(LOGDEBUG, "{} - too far to decode before finishing seek", __FUNCTION__);
      if(m_CurrentAudio.startpts != DVD_NOPTS_VALUE)
        m_CurrentAudio.startpts = current.dts;
      if(m_CurrentVideo.startpts != DVD_NOPTS_VALUE)
        m_CurrentVideo.startpts = current.dts;
      if(m_CurrentSubtitle.startpts != DVD_NOPTS_VALUE)
        m_CurrentSubtitle.startpts = current.dts;
      if(m_CurrentTeletext.startpts != DVD_NOPTS_VALUE)
        m_CurrentTeletext.startpts = current.dts;
      if(m_CurrentRadioRDS.startpts != DVD_NOPTS_VALUE)
        m_CurrentRadioRDS.startpts = current.dts;
      if (m_CurrentAudioID3.startpts != DVD_NOPTS_VALUE)
        m_CurrentAudioID3.startpts = current.dts;
    }

    if(current.dts < current.startpts)
    {
      CLog::Log(LOGDEBUG, "{} - dropping packet type:{} dts:{:f} to get to start point at {:f}",
                __FUNCTION__, current.player, current.dts, current.startpts);
      return true;
    }
  }

  if (current.dts != DVD_NOPTS_VALUE)
  {
    current.inited = true;
    current.startpts = current.dts;
  }
  return false;
}

void CVideoPlayer::UpdateCorrection(DemuxPacket* pkt, double correction)
{
  pkt->m_ptsOffsetCorrection = correction;
  pkt->m_ptsOffset += correction;

  if(pkt->dts != DVD_NOPTS_VALUE)
    pkt->dts -= correction;
  if(pkt->pts != DVD_NOPTS_VALUE)
    pkt->pts -= correction;
}

void CVideoPlayer::UpdateTimestamps(CCurrentStream& current, DemuxPacket* pPacket)
{
  double dts = current.dts;
  /* update stored values */
  if(pPacket->dts != DVD_NOPTS_VALUE)
    dts = pPacket->dts;
  else if(pPacket->pts != DVD_NOPTS_VALUE)
    dts = pPacket->pts;

  /* calculate some average duration */
  if(pPacket->duration != DVD_NOPTS_VALUE)
    current.dur = pPacket->duration;
  else if(dts != DVD_NOPTS_VALUE && current.dts != DVD_NOPTS_VALUE)
    current.dur = 0.1 * (current.dur * 9 + (dts - current.dts));

  current.dts = dts;

  current.dispTime = pPacket->dispTime;
}

static void UpdateLimits(double& minimum, double& maximum, double dts)
{
  if(dts == DVD_NOPTS_VALUE)
    return;
  if(minimum == DVD_NOPTS_VALUE || minimum > dts) minimum = dts;
  if(maximum == DVD_NOPTS_VALUE || maximum < dts) maximum = dts;
}

// Hades: the position in the file of the packet read last (TIMELINE_MAP)
int64_t CVideoPlayer::LastPacketPosition() const
{
  const auto* ffmpeg = dynamic_cast<const CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  return ffmpeg ? ffmpeg->LastPacketPosition() : -1;
}

// Hades: from fast forward to play: the playback goes on from the picture on screen where the wait for it
// is short, and at the next key frame where it is not, or where it is not known (PlayFromPicture.h)
bool CVideoPlayer::GoesOnFromPicture()
{
  namespace PFP = KODI::VIDEOPLAYER::PLAY_FROM_PICTURE;
  auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  const double pts = m_VideoPlayerVideo->GetCurrentPts();
  const CDVDStreamInfo& video = m_CurrentVideo.hint;
  // (a video of fields can give two pictures for each one decoded: its pace is not known)
  if (!ffmpeg || !m_pInputStream || m_pInputStream->GetIPosTime() || m_timeline.HasJumps() ||
      pts == DVD_NOPTS_VALUE || video.fpsrate <= 0 || video.fpsscale <= 0 ||
      m_processInfo->GetVideoInterlaced())
    return false;

  PFP::Case c;
  if (!ffmpeg->KeyFramesAround(DVD_TIME_TO_MSEC(pts), c.keys))
    return false;
  c.fps = static_cast<double>(video.fpsrate) / video.fpsscale;
  c.pace = m_VideoPlayerVideo->GetDecodePace();
  c.before = m_pInputStream->InCache(c.keys.beforePos);
  if (c.keys.afterPos >= 0)
    c.after = m_pInputStream->InCache(c.keys.afterPos);
  c.sourceRate = m_cacheReadRate;
  const double wait = PFP::Wait(c);
  const bool from = wait <= PFP::MAX_WAIT_S;
  CLog::Log(LOGINFO,
            "CVideoPlayer - from fast forward, the playback goes on {}: {:.2f} s after its key "
            "frame, {:.0f} ms more to wait for it at {:.0f} pictures/s ({:.0f} at most)",
            from ? "from the picture on screen" : "at the next key frame", c.keys.before,
            wait * 1000.0, c.pace, PFP::MAX_WAIT_S * 1000.0);
  return from;
}

// Hades: after a seek in time of a file with jumps: where the demuxer landed is checked against the bytes
// of the part that holds the target, and sought again within them where it is another part with the same
// times (a file whose times start again); the start goes on the player's time and the packets read from
// there take the offset of the part (KODI::VIDEOPLAYER::TIMELINE_MAP)
double CVideoPlayer::SeekIntoPart(double targetPlayer,
                                  double demuxMs,
                                  double start,
                                  double partOffset)
{
  const int64_t landed = LastPacketPosition();
  const auto bytes = m_timeline.Locate(targetPlayer);
  auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  if (bytes && ffmpeg && !m_pInputStream->IsRealtime() && landed >= 0 &&
      (landed < bytes->first || (bytes->second >= 0 && landed >= bytes->second)))
  {
    double within = DVD_NOPTS_VALUE;
    if (ffmpeg->SeekTimeWithin(demuxMs, bytes->first, bytes->second, &within))
    {
      CLog::Log(
          LOGINFO,
          "VideoPlayer: the seek to {:.3f} s landed in another part of the file with the same "
          "times (at byte {}); sought again within its part (bytes {} to {})",
          targetPlayer / DVD_TIME_BASE, landed, bytes->first, bytes->second);
      if (within != DVD_NOPTS_VALUE)
        start = within;
    }
    else
      CLog::Log(
          LOGWARNING,
          "VideoPlayer: the seek to {:.3f} s landed in another part of the file with the same "
          "times (at byte {}), and could not be made within its part",
          targetPlayer / DVD_TIME_BASE, landed);
  }
  m_offset_pts = partOffset;
  OffsetReadAnew(); // (Hades)
  CLog::Log(
      LOGDEBUG,
      "VideoPlayer: seek in a file of {} parts: {:.3f} s of the player is {:.3f} s of the demuxer",
      m_timeline.Parts(), targetPlayer / DVD_TIME_BASE, DVD_MSEC_TO_TIME(demuxMs) / DVD_TIME_BASE);
  return start - partOffset;
}

// Hades: a seek in time of an internet source whose times jump, into a part whose bytes the map knows. Each
// position read is a request to the server (a round trip or two), and libavformat finds a time from the
// timestamps of the whole file as if they grew with the bytes: after a jump forward the time asked for lies
// before where they put it, and its search stepped back from near the end of the file a few tens of kilobytes at
// a time (measured: a seek 10 s into the second part of a file whose times jump by 970 s took 7 and 12 s with
// 50 and 100 ms between this machine and the server, and did not end in 15 s with 200 ms). The bytes of the part
// are halved instead (CDVDDemuxFFmpeg::SeekTimeWithin(), a few reads), and \p start is where it starts, on the
// demuxer's time. False where it cannot: the seek of libavformat, as before. A file of this machine or of the
// local network keeps that seek, whose reads cost nothing.
bool CVideoPlayer::SeekPartBytes(double targetPlayer, double demuxMs, double* start)
{
  auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  if (!ffmpeg || !m_pInputStream || m_pInputStream->IsRealtime() ||
      !URIUtils::IsInternetStream(m_pInputStream->GetFileName()))
    return false;
  const auto bytes = m_timeline.Locate(targetPlayer);
  if (!bytes)
    return false;
  double within = DVD_NOPTS_VALUE;
  if (!ffmpeg->SeekTimeWithin(demuxMs, bytes->first, bytes->second, &within))
    return false;
  if (start && within != DVD_NOPTS_VALUE)
    *start = within;
  CLog::Log(
      LOGDEBUG,
      "VideoPlayer: the seek to {:.3f} s of an internet source was made within the bytes of its "
      "part ({} to {})",
      targetPlayer / DVD_TIME_BASE, bytes->first, bytes->second);
  return true;
}

// Hades: the parts of the file found when the demuxer opened it (CDVDDemuxFFmpeg::ScanTimeline()), as
// soon as the demuxer's time has its origin (a transport stream: after its first packets) and the scan has
// ended (an internet source is scanned in the background), so that a seek can go to a part that playback has
// not met yet (KODI::VIDEOPLAYER::TIMELINE_MAP). Where playback has already put jumps in the map, those of
// the scan go in with them (CTimelineMap::Merge()); \p seeking: a seek follows, which takes the offset of the
// part it goes to from the map.
void CVideoPlayer::SeedTimeline(bool seeking)
{
  using namespace KODI::VIDEOPLAYER::TIMELINE_MAP;
  if (m_timelineSeeded || !m_pDemuxer || !m_pInputStream)
    return;
  auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  if (ffmpeg && !ffmpeg->TimelineReady())
    return;
  if (!ffmpeg || m_pInputStream->GetIPosTime())
  {
    m_timelineSeeded = true;
    return;
  }
  const auto jumps = ffmpeg->TimelineJumps();
  if (jumps.empty())
  {
    m_timelineSeeded = true;
    return;
  }
  if (!m_timeline.HasJumps())
  {
    m_timelineSeeded = true;
    m_timeline.Seed(jumps);
    CLog::Log(LOGDEBUG, "VideoPlayer: the file has {} parts, known before playback meets them",
              m_timeline.Parts());
    return;
  }
  switch (m_timeline.Merge(jumps, seeking ? -1 : LastPacketPosition()))
  {
    case MergeResult::MERGED:
      m_timelineSeeded = true;
      CLog::Log(LOGDEBUG,
                "VideoPlayer: the file has {} parts, those that playback met and those of the scan",
                m_timeline.Parts());
      break;
    case MergeResult::LATER:
      break;
    case MergeResult::NEVER:
      // (the jumps that playback found can be those of the demuxer, which its length has already)
      m_timelineSeeded = true;
      m_timelineFoundApart = false;
      break;
  }
}

bool CVideoPlayer::CheckContinuity(CCurrentStream& current, DemuxPacket* pPacket)
{
  SeedTimeline(); // (Hades)
  if (m_playSpeed < DVD_PLAYSPEED_PAUSE)
    return false;

  // Hades: the test patterns (the package hades-patterns) are pictures that stay on the screen an hour each, one
  // after the other, and nothing else plays with them: their times are the file's. Without this, the jump of an
  // hour to the next picture would be taken for a break in the stream and closed, and every pattern would be shown
  // for one frame. The same for the still of a photo of HDR (pictures/HdrPicture.h): its picture again at the end.
  if (m_hadesStills)
    return false;

  if( pPacket->dts == DVD_NOPTS_VALUE || current.dts == DVD_NOPTS_VALUE)
    return false;

  double mindts = DVD_NOPTS_VALUE, maxdts = DVD_NOPTS_VALUE;
  UpdateLimits(mindts, maxdts, m_CurrentAudio.dts);
  UpdateLimits(mindts, maxdts, m_CurrentVideo.dts);
  UpdateLimits(mindts, maxdts, m_CurrentAudio.dts_end());
  UpdateLimits(mindts, maxdts, m_CurrentVideo.dts_end());

  /* if we don't have max and min, we can't do anything more */
  if( mindts == DVD_NOPTS_VALUE || maxdts == DVD_NOPTS_VALUE )
    return false;

  double correction = 0.0;
  if( pPacket->dts > maxdts + DVD_MSEC_TO_TIME(1000))
  {
    CLog::Log(LOGDEBUG,
              "CVideoPlayer::CheckContinuity - resync forward :{}, prev:{:f}, curr:{:f}, diff:{:f}",
              current.type, current.dts, pPacket->dts, pPacket->dts - maxdts);
    correction = pPacket->dts - maxdts;
  }

  /* if it's large scale jump, correct for it after having confirmed the jump */
  if (pPacket->dts + DVD_MSEC_TO_TIME(1000) < current.dts_end())
  {
    CLog::Log(
        LOGDEBUG,
        "CVideoPlayer::CheckContinuity - resync backward :{}, prev:{:f}, curr:{:f}, diff:{:f}",
        current.type, current.dts, pPacket->dts, pPacket->dts - current.dts);
    correction = pPacket->dts - current.dts_end();
  }
  else if(pPacket->dts < current.dts)
  {
    CLog::Log(LOGDEBUG,
              "CVideoPlayer::CheckContinuity - wrapback :{}, prev:{:f}, curr:{:f}, diff:{:f}",
              current.type, current.dts, pPacket->dts, pPacket->dts - current.dts);
  }

  double lastdts = pPacket->dts;
  if(correction != 0.0)
  {
    // we want the dts values of two streams to close, or for one to be invalid (e.g. from a missing audio stream)
    double this_dts = pPacket->dts;
    double that_dts =
        current.type == StreamType::AUDIO ? m_CurrentVideo.lastdts : m_CurrentAudio.lastdts;

    if (m_CurrentAudio.id == -1 || m_CurrentVideo.id == -1 ||
       current.lastdts == DVD_NOPTS_VALUE ||
       fabs(this_dts - that_dts) < DVD_MSEC_TO_TIME(1000))
    {
      // Hades: the jump goes into the map of the file; one met again (after a seek back) keeps the
      // offset it had, so that the times of the parts after it stay where they were
      // (KODI::VIDEOPLAYER::TIMELINE_MAP)
      if (!m_pInputStream->GetIPosTime())
        correction = m_timeline.Found(pPacket->dts - correction, m_offset_pts + correction,
                                      correction, LastPacketPosition()) -
                     m_offset_pts;
      m_offset_pts += correction;
      UpdateCorrection(pPacket, correction);
      lastdts = pPacket->dts;
      // Hades: the pictures from this one on were read with the new offset; those before it, shown
      // later, with the one before (GetSubtitlePlaneOffset())
      {
        std::unique_lock lock(m_offsetMetadataSection);
        m_offsetRead.Changed(pPacket->dts, m_offset_pts);
      }
      CLog::Log(LOGDEBUG, "CVideoPlayer::CheckContinuity - update correction: {:f}", correction);
      if (current.avsync == CCurrentStream::AV_SYNC_CHECK)
        current.avsync = CCurrentStream::AV_SYNC_CONT;
    }
    else
    {
      // not sure yet - flags the packets as unknown until we get confirmation on another audio/video packet
      // (Hades: the times of the demuxer stay with the packet, for the pairing of the two layers of Dolby Vision)
      pPacket->unsureDts = pPacket->dts + pPacket->m_ptsOffset;
      if (pPacket->pts != DVD_NOPTS_VALUE)
        pPacket->unsurePts = pPacket->pts + pPacket->m_ptsOffset;
      pPacket->dts = DVD_NOPTS_VALUE;
      pPacket->pts = DVD_NOPTS_VALUE;
    }
  }
  else
  {
    if (current.avsync == CCurrentStream::AV_SYNC_CHECK)
      current.avsync = CCurrentStream::AV_SYNC_CONT;
  }
  current.lastdts = lastdts;
  return true;
}

std::chrono::milliseconds CVideoPlayer::GetEdlTime(const CCurrentStream& current) const
{
  // Input streams that own their timeline (bluray://, dvd://) hand the demuxer a raw stream
  // whose timestamps restart from zero whenever the demuxer is reopened - for instance after
  // an EDL skip that crosses a clip boundary. CheckContinuity() absorbs that jump into
  // m_offset_pts to keep the player clock monotonic, which leaves (dts + m_offset_pts) back
  // near zero rather than at the real position. Such streams stamp packets with the
  // input stream's own display time, so prefer that as the EDL reference.
  if (current.dispTime > 0)
    return std::chrono::milliseconds(current.dispTime);

  return std::chrono::milliseconds(DVD_TIME_TO_MSEC(current.dts + m_offset_pts));
}

// Hades: the demuxer's length of the file, less also the jumps of its times that playback has met and the scan
// of the file did not find (KODI::VIDEOPLAYER::TIMELINE_MAP::CTimelineMap::FoundGap(),
// CDVDDemuxFFmpeg::TimelineLength()): the length shown is right as soon as playback crosses each one
int CVideoPlayer::DemuxStreamLength() const
{
  if (!m_pDemuxer)
    return 0;
  if (m_timelineSeeded && m_timelineFoundApart && m_pInputStream && !m_pInputStream->GetIPosTime())
  {
    const double found = m_timeline.FoundGap();
    auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
    if (found != 0.0 && ffmpeg)
      return ffmpeg->TimelineLength(found);
  }
  return m_pDemuxer->GetStreamLength();
}

std::chrono::milliseconds CVideoPlayer::GetSourceStreamLength() const
{
  // Sources played through an input stream that provides its own timings (eg. bluray:// and
  // dvd://) present the demuxer with a raw stream carrying no container duration, so
  // GetStreamLength() reports 0. Fall back to the input stream, which knows the real length.
  if (m_pDemuxer)
  {
    if (const auto length{std::chrono::milliseconds(DemuxStreamLength())}; length > 0ms)
      return length;
  }

  if (m_pInputStream)
  {
    CDVDInputStream::ITimes* pTimes = m_pInputStream->GetITimes();
    CDVDInputStream::IDisplayTime* pDisplayTime = m_pInputStream->GetIDisplayTime();
    if (CDVDInputStream::ITimes::Times times; pTimes && pTimes->GetTimes(times))
      return std::chrono::milliseconds(DVD_TIME_TO_MSEC(times.ptsEnd - times.ptsStart));
    if (pDisplayTime && pDisplayTime->GetTotalTime() > 0)
      return std::chrono::milliseconds(pDisplayTime->GetTotalTime());
  }

  return 0ms;
}

bool CVideoPlayer::CheckSceneSkip(const CCurrentStream& current)
{
  if (!m_Edl.HasEdits())
    return false;

  if(current.dts == DVD_NOPTS_VALUE)
    return false;

  if(current.inited == false)
    return false;

  const auto hasEdit = m_Edl.InEdit(GetEdlTime(current));
  return hasEdit && hasEdit.value()->action == EDL::Action::CUT;
}

bool CVideoPlayer::IsNearStreamEnd(std::chrono::milliseconds time) const
{
  // Cut/skip time arithmetic can produce a result fractionally past the true stream end due to
  // millisecond rounding, which would cause the demuxer to stall rather than ending cleanly.
  const auto streamLength{GetSourceStreamLength()};
  return streamLength > 0ms && time + 50ms >= streamLength;
}

void CVideoPlayer::QueueAutoSceneSkip(std::chrono::milliseconds seekTime)
{
  if (IsNearStreamEnd(seekTime))
  {
    CLog::Log(LOGDEBUG, "{} - Resolved EDL skip target [{}] is at/near EOF [{}]. Ending playback.",
              __FUNCTION__, StringUtils::MillisecondsToTimeString(seekTime),
              StringUtils::MillisecondsToTimeString(GetSourceStreamLength()));

    SetCaching(CACHESTATE_DONE);

    // Abort the processing loop immediately, but keep the playback result as "ended".
    // The caller sets LastEditTime and suppresses any re-trigger (the player is terminating)
    m_bCloseRequest = false;
    m_error = false;
    m_bAbortRequest = true;

    // No point queueing the seek - the loop is terminating, and seeking to the stream end
    // only costs a demuxer seek and a buffer flush before it does.
    return;
  }

  CDVDMsgPlayerSeek::CMode mode;
  mode.time = seekTime.count();
  mode.backward = true;
  mode.accurate = true;
  mode.restore = false;
  mode.trickplay = false;
  mode.sync = true;
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
}

void CVideoPlayer::MarkCommBreakSkipped(const EDL::Edit& edit, std::chrono::milliseconds seekTime)
{
  CVariant announcement{StringUtils::SecondsToTimeString(
      std::chrono::duration_cast<std::chrono::seconds>(edit.end - edit.start).count(),
      TIME_FORMAT_MM_SS)};
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnCommercial",
                                                     announcement);

  // use resolved seek target, not edit.start, to also suppress
  // adjacent commercial breaks encountered while seeking
  m_Edl.SetLastEditTime(seekTime);
  m_Edl.SetLastEditActionType(EDL::Action::COMM_BREAK);
}

void CVideoPlayer::CheckAutoSceneSkip()
{
  if (!m_Edl.HasEdits())
    return;

  // Check that there is an audio and video stream.
  if((m_CurrentAudio.id < 0 || m_CurrentAudio.syncState != IDVDStreamPlayer::SYNC_INSYNC) ||
     (m_CurrentVideo.id < 0 || m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_INSYNC))
    return;

  // If there is a startpts defined for either the audio or video stream then VideoPlayer is still
  // still decoding frames to get to the previously requested seek point.
  if (m_CurrentAudio.inited == false ||
      m_CurrentVideo.inited == false)
    return;

  // m_State.time is refreshed only every 200 ms, so up to that much of a break would be shown
  // before skipping it. Advance it by what the clock moved since, unless a seek lies in between.
  std::chrono::milliseconds clock{GetTime()};
  const double elapsed{GetCaughtUpClock() - m_stateClock};
  if (elapsed > 0 && elapsed < DVD_MSEC_TO_TIME(1000))
    clock += std::chrono::milliseconds{llrint(DVD_TIME_TO_MSEC(elapsed))};

  const std::chrono::milliseconds correctClock = m_Edl.GetTimeAfterRestoringCuts(clock);
  auto hasEdit = m_Edl.InEdit(correctClock);

  // The renderer shows pictures ahead of the clock by its display latency, and the picture on
  // screen when a skip starts stays there until the seek is done. Skip a commercial break that
  // early, plus a margin for the time the skip takes to reach the renderer.
  if (!hasEdit && m_playSpeed == DVD_PLAYSPEED_NORMAL && m_SkipCommercials)
  {
    constexpr std::chrono::milliseconds SKIP_MARGIN{100};
    const std::chrono::milliseconds lead{
        std::max(0ll, llrint(DVD_TIME_TO_MSEC(m_renderManager.GetDisplayLatency()))) +
        SKIP_MARGIN.count()};
    auto ahead = m_Edl.InEdit(correctClock + lead);
    if (ahead && ahead.value()->action == EDL::Action::COMM_BREAK)
    {
      if (m_Edl.GetLastEditTime() != m_Edl.GetNextPlayableTime(ahead.value()->end))
        CLog::Log(LOGDEBUG, "{} - Commercial break [{}] is less than {} ms ahead of the clock.",
                  __FUNCTION__, StringUtils::MillisecondsToTimeString(ahead.value()->start),
                  lead.count());
      hasEdit = std::move(ahead);
    }
  }

  if (!hasEdit)
  {
    // @note: Users are allowed to jump back into EDL commercial breaks
    // do not reset the last edit time if the last surpassed edit is a commercial break
    if (m_Edl.GetLastEditActionType() != EDL::Action::COMM_BREAK)
    {
      m_Edl.ResetLastEditTime();
    }
    return;
  }

  const auto& edit = hasEdit.value();
  if (edit->action == EDL::Action::CUT)
  {
    if ((m_playSpeed > 0 && correctClock < (edit->start + 1s)) ||
        (m_playSpeed < 0 && correctClock < (edit->end - 1s)))
    {
      // Seeking either goes to the start or the end of the cut depending on the play direction.
      std::chrono::milliseconds seek = m_playSpeed >= 0 ? m_Edl.GetNextPlayableTime(edit->end)
                                                        : m_Edl.GetPrevPlayableTime(edit->start);

      // If the resolved seek target lands at the start of a commercial break and
      // auto-skip is enabled, absorb it into this seek so no frames are rendered
      // before the second CheckAutoSceneSkip cycle would otherwise fire.
      // The COMM_BREAK edit is preserved so the user can still seek back into it.
      const std::chrono::milliseconds cutEndSeek{seek};
      std::optional<EDL::Edit> absorbedCommBreak;
      if (m_playSpeed >= 0 && m_SkipCommercials)
      {
        const auto commEdit = m_Edl.InEdit(seek);
        if (commEdit && commEdit.value()->action == EDL::Action::COMM_BREAK)
        {
          absorbedCommBreak = *commEdit.value();
          seek = m_Edl.GetNextPlayableTime(commEdit.value()->end);
        }
      }

      // Act - and log - only once per resolved target. This is re-entered on every pass for as
      // long as the clock still resolves into the cut, which happens whenever playback sits at
      // the end of a leading cut: that position maps back to the cut itself.
      if (m_Edl.GetLastEditTime() != seek)
      {
        // Report correctClock, not clock: the edit boundaries are in raw source time, whereas
        // clock has already had the preceding cuts removed and so would not line up with them.
        CLog::Log(LOGDEBUG, "{} - Clock in EDL cut [{} - {}]: {}. Automatically skipping over.",
                  __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->start),
                  StringUtils::MillisecondsToTimeString(edit->end),
                  StringUtils::MillisecondsToTimeString(correctClock));

        if (absorbedCommBreak)
        {
          CLog::Log(LOGDEBUG,
                    "{} - CUT seek target [{}] lands in commercial break [{} - {}]; "
                    "advancing past it in single seek.",
                    __FUNCTION__, StringUtils::MillisecondsToTimeString(cutEndSeek),
                    StringUtils::MillisecondsToTimeString(absorbedCommBreak->start),
                    StringUtils::MillisecondsToTimeString(absorbedCommBreak->end));
        }

        if (m_playSpeed >= 0 && seek != edit->end)
        {
          CLog::Log(LOGDEBUG, "{} - Resolved cut end [{}] to next playable point [{}].",
                    __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->end),
                    StringUtils::MillisecondsToTimeString(seek));
        }
        else if (m_playSpeed < 0 && seek != edit->start)
        {
          CLog::Log(LOGDEBUG, "{} - Resolved cut start [{}] to prev playable point [{}].",
                    __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->start),
                    StringUtils::MillisecondsToTimeString(seek));
        }

        QueueAutoSceneSkip(seek);
        m_Edl.SetLastEditTime(seek);
        m_Edl.SetLastEditActionType(edit->action);
      }
    }
  }
  else if (edit->action == EDL::Action::COMM_BREAK)
  {
    // marker for commbreak may be inaccurate. allow user to skip into break from the back
    const std::chrono::milliseconds seek = m_Edl.GetNextPlayableTime(edit->end);

    // Compare against correctClock: edit->end is in raw source time, whereas clock has already
    // had the preceding cuts removed and would make this test progressively too permissive as
    // total cut time grows.
    if (m_playSpeed >= 0 && m_Edl.GetLastEditTime() != seek && correctClock < edit->end - 1s)
    {
      MarkCommBreakSkipped(*edit, seek);

      if (m_SkipCommercials)
      {
        // Report correctClock, not clock - see the equivalent note in the CUT branch above.
        CLog::Log(LOGDEBUG,
                  "{} - Clock in commercial break [{} - {}]: {}. Automatically skipping to next "
                  "playable point [{}].",
                  __FUNCTION__, StringUtils::MillisecondsToTimeString(edit->start),
                  StringUtils::MillisecondsToTimeString(edit->end),
                  StringUtils::MillisecondsToTimeString(correctClock),
                  StringUtils::MillisecondsToTimeString(seek));

        QueueAutoSceneSkip(seek);
      }
    }
  }
}

void CVideoPlayer::PutSeek(const CDVDMsgPlayerSeek::CMode& mode, double targetMs, int64_t offsetMs)
{
  auto message = std::make_shared<CDVDMsgPlayerSeek>(mode);
  // (Hades: from any thread the seek is on its way until its message is gone, CSeekPending, and the
  // player reports the offset that was announced for it)
  message->SetPending(m_seekPending->Ticket(targetMs));
  message->SetOffset(offsetMs);
  // Hades: the thread that draws the interface and the video does not wait: the wait, of up to
  // 500 ms, kept both from being drawn for as long as the player took to seek the stream, which
  // over a network takes longer. While the seek is on its way GetTime() reports its target, as it
  // would once the seek is handled (CSeekPending), and the seek bar knows that a seek is on its
  // way, as with a relative seek (SeekTimeRelative()).
  if (CServiceBroker::GetAppMessenger()->IsProcessThread() && !IsCurrentThread())
  {
    m_processInfo->SetStateSeeking(true);
    m_messenger.Put(message);
    return;
  }
  m_messenger.Put(message);
  SynchronizeDemuxer();
}

void CVideoPlayer::SynchronizeDemuxer()
{
  if(IsCurrentThread())
    return;
  if(!m_messenger.IsInited())
    return;

  auto message = std::make_shared<CDVDMsgGeneralSynchronize>(500ms, SYNCSOURCE_PLAYER);
  m_messenger.Put(message);
  message->Wait(m_bStop, 0);
}

void CVideoPlayer::KeepSeekLeftOut(CDVDMsgPlayerSeek& msg, double targetMs, double nowMs)
{
  // (trick play asks for its next step by itself)
  if (msg.GetTrickPlay())
    return;
  CSeekLeftOut::Step step;
  step.targetMs = targetMs;
  step.backward = msg.GetBackward();
  step.restore = msg.GetRestore();
  step.offsetMs = msg.GetOffset();
  step.keptAtMs = nowMs / 1000;
  // (the seek stays on its way meanwhile: the time reported is its target, CSeekPending)
  step.ticket = msg.TakePending();
  m_seekLeftOut.Keep(std::move(step));
}

void CVideoPlayer::DropSeekLeftOut(const char* why)
{
  if (const auto step = m_seekLeftOut.Take())
    CLog::Log(LOGINFO,
              "Seek: the step to {}, left out while the video of the seek before it was not in "
              "sync, is not made: {}",
              CSeekTrace::Time(step->targetMs), why);
}

void CVideoPlayer::ApplySeekLeftOut()
{
  if (!m_seekLeftOut.Kept())
    return;
  // (one asked for after it goes from its target, CSeekPending, and must not be put before it; nor
  // the seek of a bookmark, whose state, PLAYER_SET_STATE, comes first and is for its seek only)
  if (m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK) > 0 ||
      m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER) > 0 ||
      m_messenger.GetPacketCount(CDVDMsg::PLAYER_SET_STATE) > 0)
  {
    DropSeekLeftOut("another seek came after it");
    return;
  }
  const double nowMs = m_clock.GetAbsoluteClock() / 1000;
  switch (m_seekLeftOut.Check(
      m_CurrentVideo.id < 0 || m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_INSYNC, nowMs))
  {
    case CSeekLeftOut::Due::NOTHING:
      return;
    case CSeekLeftOut::Due::TOO_LATE:
      static_assert(CSeekLeftOut::MAX_WAIT_MS == 5000, "the line below says 5 s");
      DropSeekLeftOut("the video was not in sync within 5 s of it");
      return;
    case CSeekLeftOut::Due::MAKE:
      break;
  }
  CSeekLeftOut::Step step = *m_seekLeftOut.Take();
  CDVDMsgPlayerSeek::CMode mode;
  mode.time = step.targetMs;
  mode.relative = false;
  mode.backward = step.backward;
  mode.accurate = false;
  mode.restore = step.restore;
  mode.trickplay = false;
  mode.sync = true;
  auto message = std::make_shared<CDVDMsgPlayerSeek>(mode);
  message->SetPending(std::move(step.ticket));
  message->SetOffset(step.offsetMs);
  CLog::Log(LOGINFO,
            "Seek: to {}, a step left out while the video of the seek before it was not in sync, "
            "made now that it is ({} ms after it was left out)",
            CSeekTrace::Time(step.targetMs), std::lround(nowMs - step.keptAtMs));
  m_messenger.Put(message);
}

IDVDStreamPlayer* CVideoPlayer::GetStreamPlayer(unsigned int target)
{
  if(target == VideoPlayer_AUDIO)
    return m_VideoPlayerAudio.get();
  if(target == VideoPlayer_VIDEO)
    return m_VideoPlayerVideo.get();
  if(target == VideoPlayer_SUBTITLE)
    return m_VideoPlayerSubtitle.get();
  if(target == VideoPlayer_TELETEXT)
    return m_VideoPlayerTeletext.get();
  if(target == VideoPlayer_RDS)
    return m_VideoPlayerRadioRDS.get();
  if (target == VideoPlayer_ID3)
    return m_VideoPlayerAudioID3.get();
  return NULL;
}

void CVideoPlayer::SendPlayerMessage(std::shared_ptr<CDVDMsg> pMsg, unsigned int target)
{
  IDVDStreamPlayer* player = GetStreamPlayer(target);
  if(player)
    player->SendMessage(std::move(pMsg), 0);
}

bool CVideoPlayer::UpdateClosingItem(CFileItem& item, bool& closed)
{
  // Hades: another file was asked for before this one opened (Prepare())
  if (!m_pInputStream)
    return false;

  const bool openedOnPlaylist{IsBlurayPlaylist(item.GetDynPath())};
  UpdateFileItemStreamDetails(item, UpdateStreamDetails::UPDATE_IF_FLAGGED);

  // For blurays/DVDs played through the menu, the last stream may not be the main title
  // In which case get the main title stream details
  // If we determine it was stopped in a menu then closed should be false (and the OnPlaybackEnded routines triggered)
  //  and m_State can be set to show we are finished (so a bookmark isn't created) by setting time to timeMax
  // If we decide nothing was played then the state is cleared
  // For other input streams no action is taken (as NONE is returned by the default virtual function)
  constexpr double STREAM_FINISHED{std::numeric_limits<double>::max()};
  const CDVDInputStream::UpdateState updateState{
      m_pInputStream->UpdateItemFromSavedStates(item, m_State.time, closed)};
  switch (updateState)
  {
    using enum CDVDInputStream::UpdateState;
    case FINISHED:
      m_State.timeMax = m_State.time = STREAM_FINISHED;
      break;
    case NOT_PLAYED:
      m_State.Clear();
      break;
    case NONE:
      break;
  }

  // Hades: what this playback found of the HDR of its video, for the details that the library
  // keeps of the item: where the video is the one of the item. Not of a DVD (no HDR), nor of a
  // Blu-ray playlist other than the one kept for the item (a menu that played last)
  bool videoOfItem = updateState != CDVDInputStream::UpdateState::NOT_PLAYED &&
                     !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD);
#if defined(HAVE_LIBBLURAY)
  if (const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream))
    videoOfItem = videoOfItem && item.GetProperty("bluray_playlist").asInteger(-1) ==
                                     static_cast<int64_t>(bluray->GetPlaylist());
#endif
  if (videoOfItem)
    AttachPlayedVideo(item);

  // A playlist opened on its own is what played, however short, and a DVD's settings are always
  // its own file's. What a Blu-ray menu would play isn't known.
  return updateState != CDVDInputStream::UpdateState::NOT_PLAYED || openedOnPlaylist ||
         m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD);
}

void CVideoPlayer::OnExit()
{
  CLog::Log(LOGINFO, "CVideoPlayer::OnExit()");
  m_speechSync->Stop(); // (Hades: the speech sync of subtitles ends with the playback)
  m_seekPending->Clear(); // (Hades)
  DropSeekLeftOut("playback stopped"); // (Hades)
  // Hades: the most the subtitle packets kept for a switch of stream took (CSubtitleTrackMemory)
  if (m_subtitleTracks.PeakBytes() > 0)
    CLog::Log(LOGINFO,
              "CVideoPlayer: the subtitle packets kept for a switch of stream took at most {} KiB "
              "(of {} KiB allowed)",
              m_subtitleTracks.PeakBytes() / 1024, CSubtitleTrackMemory::MAX_BYTES / 1024);
  m_subtitleTracks.Reset();
  m_subtitleTracks.ResetPeak();

  // set event to inform openfile something went wrong in case openfile is still waiting for this event
  SetCaching(CACHESTATE_DONE);

  // close each stream
  if (!m_bAbortRequest)
    CLog::Log(LOGINFO, "VideoPlayer: eof, waiting for queues to empty");

  CFileItem fileItem(m_item);
  const bool played{UpdateClosingItem(fileItem, m_bCloseRequest)};

  CloseStream(m_CurrentAudio, !m_bAbortRequest);
  // Hades: whether the file has a video stream, for the wait for its last pictures below
  const bool hadVideo = m_CurrentVideo.id >= 0;
  CloseStream(m_CurrentVideo, !m_bAbortRequest);
  CloseStream(m_CurrentTeletext,!m_bAbortRequest);
  CloseStream(m_CurrentRadioRDS, !m_bAbortRequest);
  CloseStream(m_CurrentAudioID3, !m_bAbortRequest);
  // the generalization principle was abused for subtitle player. actually it is not a stream player like
  // video and audio. subtitle player does not run on its own thread, hence waitForBuffers makes
  // no sense here. waitForBuffers is abused to clear subtitle overlays (false clears them)
  // subtitles are added from video player. after video player has finished, overlays have to be cleared.
  CloseStream(m_CurrentSubtitle, false);
  m_subtitleSearch->Stop();
  EndDiscPip(); // (Hades)
  m_overlayContainer.Clear();

  // Hades: at the end of a file, its last pictures are shown before the render loop goes and the
  // render manager is flushed (KODI::VIDEOPLAYER::EOF_PRESENTATION)
  {
    namespace EOFP = KODI::VIDEOPLAYER::EOF_PRESENTATION;
    const auto start = std::chrono::steady_clock::now();
    int late = 0, queued = 0, discard = 0, atStart = 0;
    double pts = 0.0;
    std::chrono::milliseconds waited{0};
    m_renderManager.GetStats(late, pts, queued, discard);
    atStart = queued;
    while (EOFP::Waits(!m_bAbortRequest, hadVideo, queued, waited))
    {
      CThread::Sleep(EOFP::STEP);
      m_renderManager.GetStats(late, pts, queued, discard);
      waited = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start);
    }
    if (atStart > 0 && !m_bAbortRequest && hadVideo)
      CLog::Log(queued > 0 ? LOGWARNING : LOGINFO,
                "VideoPlayer: at the end of the file, {} of its pictures were still to be shown: {} "
                "in {} ms{}",
                atStart, queued > 0 ? "not all of them were" : "they were", waited.count(),
                queued > 0 ? StringUtils::Format(" ({} left, given up after {} ms)", queued,
                                                 EOFP::MAX_WAIT.count())
                           : std::string());
  }
  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);

  IPlayerCallback *cb = &m_callback;
  if (played)
  {
    CVideoSettings vs = m_processInfo->GetVideoSettings();
    m_outboundEvents->Submit([=]() { cb->StoreVideoSettings(fileItem, vs); });
    StoreFilmSettings(vs);
  }

  CBookmark bookmark;
  bookmark.totalTimeInSeconds = 0;
  bookmark.timeInSeconds = 0;
  if (m_State.startTime == 0)
  {
    bookmark.totalTimeInSeconds = m_State.timeMax / 1000;
    bookmark.timeInSeconds = m_State.time / 1000;
  }
  bookmark.player = m_name;
  bookmark.playerState = GetPlayerState();
  m_outboundEvents->Submit([=]() {
    cb->OnPlayerCloseFile(fileItem, bookmark);
  });

  // destroy objects
  m_renderManager.Flush(false, false);
  m_pDemuxer.reset();
  m_pSubtitleDemuxer.reset();
  m_subtitleDemuxerMap.clear();
  m_pCCDemuxer.reset();
  SetInputForAbort(nullptr);
  if (m_pInputStream.use_count() > 1)
    throw std::runtime_error("m_pInputStream reference count is greater than 1");
  m_pInputStream.reset();

  // clean up all selection streams
  m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NONE);

  m_messenger.End();

  CFFmpegLog::ClearLogLevel();
  m_bStop = true;

  bool error = m_error;
  bool close = m_bCloseRequest;
  // Hades: of this open (IPlayerCallback::OnPlayBack...Of())
  const unsigned int openId = m_playerOptions.openId;
  m_outboundEvents->Submit([=]() {
    if (close)
      cb->OnPlayBackStoppedOf(openId);
    else if (error)
      cb->OnPlayBackErrorOf(openId);
    else
      cb->OnPlayBackEndedOf(openId);
  });
}

void CVideoPlayer::HandleMessages()
{
  std::shared_ptr<CDVDMsg> pMsg = nullptr;

  // Hades: a step left out while the video was not in sync is made once it is (CSeekLeftOut)
  ApplySeekLeftOut();
  UpdateDiscPip(); // (Hades)

  while (m_messenger.Get(pMsg, 0ms) == MSGQ_OK)
  {
    // Hades: the edition state of a bookmark (PLAYER_SET_STATE) is for the seek that comes right
    // after it, and for no other: every seek taken from the queue takes it, also one that is left
    // out (another seek after it, a relative seek), so that it never reaches a later seek
    std::optional<std::string> seekStateTag;
    if (pMsg->IsType(CDVDMsg::PLAYER_SEEK))
      seekStateTag = std::exchange(m_seekStateTag, std::nullopt);

    if (pMsg->IsType(CDVDMsg::PLAYER_OPENFILE) &&
        m_messenger.GetPacketCount(CDVDMsg::PLAYER_OPENFILE) == 0)
    {
      CDVDMsgOpenFile& msg(*std::static_pointer_cast<CDVDMsgOpenFile>(pMsg));

      // Hades: the file asked for is opened now: what ended the reads of the one it replaces
      // (SupersedeHeldFile()) does not reach it, and that one is not aborted from now on
      {
        std::unique_lock lock(m_inputAbortSection);
        m_supersede = false;
        m_inputForAbort = nullptr;
      }

      IPlayerCallback *cb = &m_callback;
      CFileItem fileItem(m_item);
      // Hades: a file that another one replaced before it opened (Prepare()) keeps the settings it
      // has: the ones here are still of the video before it
      bool played{m_pInputStream != nullptr};
      // Leaving a playlist here isn't its end, eg. a seek into another part of a disc stack, so it
      // is saved as opened and not judged stopped or finished
      if (played && IsBlurayPlaylist(fileItem.GetDynPath()))
        UpdateFileItemStreamDetails(fileItem, UpdateStreamDetails::UPDATE_IF_FLAGGED);
      else
      {
        bool closed{true};
        played = UpdateClosingItem(fileItem, closed);
      }
      if (played)
      {
        CVideoSettings vs = m_processInfo->GetVideoSettings();
        m_outboundEvents->Submit([=]() { cb->StoreVideoSettings(fileItem, vs); });
        StoreFilmSettings(vs);
      }

      CBookmark bookmark;
      bookmark.totalTimeInSeconds = 0;
      bookmark.timeInSeconds = 0;
      if (m_State.startTime == 0)
      {
        bookmark.totalTimeInSeconds = m_State.timeMax / 1000;
        bookmark.timeInSeconds = m_State.time / 1000;
      }
      bookmark.player = m_name;
      bookmark.playerState = GetPlayerState();
      m_outboundEvents->Submit([=]() {
        cb->OnPlayerCloseFile(fileItem, bookmark);
      });

      // Hades: other threads read the item (PlaylistTypeHint())
      std::unique_lock itemLock(m_itemSection);
      m_item = msg.GetItem();
      m_hadesPatterns = IsHadesPatterns(m_item);
      m_hadesCard = 0;
      m_hadesStills = IsHadesStills(m_item);
      m_playerOptions = msg.GetOptions();
      itemLock.unlock();
      m_seekPending->Clear(); // (Hades)
      DropSeekLeftOut("another file is played"); // (Hades)
      // Hades: the speech sync of subtitles: on or off for that video ends with it
      m_speechSync->Stop();

      m_processInfo->SetPlayTimes(0,0,0,0);

      // Hades: the item as it is now, and its open: this thread changes m_item while the
      // notification waits (the next file asked for)
      m_outboundEvents->Submit([cb, started = m_item, openId = m_playerOptions.openId]()
                               { cb->OnPlayBackStartedOf(openId, started); });

      FlushBuffers(DVD_NOPTS_VALUE, true, true);
      m_renderManager.Flush(false, false);
      m_pDemuxer.reset();
      m_pSubtitleDemuxer.reset();
      m_subtitleDemuxerMap.clear();
      m_pCCDemuxer.reset();
      EndDiscPip(); // (Hades: it may read the files of the disc)
      if (m_pInputStream.use_count() > 1)
        throw std::runtime_error("m_pInputStream reference count is greater than 1");
      m_pInputStream.reset();

      m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NONE);

      Prepare();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SEEK) &&
        m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK) == 0 &&
        m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER) == 0)
    {
      CDVDMsgPlayerSeek& msg(*std::static_pointer_cast<CDVDMsgPlayerSeek>(pMsg));
      m_chapterTarget.Forget(); // (Hades: a seek in time ends a step to a chapter)

      // Hades: what the seek takes, for its line in the log (CSeekTrace; not the seeks of trick
      // play, which come with every step of it)
      CSeekTrace::Seek trace;
      trace.askedNs = msg.AskedNs();
      trace.handledNs = SeekTraceNowNs();
      trace.fromMs = m_State.time;
      trace.relative = msg.GetRelative();
      trace.audioResync = msg.IsAudioResync();
      trace.resyncVideoLevel = msg.GetResyncVideoLevel();
      trace.paused = m_playSpeed == DVD_PLAYSPEED_PAUSE;
      trace.toMs = msg.GetRelative() ? m_State.time + msg.GetTime() : msg.GetTime();
      const auto leftOut = [&](const char* why)
      {
        if (!msg.GetTrickPlay())
          CLog::Log(LOGINFO, "{}: left out, {}", CSeekTrace::Request(trace), why);
      };

      if (!m_State.canseek)
      {
        leftOut("the stream cannot seek");
        m_processInfo->SetStateSeeking(false);
        continue;
      }

      // skip seeks if player has not finished the last seek
      if (m_CurrentVideo.id >= 0 &&
          m_CurrentVideo.syncState != IDVDStreamPlayer::SYNC_INSYNC)
      {
        double now = m_clock.GetAbsoluteClock();
        if (m_playSpeed == DVD_PLAYSPEED_NORMAL &&
            (now - m_State.lastSeek)/1000 < 2000 &&
            !msg.GetAccurate())
        {
          leftOut(msg.GetTrickPlay()
                      ? "the video of the seek before it is not in sync yet (an inaccurate seek "
                        "within 2 s of it)"
                      : "the video of the seek before it is not in sync yet (an inaccurate seek "
                        "within 2 s of it): it is made once the video is");
          // Hades: ... and the last such step is made once the video is in sync (CSeekLeftOut)
          KeepSeekLeftOut(msg, trace.toMs, now);
          m_processInfo->SetStateSeeking(false);
          continue;
        }
      }
      // Hades: this seek goes from where the playback is: a step kept before it is not made
      DropSeekLeftOut("another seek came after it");

      if (!msg.GetTrickPlay())
      {
        m_processInfo->SeekFinished(msg.GetOffset()); // (Hades: what the asker announced)
        SetCaching(CACHESTATE_FLUSH);
      }

      double start = DVD_NOPTS_VALUE;

      double time = msg.GetTime();
      if (msg.GetRelative())
        time = (m_clock.GetClock() + m_State.time_offset) / 1000l + time;

      time = msg.GetRestore()
                 ? m_Edl.GetTimeAfterRestoringCuts(std::chrono::milliseconds(std::lround(time)))
                       .count()
                 : time;

      // Hades: the seek of a bookmark saved with another edition of the file (or with none)
      if (seekStateTag && !msg.GetRelative() && msg.GetRestore())
      {
        if (const auto fileTime = EditionSavedPosition(
                *seekStateTag, std::chrono::milliseconds(std::lround(msg.GetTime()))))
          time = static_cast<double>(fileTime->count());
      }

      bool accurate = msg.GetAccurate();
      bool backward = msg.GetBackward();

      // Skip a commercial break now, CheckAutoSceneSkip() would show a picture of it first.
      if (m_SkipCommercials && m_playSpeed >= 0 && !msg.GetTrickPlay())
      {
        const std::chrono::milliseconds target(std::lround(time));
        const auto commEdit = m_Edl.InEdit(target);
        if (commEdit && commEdit.value()->action == EDL::Action::COMM_BREAK &&
            target < commEdit.value()->end - 1s)
        {
          const auto& edit = commEdit.value();
          const std::chrono::milliseconds seek = m_Edl.GetNextPlayableTime(edit->end);

          // Leave a break at the end of the stream to CheckAutoSceneSkip(), which ends playback.
          if (m_Edl.GetLastEditTime() != seek && !IsNearStreamEnd(seek))
          {
            CLog::Log(LOGDEBUG,
                      "{} - Seek target {} is in commercial break [{} - {}]. Seeking to next "
                      "playable point [{}] instead.",
                      __FUNCTION__, StringUtils::MillisecondsToTimeString(target),
                      StringUtils::MillisecondsToTimeString(edit->start),
                      StringUtils::MillisecondsToTimeString(edit->end),
                      StringUtils::MillisecondsToTimeString(seek));

            MarkCommBreakSkipped(*edit, seek);

            time = static_cast<double>(seek.count());
            accurate = true;
            backward = true;
          }
        }
      }

      // if input stream doesn't support ISeekTime, convert back to pts
      //! @todo
      //! After demuxer we add an offset to input pts so that displayed time and clock are
      //! increasing steadily. For seeking we need to determine the boundaries and offset
      //! of the desired segment. With the current approach calculated time may point
      //! to nirvana
      if (m_pInputStream->GetIPosTime() == nullptr)
        time -= m_State.time_offset/1000l;

      // Hades: the target is a time of the player; in a file with jumps, the demuxer has it at that
      // time plus the offset of the part that holds it, and the packets read from there take that
      // offset (KODI::VIDEOPLAYER::TIMELINE_MAP). Without jumps the offset is 0: as before. The scan of
      // an internet source, in the background, is waited for while it runs (CDVDDemuxFFmpeg::ScanTimeline()).
      if (auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
          ffmpeg && m_pInputStream->GetIPosTime() == nullptr)
        ffmpeg->WaitTimelineScan();
      SeedTimeline(true);
      const double targetPlayer = DVD_MSEC_TO_TIME(time);
      double partOffset = m_offset_pts;
      const bool mapped = m_pInputStream->GetIPosTime() == nullptr && m_timeline.HasJumps();
      if (mapped)
      {
        partOffset = m_timeline.At(targetPlayer).offset;
        time += DVD_TIME_TO_MSEC(partOffset);
      }

      CLog::Log(LOGDEBUG, "demuxer seek to: {:f}", time);
      if (m_pDemuxer && ((mapped && SeekPartBytes(targetPlayer, time, &start)) ||
                         m_pDemuxer->SeekTime(time, backward, &start)))
      {
        CLog::Log(LOGDEBUG, "demuxer seek to: {:f}, success", time);
        if(m_pSubtitleDemuxer)
        {
          if (!m_pSubtitleDemuxer->SeekTime(time, backward))
            CLog::Log(LOGDEBUG, "failed to seek subtitle demuxer: {:f}, success", time);
        }
        // dts after successful seek
        if (start == DVD_NOPTS_VALUE)
          start = DVD_MSEC_TO_TIME(time) - m_State.time_offset;

        // Hades: in the part asked for, and on the player's time (KODI::VIDEOPLAYER::TIMELINE_MAP)
        if (mapped)
          start = SeekIntoPart(targetPlayer, time, start, partOffset);

        m_State.dts = start;
        m_State.lastSeek = m_clock.GetAbsoluteClock();
        trace.landedMs = DVD_TIME_TO_MSEC(start);

        FlushBuffers(start, accurate, msg.GetSync());
      }
      else if (m_pDemuxer)
      {
        CLog::Log(LOGDEBUG, "VideoPlayer: seek failed or hit end of stream");
        // dts after successful seek
        if (start == DVD_NOPTS_VALUE)
          start = DVD_MSEC_TO_TIME(time) - m_State.time_offset;
        if (mapped) // (Hades: on the player's time, TIMELINE_MAP)
        {
          start -= partOffset;
          m_offset_pts = partOffset;
          OffsetReadAnew(); // (Hades)
        }

        m_State.dts = start;

        FlushBuffers(start, false, true);
        if (m_playSpeed != DVD_PLAYSPEED_PAUSE)
        {
          SetPlaySpeed(DVD_PLAYSPEED_NORMAL);
        }
      }

      // set flag to indicate we have finished a seeking request
      if(!msg.GetTrickPlay())
      {
        m_processInfo->SeekFinished(msg.GetOffset()); // (Hades: what the asker announced)
        // Hades: the stream is sought and the buffers flushed: the frames added from now on are
        // after the seek (CSeekTrace)
        trace.doneNs = SeekTraceNowNs();
        m_renderManager.SeekHandled(trace);
      }

      // dvd's will issue a HOP_CHANNEL that we need to skip
      if(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        m_dvd.state = DVDSTATE_SEEK;

      m_processInfo->SetStateSeeking(false);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SEEK_CHAPTER) &&
             m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK) == 0 &&
             m_messenger.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER) == 0)
    {
      DropSeekLeftOut("a seek to a chapter came after it"); // (Hades)
      m_processInfo->SeekFinished(0);
      SetCaching(CACHESTATE_FLUSH);

      CDVDMsgPlayerSeekChapter& msg(*std::static_pointer_cast<CDVDMsgPlayerSeekChapter>(pMsg));
      double start = DVD_NOPTS_VALUE;
      int64_t offset = 0;
      int newChapter{std::max(1, msg.GetChapter())};
      bool inCut{false};
      bool seekDone{false};
      const int64_t beforeSeek = GetTime();

      const auto FinishChapterSeek = [this, &offset, &start, &newChapter, &seekDone, beforeSeek]()
      {
        FlushBuffers(start, true, true);
        if (start != DVD_NOPTS_VALUE)
        {
          // a subtitle file is sought with the video, as a seek in time does: else it stays where
          // it was read to, without its subtitles after a jump back, and with the old ones of
          // the chapters jumped over decoded (and flashed) after a jump forward
          // (Hades: at the title's time of the picture, where a title tells it)
          if (m_pSubtitleDemuxer &&
              !m_pSubtitleDemuxer->SeekTime(DVD_TIME_TO_MSEC(SubtitleFileTimeOf(start)), true))
            CLog::Log(LOGDEBUG, "failed to seek the subtitle demuxer to chapter {}", newChapter);
          const int64_t targetTime{
              m_Edl.GetTimeWithoutCuts(std::chrono::milliseconds(DVD_TIME_TO_MSEC(start))).count()};
          offset = targetTime - beforeSeek;
        }
        m_callback.OnPlayBackSeekChapter(newChapter);
        m_processInfo->SeekFinished(offset);
        seekDone = true;
      };

      // newChapter is kept in "visible" chapter numbering throughout (as reported by
      // GetChapter()/GetChapterCount()); it is translated to the demuxer/inputstream's own
      // chapter numbering via ToRawChapter() only at the point of calling into them.
      if (m_pDemuxer)
      {
        const bool forward{newChapter > GetChapter()};
        std::chrono::milliseconds position{m_pDemuxer->GetChapterPos(ToRawChapter(newChapter))};
        const int chapterCount{GetChapterCount()};
        auto inEdit{m_Edl.InEdit(position)};
        inCut = inEdit && inEdit.value()->action == EDL::Action::CUT;
        if (inCut)
        {
          const int step{forward ? 1 : -1};
          while (inCut && ((forward && newChapter < chapterCount) || (!forward && newChapter > 1)))
          {
            newChapter += step;
            position = m_pDemuxer->GetChapterPos(ToRawChapter(newChapter));
            inEdit = m_Edl.InEdit(position);
            inCut = inEdit && inEdit.value()->action == EDL::Action::CUT;
          }
        }

        if (inCut && newChapter == 1)
        {
          // If the first chapter is in an edit, we can't seek to it, so just seek to the end of the edit
          if (m_pDemuxer->SeekTime(static_cast<double>(inEdit.value()->end.count()), true, &start))
            FinishChapterSeek();
        }
        else if (!inCut)
        {
          if (m_pDemuxer->SeekChapter(ToRawChapter(newChapter), &start))
            FinishChapterSeek();
        }
      }
      if (!inCut && !seekDone && m_pInputStream)
      {
        CDVDInputStream::IChapter* pChapter = m_pInputStream->GetIChapter();
        if (pChapter)
        {
          const int rawChapter{ToRawChapter(newChapter)};
          if (pChapter->SeekChapter(rawChapter))
          {
            // IChapter::SeekChapter() has no startpts out param, unlike the demuxer's
            // SeekChapter()/SeekTime(), so approximate the landed position with the
            // chapter's nominal (raw) start instead of leaving start/offset at 0.
            start =
                DVD_MSEC_TO_TIME(static_cast<double>(pChapter->GetChapterPos(rawChapter).count()));
            FinishChapterSeek();
          }
        }
      }
      m_chapterTarget.Landed(std::max(1, msg.GetChapter()), seekDone ? newChapter : 0,
                             std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count());
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_RESET))
    {
      m_CurrentAudio.stream = NULL;
      m_CurrentVideo.stream = NULL;
      m_CurrentSubtitle.stream = NULL;

      // we need to reset the demuxer, probably because the streams have changed
      if(m_pDemuxer)
        m_pDemuxer->Reset();
      if(m_pSubtitleDemuxer)
        m_pSubtitleDemuxer->Reset();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_AUDIOSTREAM))
    {
      auto pMsg2 = std::static_pointer_cast<CDVDMsgPlayerSetAudioStream>(pMsg);

      // The audio output is tried again; from scratch when it is the user who chose the stream.
      // A choice of RetryAudioOutput() that the events have overtaken (another file, a choice
      // of the user) is void.
      const bool retry = pMsg2->IsRetry();
      const bool voidRetry = retry && !m_audioOutputFailed;
      m_audioOutputFailed = false;
      if (!retry)
      {
        m_audioOutputNotified = false;
        m_audioRetries = 0;
      }

      SelectionStream& st =
          m_SelectionStreams.Get(StreamType::AUDIO, voidRetry ? -1 : pMsg2->GetStreamId());
      if(st.source != STREAM_SOURCE_NONE)
      {
        if(st.source == STREAM_SOURCE_NAV && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
          if(pStream->SetActiveAudioStream(st.id))
          {
            m_dvd.iSelectedAudioStream = -1;
            CloseStream(m_CurrentAudio, false, true); // (Hades: nextFollows)
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = (int)GetUpdatedTime();
            mode.backward = true;
            mode.accurate = true;
            mode.trickplay = true;
            mode.sync = true;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
        else if (!st.IsCurrent(m_CurrentAudio))
        {
          // Hades: (on a Blu-ray, the disc's choice gives way to this one, and the disc is told)
          TellDiscStreamChoice(StreamType::AUDIO, st.demuxerId, st.id, st.source, true);
          CloseStream(m_CurrentAudio, false, true); // (Hades: nextFollows)
          OpenStream(m_CurrentAudio, st.demuxerId, st.id, st.source);
          AdaptForcedSubtitles();

          CDVDMsgPlayerSeek::CMode mode;
          mode.time = (int)GetUpdatedTime();
          mode.backward = true;
          mode.accurate = true;
          mode.trickplay = true;
          mode.sync = true;
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_VIDEOSTREAM))
    {
      auto pMsg2 = std::static_pointer_cast<CDVDMsgPlayerSetVideoStream>(pMsg);

      SelectionStream& st = m_SelectionStreams.Get(StreamType::VIDEO, pMsg2->GetStreamId());
      if (st.source != STREAM_SOURCE_NONE)
      {
        if (st.source == STREAM_SOURCE_NAV && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
          if (pStream->SetAngle(st.id))
          {
            m_dvd.iSelectedVideoStream = st.id;

            CDVDMsgPlayerSeek::CMode mode;
            mode.time = (int)GetUpdatedTime();
            mode.backward = true;
            mode.accurate = true;
            mode.trickplay = true;
            mode.sync = true;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
        else if (!st.IsCurrent(m_CurrentVideo)
#ifdef HAVE_DVBRIDGE
                 // Hades: or the same stream, where the user chose another output for the video
                 // (the video settings of the player, PlayerControl(HadesDVOutput)): what its
                 // output is is decided where it opens (here, the decoder factory, the decoder),
                 // so it is opened again at the time it is at, as another video stream would be
                 || DVChoiceChanged()
#endif
        )
        {
          bool videoOnly = false;
#ifdef HAVE_DVBRIDGE
          if (st.IsCurrent(m_CurrentVideo))
          {
            CLog::Log(LOGINFO,
                      "DVBridge: the output chosen for this video is taken at {} ms: its video "
                      "stream is opened again",
                      static_cast<int64_t>(GetUpdatedTime()));
            // (a stream that the demuxer makes Dolby Vision from HDR10 or HDR10+ follows the
            // choice: CDVDDemuxFFmpeg::DVOutputChoiceChanged())
            if (m_pDemuxer)
              m_pDemuxer->DVOutputChoiceChanged();
            // Hades: the video stream alone, the audio left playing (VideoOnlyReopen.h); where
            // that cannot be, the accurate seek of the whole player below, as before
            videoOnly = ReopenVideoOnly(st);
          }
#endif
          if (!videoOnly)
          {
            CloseStream(m_CurrentVideo, false);
            OpenStream(m_CurrentVideo, st.demuxerId, st.id, st.source);
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = (int)GetUpdatedTime();
            mode.backward = true;
            mode.accurate = true;
            mode.trickplay = true;
            mode.sync = true;
            m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
          }
        }
      }
    }
    // Hades: the picture goes to another display
    else if (pMsg->IsType(CDVDMsg::PLAYER_LEAVE_DISPLAY))
    {
      WaitForDisplay();
      if (m_bAbortRequest)
        return;
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_SUBTITLESTREAM))
    {
      auto pMsg2 = std::static_pointer_cast<CDVDMsgPlayerSetSubtitleStream>(pMsg);
      if (pMsg2->m_playback != m_SelectionStreams.Playback())
        continue;

      // Keep a numeric request made before the list was available. Once a
      // track was shown, only that track may satisfy the request.
      int index = pMsg2->m_id;
      if (pMsg2->m_source != STREAM_SOURCE_NONE)
      {
        index = m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, pMsg2->m_source,
                                               pMsg2->m_demuxerId, pMsg2->m_id);
        if (index < 0)
          continue;
      }
      // Hades: the stream the user chooses is the one chosen, none stands in for it
      ForgetForcedStandIn();

      SelectionStream& st = m_SelectionStreams.Get(StreamType::SUBTITLE, index);
      if(st.source != STREAM_SOURCE_NONE)
      {
        if(st.source == STREAM_SOURCE_NAV && m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
          if(pStream->SetActiveSubtitleStream(st.id))
          {
            m_dvd.iSelectedSPUStream = -1;
            CloseStream(m_CurrentSubtitle, false);
          }
        }
        else if (!st.IsCurrent(m_CurrentSubtitle) || m_CurrentSubtitle.demuxDisabled)
        {
          // Hades: (on a Blu-ray, the disc's choice gives way to this one, and the disc is told)
          TellDiscStreamChoice(StreamType::SUBTITLE, st.demuxerId, st.id, st.source,
                               m_VideoPlayerVideo->IsSubtitleEnabled());
          // a stream disabled in the demuxer is only enabled again by a reopen
          ReopenSubtitleStream(st);
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_SUBTITLESTREAM_VISIBLE))
    {
      bool isVisible = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;

      // Hades: shown again, the stream chosen comes back in place of the one read for the forced
      // objects of its pictures (ReadForcedInAudioLanguage())
      if (isVisible)
        EndForcedStandIn();

      const auto& ss = m_SelectionStreams.Get(StreamType::SUBTITLE, GetSubtitle());
      const auto& as = m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream());

      // Image type subtitles (e.g. VOBSUB), ensure to have the stream opened to read overlays
      if (isVisible && StreamUtils::IsCodecSupportForcedOverlay(ss.codecId) &&
          m_CurrentSubtitle.id == -1)
      {
        SetSubtitle(GetSubtitle());
      }
      // A stream disabled in the demuxer when it was hidden is only enabled again by a reopen,
      // done right away so that a stream selection queued after this message still wins
      else if (isVisible && m_CurrentSubtitle.demuxDisabled)
      {
        ReopenSubtitleStream(ss);
      }

      // SetEnableStream only if not visible, when visible OpenStream already implied that stream is enabled
      if (!isVisible)
        SetEnableStream(m_CurrentSubtitle, false);

      SetSubtitleVisibleInternal(isVisible);

      // Hades: (on a Blu-ray, the disc is told whether the subtitles show, with their stream)
      if (m_CurrentSubtitle.id >= 0)
        TellDiscStreamChoice(StreamType::SUBTITLE, m_CurrentSubtitle.demuxerId,
                             m_CurrentSubtitle.id, m_CurrentSubtitle.source, isVisible);

      // Hades: hidden, the picture stream in the language of the audio is read in place of the one
      // chosen, for the forced objects of its pictures (ForcedSubtitleStandIn.h); where one stands
      // in already, it stays; where there is none, Kodi's rule below
      const SelectionStream chosen{ss};
      const bool forcedRead{!isVisible && (m_subtitleStandInFor.source != STREAM_SOURCE_NONE ||
                                           ReadForcedInAudioLanguage(chosen))};

      // Image type subtitles (e.g. VOBSUB) can support "forced" flag on overlays (images)
      // so you need to keep the stream open to parse "forced" flag on each image
      // since we leave the stream open by default, it is necessary to close it
      // if the language does not match the preferences.
      if (!forcedRead && !isVisible && StreamUtils::IsCodecSupportForcedOverlay(chosen.codecId) &&
          !chosen.language.Matches(as.language))
      {
        KeepHiddenChoice(chosen);
        CloseStream(m_CurrentSubtitle, false);
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_PROGRAM))
    {
      auto msg = std::static_pointer_cast<CDVDMsgInt>(pMsg);
      if (m_pDemuxer)
      {
        m_pDemuxer->SetProgram(msg->m_value);
        FlushBuffers(DVD_NOPTS_VALUE, false, true);
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_STATE))
    {
      DropSeekLeftOut("a saved state is gone back to"); // (Hades)
      SetCaching(CACHESTATE_FLUSH);

      auto pMsgPlayerSetState = std::static_pointer_cast<CDVDMsgPlayerSetState>(pMsg);

      // Hades: the state of a bookmark names the edition its time was saved with; the seek that
      // follows it (CGUIDialogVideoBookmarks::GotoBookmark()) is placed in the file with it
      // (a bookmark saved while no edition played has no state: for a file with editions to
      // choose from, that is the file as it is stored, EditionSavedPosition())
      if (!std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream) && m_editionFile &&
          MKV_EDITIONS::SavedOfState(pMsgPlayerSetState->GetState()))
        m_seekStateTag = pMsgPlayerSetState->GetState();

      if (std::shared_ptr<CDVDInputStream::IMenus> ptr = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream))
      {
        if(ptr->SetState(pMsgPlayerSetState->GetState()))
        {
          m_dvd.state = DVDSTATE_NORMAL;
          m_dvd.iDVDStillStartTime = {};
          m_dvd.iDVDStillTime = 0ms;
        }
      }

      m_processInfo->SeekFinished(0);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH))
    {
      DropSeekLeftOut("the streams were flushed"); // (Hades)
      // a Blu-ray playlist stop handled by NextStream() is queued before the streams are closed
      if (m_CurrentAudio.id >= 0 || m_CurrentVideo.id >= 0)
        FlushBuffers(DVD_NOPTS_VALUE, true, true);
      else
        m_VideoPlayerSubtitle->Flush();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      const auto msg = std::static_pointer_cast<CDVDMsgPlayerSetSpeed>(pMsg);
      const int speed = msg->GetSpeed();

      // Hades: a step kept for when the video is in sync is not made after a pause or at another
      // speed (CSeekLeftOut)
      if (speed != DVD_PLAYSPEED_NORMAL)
        DropSeekLeftOut(speed == DVD_PLAYSPEED_PAUSE ? "playback was paused"
                                                     : "the playback speed changed");

      // correct our current clock, as it would start going wrong otherwise
      if (m_State.timestamp > 0)
      {
        double offset;
        offset = m_clock.GetAbsoluteClock() - m_State.timestamp;
        offset *= m_playSpeed / DVD_PLAYSPEED_NORMAL;
        offset = DVD_TIME_TO_MSEC(offset);
        if (offset > 1000)
          offset = 1000;
        if (offset < -1000)
          offset = -1000;
        m_State.time += offset;
        m_State.timestamp = m_clock.GetAbsoluteClock();
        m_stateClock = GetCaughtUpClock();
      }

      const SpeedChangeNotifications notifications =
          GetSpeedChangeNotifications(m_playSpeed, speed, msg->IsTempo());

      if (notifications.resumed)
        m_callback.OnPlayBackResumed();

      if (notifications.speedChanged)
      {
        m_callback.OnPlayBackSpeedChanged(speed / DVD_PLAYSPEED_NORMAL);
        m_processInfo->SeekFinished(0);
      }

      if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER) && speed != m_playSpeed)
      {
        std::shared_ptr<CInputStreamPVRBase> pvrinputstream = std::static_pointer_cast<CInputStreamPVRBase>(m_pInputStream);
        pvrinputstream->Pause(speed == 0);
      }

      const bool isTempoSpeed = msg->IsTempo();
      assert(!(isTempoSpeed &&
               !m_processInfo->IsTempoAllowed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL)));

      const bool wasFFRW =
          (m_playSpeed != DVD_PLAYSPEED_NORMAL && m_playSpeed != DVD_PLAYSPEED_PAUSE &&
           !m_processInfo->IsTempoAllowed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL));

      // Seek when returning to normal 1.0x, tempo play or pause from FF/RW
      // back from RW: clock is not in sync with current pts
      // back from FF: fill the empty audio queue to avoid no audio
      // back to pause: realign the clock so frames buffered while paused are held
      if ((speed == DVD_PLAYSPEED_NORMAL || speed == DVD_PLAYSPEED_PAUSE || isTempoSpeed) &&
          wasFFRW)
      {
        double iTime = m_VideoPlayerVideo->GetCurrentPts();
        if (iTime == DVD_NOPTS_VALUE)
          iTime = m_clock.GetClock();
        iTime = (iTime + m_State.time_offset) / 1000;

        CDVDMsgPlayerSeek::CMode mode;
        mode.time = iTime;
        // Hades: a pause holds the picture on screen: read from the keyframe before it. Forward,
        // the seek lands on the next one, seconds after the picture that was paused at. Play goes on
        // from the picture on screen too, where the wait for it is short (GoesOnFromPicture())
        mode.backward = m_playSpeed < 0 || speed == DVD_PLAYSPEED_PAUSE || GoesOnFromPicture();
        mode.accurate = true;
        mode.trickplay = true;
        mode.sync = true;
        mode.restore = false;
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
      }

      if (isTempoSpeed)
        m_processInfo->SetTempo(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL);
      else
        m_processInfo->SetSpeed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL);

      m_processInfo->SetFrameAdvance(false);

      m_playSpeed = speed;

      m_caching = CACHESTATE_DONE;
      AlignResume(speed); // (Hades)
      m_clock.SetSpeed(speed);
      m_VideoPlayerAudio->SetSpeed(speed);
      m_VideoPlayerVideo->SetSpeed(speed);
      m_streamPlayerSpeed = speed;
      if (m_discPip) // (Hades)
        m_discPip->SetSpeed(speed, isTempoSpeed);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_FRAME_ADVANCE))
    {
      if (m_playSpeed == DVD_PLAYSPEED_PAUSE)
      {
        int frames = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;
        double time = DVD_TIME_BASE / static_cast<double>(m_processInfo->GetVideoFps()) * frames;
        m_processInfo->SetFrameAdvance(true);
        m_clock.Advance(time);
      }
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_GUI_ACTION))
      OnAction(std::static_pointer_cast<CDVDMsgType<CAction>>(pMsg)->m_value);
    else if (pMsg->IsType(CDVDMsg::PLAYER_STARTED))
    {
      SStartMsg& msg = std::static_pointer_cast<CDVDMsgType<SStartMsg>>(pMsg)->m_value;
      if (msg.player == VideoPlayer_AUDIO)
      {
        m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
        m_CurrentAudio.cachetime = msg.cachetime;
        m_CurrentAudio.cachetotal = msg.cachetotal;
        m_CurrentAudio.starttime = msg.timestamp;
      }
      if (msg.player == VideoPlayer_VIDEO)
      {
        m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
        m_CurrentVideo.cachetime = msg.cachetime;
        m_CurrentVideo.cachetotal = msg.cachetotal;
        m_CurrentVideo.starttime = msg.timestamp;
        m_CurrentVideo.starttimePending = msg.timestampPending;
      }
      CLog::Log(LOGDEBUG, "CVideoPlayer::HandleMessages - player started {}", msg.player);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_AUDIO_OUTPUT_FAILED))
    {
      // The audio engine has no sink for the audio stream, and has not had one for a while:
      // nothing of the stream can be played (the audio player drops its frames meanwhile).
      if (m_CurrentAudio.id >= 0 && m_CurrentVideo.id < 0)
      {
        // nothing else to play: end as when a file cannot be played
        CLog::Log(LOGERROR, "CVideoPlayer - no audio output and no video: playback ends");
        m_error = true;
        m_bAbortRequest = true;
      }
      else if (m_CurrentAudio.id >= 0)
      {
        CLog::Log(LOGWARNING, "CVideoPlayer - no audio output: the audio stream is closed and "
                              "the video plays without sound");
        m_audioOutputFailed = true;
        m_audioFailedSource = m_CurrentAudio.source;
        m_audioFailedDemuxerId = m_CurrentAudio.demuxerId;
        m_audioFailedId = m_CurrentAudio.id;
        // An engine that had accepted the stream has a sink for its own sounds but none for
        // this stream (another device, a format that the sink refuses): choosing it again would
        // only interrupt the film. An engine that had no sink at all may get one (the TV or the
        // receiver is switched on, a cable is plugged in): RetryAudioOutput() waits for that.
        m_audioRetryArmed = !std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value &&
                            m_audioRetries < MAX_AUDIO_RETRIES;
        m_audioRetryTimer.Set(2s);
        CloseStream(m_CurrentAudio, false);
        m_processInfo->ResetAudioCodecInfo();
        UpdateHasVideoAudio();
        // a live stream was slowed down for the empty audio queue
        m_clock.SetSpeedAdjust(0);
        if (!m_audioOutputNotified)
        {
          m_audioOutputNotified = true;
          CGUIDialogKaiToast::QueueNotification(
              CGUIDialogKaiToast::Warning,
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(292),
              CGUIUtils::GetHadesString(59996, 51692), 15000);
        }
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REPORT_STATE))
    {
      SStateMsg& msg = std::static_pointer_cast<CDVDMsgType<SStateMsg>>(pMsg)->m_value;
      if (msg.player == VideoPlayer_AUDIO)
      {
        m_CurrentAudio.syncState = msg.syncState;
      }
      if (msg.player == VideoPlayer_VIDEO)
      {
        m_CurrentVideo.syncState = msg.syncState;
      }
      CLog::Log(LOGDEBUG, "CVideoPlayer::HandleMessages - player {} reported state: {}", msg.player,
                msg.syncState);
    }
    else if (pMsg->IsType(CDVDMsg::SUBTITLE_ADDFILE))
    {
      int id = AddSubtitleFile(std::static_pointer_cast<CDVDMsgType<std::string>>(pMsg)->m_value);
      if (id >= 0)
      {
        SetSubtitle(id);
        SetSubtitleVisibleInternal(true);
      }
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg)->Wait(100ms, SYNCSOURCE_PLAYER))
        CLog::Log(LOGDEBUG, "CVideoPlayer - CDVDMsg::GENERAL_SYNCHRONIZE");
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_AVCHANGE))
    {
      CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
      CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
      CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
      IPlayerCallback *cb = &m_callback;
      m_outboundEvents->Submit([=]() {
        cb->OnAVChange();
      });
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_ABORT))
    {
      CLog::Log(LOGDEBUG, "CVideoPlayer - CDVDMsg::PLAYER_ABORT");
      m_bAbortRequest = true;
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SET_UPDATE_STREAM_DETAILS))
      m_updateStreamDetails = true;
  }
}

void CVideoPlayer::SetCaching(ECacheState state)
{
  // Hades: a buffering ends, or a seek begins another one (SourceRate.h)
  if (state == CACHESTATE_FLUSH || (m_caching == CACHESTATE_FULL && state != CACHESTATE_FULL))
    WatchBuffering(true);

  if(state == CACHESTATE_FLUSH)
  {
    CacheInfo cache = GetCachingTimes();
    if (cache.valid)
      state = CACHESTATE_FULL;
    else
      state = CACHESTATE_INIT;
  }

  if(m_caching == state)
    return;

  CLog::Log(LOGDEBUG, "CVideoPlayer::SetCaching - caching state {}", state);
  if (state == CACHESTATE_FULL ||
      state == CACHESTATE_INIT)
  {
    m_clock.SetSpeed(DVD_PLAYSPEED_PAUSE);

    m_VideoPlayerAudio->SetSpeed(DVD_PLAYSPEED_PAUSE);
    m_VideoPlayerVideo->SetSpeed(DVD_PLAYSPEED_PAUSE);
    m_streamPlayerSpeed = DVD_PLAYSPEED_PAUSE;

    m_cachingTimer.Set(5000ms);
  }

  if (state == CACHESTATE_PLAY ||
     (state == CACHESTATE_DONE && m_caching != CACHESTATE_PLAY))
  {
    AlignResume(m_playSpeed); // (Hades)
    m_clock.SetSpeed(m_playSpeed);
    m_VideoPlayerAudio->SetSpeed(m_playSpeed);
    m_VideoPlayerVideo->SetSpeed(m_playSpeed);
    m_streamPlayerSpeed = m_playSpeed;
  }
  m_caching = state;

  m_clock.SetSpeedAdjust(0);
}

CVideoPlayer::SpeedChangeNotifications CVideoPlayer::GetSpeedChangeNotifications(int previousSpeed,
                                                                                 int newSpeed,
                                                                                 bool isTempo)
{
  SpeedChangeNotifications notifications;

  const bool wasPaused = (previousSpeed == DVD_PLAYSPEED_PAUSE);
  const bool unpausedToNormal = wasPaused && (newSpeed == DVD_PLAYSPEED_NORMAL || isTempo);

  if (wasPaused && newSpeed != DVD_PLAYSPEED_PAUSE && !unpausedToNormal)
    notifications.resumed = true;

  if (newSpeed != DVD_PLAYSPEED_PAUSE && newSpeed != previousSpeed && !unpausedToNormal)
    notifications.speedChanged = true;

  return notifications;
}

void CVideoPlayer::SetPlaySpeed(int speed)
{
  if (IsPlaying())
  {
    CDVDMsgPlayerSetSpeed::SpeedParams params = { speed, false };
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSetSpeed>(params));
  }
  else
  {
    m_playSpeed = speed;
    m_streamPlayerSpeed = speed;
  }
}

bool CVideoPlayer::CanPause() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.canpause;
}

void CVideoPlayer::Pause()
{
  // toggle between pause and normal speed
  if (m_processInfo->GetNewSpeed() == 0)
  {
    SetSpeed(1);
  }
  else
  {
    SetSpeed(0);
  }
}

void CVideoPlayer::SignalStreamsReady()
{
  // Activate the fullscreen-video skin now that streams are ready, so
  // video frames will fully paint the swap chain from the first frame
  // the skin is visible.
  if (m_playerOptions.fullscreen)
  {
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
  }

  IPlayerCallback *cb = &m_callback;
  CFileItem fileItem = m_item;
  const unsigned int openId = m_playerOptions.openId; // (Hades)
  m_outboundEvents->Submit([=]() { cb->OnAVStartedOf(openId, fileItem); });
  m_State.streamsReady = true;
}

bool CVideoPlayer::DiscStillWait()
{
#if defined(HAVE_LIBBLURAY)
  if (const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream))
    return bluray->IsBdjStill();
#endif
  return false;
}

bool CVideoPlayer::SkipStillAtDeadline()
{
  // stills will be skipped
  const auto pStream = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);
  if (!pStream || m_dvd.state != DVDSTATE_STILL || m_dvd.iDVDStillTime <= 0ms)
    return false;
  const auto now = std::chrono::steady_clock::now();
  const auto duration = now - m_dvd.iDVDStillStartTime;
  if (duration < m_dvd.iDVDStillTime)
    return false;
  m_dvd.iDVDStillTime = 0ms;
  m_dvd.iDVDStillStartTime = {};
  m_dvd.state = DVDSTATE_NORMAL;
  pStream->SkipStill();
  return true;
}

int CVideoPlayer::DiscWaitState(bool drain)
{
#if defined(HAVE_LIBBLURAY)
  if (const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream))
    return bluray->GetBdjWaitState(drain);
#endif
  return 0;
}

void CVideoPlayer::CheckMenuOnlyStart(bool noPlaylist)
{
  // Playback start is announced when the streams sync. A disc screen with no playlist has no
  // streams, and a player shows it over black: once the disc has put menu graphics up, and
  // kept them up with no playlist for a while (most BD-J discs draw something, a logo, before
  // their first playlist), the start is announced, so the busy dialog lets the remote go and
  // the fullscreen video window shows the screen.
  constexpr auto MENU_ONLY_GRACE = 3s;

  bool candidate = !m_State.streamsReady && noPlaylist && m_CurrentVideo.id < 0 &&
                   m_CurrentAudio.id < 0;
#if defined(HAVE_LIBBLURAY)
  const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
  candidate = candidate && bluray && bluray->HasOverlayGraphics();
#else
  candidate = false;
#endif
  if (!candidate)
  {
    m_menuOnlyCandidateSince = {};
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (m_menuOnlyCandidateSince == std::chrono::steady_clock::time_point{})
    m_menuOnlyCandidateSince = now;
  if (now - m_menuOnlyCandidateSince < MENU_ONLY_GRACE)
    return;

  CLog::Log(LOGINFO, "VideoPlayer: the disc shows a screen with no playlist, playback starts "
                     "on it");
  m_discMenuOnly = true;
  SetCaching(CACHESTATE_DONE);
  SignalStreamsReady();
}

void CVideoPlayer::ReleaseBdjPresented(bool waitingInRead)
{
#if defined(HAVE_LIBBLURAY)
  if (m_bdjStamps.empty() && !waitingInRead)
    return;
  const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
  if (!bluray)
  {
    m_bdjStamps.clear();
    return;
  }

  // paused or filling the buffers, the picture does not move: a read waiting for the BD-J
  // application must not stay there, so it gets everything, as without presentation timing
  if (waitingInRead && (m_playSpeed == DVD_PLAYSPEED_PAUSE || m_caching != CACHESTATE_DONE))
  {
    ReleaseAllBdjPresented();
    return;
  }

  // due: no time stamped (applies at once, as before), the clock has got there, or a stamp
  // further ahead than any buffer can hold (another timeline: a jump the player has not seen)
  const double clock = m_clock.GetClock();
  const double stale = DVD_SEC_TO_TIME(m_messageQueueTimeSize + 4.0);
  uint32_t upto = 0;
  bool any = false;
  while (!m_bdjStamps.empty())
  {
    const SBdjStamp& stamp = m_bdjStamps.front();
    if (stamp.pts != DVD_NOPTS_VALUE && stamp.pts > clock && stamp.pts - clock < stale)
      break;
    upto = stamp.seq;
    any = true;
    m_bdjStamps.pop_front();
  }
  if (any)
    bluray->ReleaseBdjEvents(upto);
#endif
}

void CVideoPlayer::ReleaseAllBdjPresented()
{
  m_bdjStamps.clear();
#if defined(HAVE_LIBBLURAY)
  if (const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream))
    bluray->ReleaseAllBdjEvents();
#endif
}

bool CVideoPlayer::HasVideo() const
{
  // Hades: a BD-J screen with no playlist is shown by the fullscreen video window too
  return m_HasVideo || m_discMenuOnly;
}

bool CVideoPlayer::HasAudio() const
{
  return m_HasAudio;
}

bool CVideoPlayer::HasRDS() const
{
  return m_CurrentRadioRDS.id >= 0;
}

bool CVideoPlayer::HasID3() const
{
  return m_CurrentAudioID3.id >= 0;
}

bool CVideoPlayer::IsPassthrough() const
{
  return m_VideoPlayerAudio->IsPassthrough();
}

bool CVideoPlayer::CanSeek() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.canseek;
}

void CVideoPlayer::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  const SeekStep step = bLargeStep ? SeekStep::LARGE : SeekStep::NORMAL;
  SeekToNearestTarget(bPlus ? Direction::FORWARD : Direction::BACKWARD, step,
                      step == SeekStep::LARGE && bChapterOverride, false);
}

void CVideoPlayer::SeekChapterOrSceneOrBigStep(Direction direction)
{
  SeekToNearestTarget(direction, SeekStep::LARGE, true, true);
}

void CVideoPlayer::SeekToNearestTarget(Direction direction,
                                       SeekStep step,
                                       bool includeChapters,
                                       bool includeScenes)
{
  if (!m_State.canseek)
    return;

  const int64_t time = GetTime();

  std::vector<SeekCandidate> candidates;
  if (includeChapters)
  {
    if (auto candidate = GetChapterSeekCandidate(time, direction); candidate.has_value())
      candidates.push_back(std::move(*candidate));
    if (auto candidate = GetBookmarkSeekCandidate(time, direction); candidate.has_value())
      candidates.push_back(std::move(*candidate));
  }
  if (includeScenes)
  {
    if (auto candidate = GetSceneSeekCandidate(time, direction); candidate.has_value())
      candidates.push_back(std::move(*candidate));
  }

  if (!candidates.empty())
  {
    auto bestCandidateIt = std::ranges::min_element(candidates, std::less<>{},
                                                    [time](const CVideoPlayer::SeekCandidate& c)
                                                    { return std::abs(c.targetTime - time); });
    if (bestCandidateIt != candidates.end())
    {
      bestCandidateIt->action();
      return;
    }
  }

  if (auto candidate = GetTimeOrPercentSeekCandidate(time, direction, step); candidate.has_value())
    candidate->action();
}

void CVideoPlayer::ExecuteTimeSeek(int64_t target, Direction direction, bool accurate)
{
  const int64_t time = GetTime();
  CDVDMsgPlayerSeek::CMode mode;
  mode.time = target;
  mode.backward = direction == Direction::BACKWARD;
  mode.accurate = accurate;
  mode.restore = true;
  mode.trickplay = false;
  mode.sync = true;
  PutSeek(mode, static_cast<double>(std::max<int64_t>(target, 0)),
          std::max<int64_t>(target, 0) - time); // (Hades)
  if (target < 0)
    target = 0;
  m_callback.OnPlayBackSeek(target, target - time);
}

int64_t CVideoPlayer::CalcTimeOrPercentSeekTarget(int64_t time,
                                                  int64_t maxTime,
                                                  Direction direction,
                                                  SeekStep step)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();

  if (advancedSettings == nullptr)
    return time;

  // Calculate a time based jump
  auto fnTimeDelta = [&advancedSettings, step, direction]()
  {
    int64_t delta = 0;
    if (step == SeekStep::LARGE)
      delta = direction == Direction::FORWARD ? advancedSettings->m_videoTimeSeekForwardBig
                                              : advancedSettings->m_videoTimeSeekBackwardBig;
    else
      delta = direction == Direction::FORWARD ? advancedSettings->m_videoTimeSeekForward
                                              : advancedSettings->m_videoTimeSeekBackward;
    return delta * 1000;
  };

  // Calculate a percentage based jump
  auto fnPercentDelta = [&advancedSettings, step, direction, maxTime]()
  {
    int percent = 0;
    if (step == SeekStep::LARGE)
      percent = direction == Direction::FORWARD ? advancedSettings->m_videoPercentSeekForwardBig
                                                : advancedSettings->m_videoPercentSeekBackwardBig;
    else
      percent = direction == Direction::FORWARD ? advancedSettings->m_videoPercentSeekForward
                                                : advancedSettings->m_videoPercentSeekBackward;
    return maxTime * percent / 100;
  };

  int64_t delta = 0;

  if (!advancedSettings->m_videoSmoothPercentToTimeSeeking &&
      advancedSettings->m_videoUseTimeSeeking &&
      maxTime > 2000 * advancedSettings->m_videoTimeSeekForwardBig)
  {
    delta = fnTimeDelta();
  }
  else if (!advancedSettings->m_videoSmoothPercentToTimeSeeking)
  {
    delta = fnPercentDelta();
  }
  else
  {
    const int64_t percentDelta = fnPercentDelta();
    const int64_t timeDelta = fnTimeDelta();

    delta = direction == Direction::FORWARD ? std::min(percentDelta, timeDelta)
                                            : std::max(percentDelta, timeDelta);
  }

  return time + delta;
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetTimeOrPercentSeekCandidate(
    int64_t time, Direction direction, SeekStep step)
{
  const int64_t target =
      CalcTimeOrPercentSeekTarget(time, m_processInfo->GetMaxTime(), direction, step);

  return SeekCandidate{target, [this, target, time, direction]()
                       {
                         if (g_application.CurrentFileItem().IsStack() &&
                             (target > m_processInfo->GetMaxTime() || target < 0))
                         {
                           g_application.SeekTime((target - time) * 0.001 +
                                                  g_application.GetTime());
                           return;
                         }
                         ExecuteTimeSeek(target, direction, false);
                       }};
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetChapterSeekCandidate(
    int64_t time, Direction direction)
{
  const int chapter = GetChapter();

  const bool hasValidChapters = GetChapterCount() > 1 && chapter > 0;
  if (!hasValidChapters)
    return std::nullopt;

  // (Hades: from the chapter asked for while a step to it is under way, m_chapterTarget)
  const int targetChapter = direction == Direction::BACKWARD ? PreviousChapterOfStep()
                                                             : m_chapterTarget.From(chapter) + 1;
  const std::optional<std::chrono::milliseconds> tsChapter = GetChapterPosMs(targetChapter);

  if (!tsChapter.has_value())
    return std::nullopt;

  const int64_t chapterTime = tsChapter.value().count();
  return SeekCandidate{chapterTime, [this, targetChapter]() { SeekChapter(targetChapter); }};
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetBookmarkSeekCandidate(
    int64_t time, Direction direction)
{
  if (!HasBookmarks())
    return std::nullopt;

  const std::chrono::milliseconds ts{time};
  const std::optional<std::chrono::milliseconds> tsBookmark =
      direction == Direction::BACKWARD ? GetBookmarkPos(GetPreviousBookmark(ts))
                                       : GetBookmarkPos(GetNextBookmark(ts));
  if (!tsBookmark.has_value())
    return std::nullopt;

  const int64_t bookmarkTime = tsBookmark.value().count();
  return SeekCandidate{bookmarkTime, [this, bookmarkTime, direction]()
                       { ExecuteTimeSeek(bookmarkTime, direction, true); }};
}

std::optional<CVideoPlayer::SeekCandidate> CVideoPlayer::GetSceneSeekCandidate(int64_t time,
                                                                               Direction direction)
{
  if (!m_Edl.HasSceneMarker())
    return std::nullopt;

  /*
   * There is a 5 second grace period applied when seeking for scenes backwards. If there is no
   * grace period applied it is impossible to go backwards past a scene marker.
   * Forwards, a 1 second grace period is needed because the time reported right after the
   * inaccurate seek to a scene marker is slightly before it, which would select it again.
   */
  auto clock = std::chrono::milliseconds(time);
  if (direction == Direction::BACKWARD && clock > 5s) // 5 seconds
    clock -= 5s;
  else if (direction == Direction::FORWARD)
    clock += 1s;

  const std::optional<std::chrono::milliseconds> sceneMarker =
      m_Edl.GetNextSceneMarker(direction, clock);
  if (!sceneMarker)
    return std::nullopt;

  // Scene markers are raw times, the other candidates are compared without cuts.
  const int64_t sceneTime = sceneMarker.value().count();
  return SeekCandidate{m_Edl.GetTimeWithoutCuts(sceneMarker.value()).count(),
                       [this, sceneTime, direction]()
                       {
                         /*
                          * Seeking is flushed and inaccurate, just like Seek()
                          */
                         CDVDMsgPlayerSeek::CMode mode;
                         mode.time = sceneTime;
                         mode.backward = direction == Direction::BACKWARD;
                         mode.accurate = false;
                         mode.restore = false;
                         mode.trickplay = false;
                         mode.sync = true;

                         m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode));
                         SynchronizeDemuxer();
                       }};
}

bool CVideoPlayer::SeekScene(Direction seekDirection)
{
  const std::optional<SeekCandidate> candidate = GetSceneSeekCandidate(GetTime(), seekDirection);
  if (!candidate)
    return false;

  candidate->action();
  return true;
}

void CVideoPlayer::GetGeneralInfo(std::string& strGeneralInfo)
{
  if (!m_bStop)
  {
    double apts = m_VideoPlayerAudio->GetCurrentPts();
    double vpts = m_VideoPlayerVideo->GetCurrentPts();
    double dDiff = 0;

    if (apts != DVD_NOPTS_VALUE && vpts != DVD_NOPTS_VALUE)
      dDiff = (apts - vpts) / DVD_TIME_BASE;

    std::string strBuf;
    std::unique_lock lock(m_StateSection);
    if (m_State.cache_bytes >= 0)
    {
      strBuf += StringUtils::Format("forward: {} / {:2.0f}% / {:6.3f}s / {:.3f}%",
                                    StringUtils::SizeToString(m_State.cache_bytes),
                                    m_State.cache_level * 100.0, m_State.cache_time,
                                    m_State.cache_offset * 100.0);
    }

    strGeneralInfo = StringUtils::Format("Player: a/v:{: 6.3f}, {}", dDiff, strBuf);
  }
}

void CVideoPlayer::SeekPercentage(float iPercent)
{
  int64_t iTotalTime = m_processInfo->GetMaxTime();

  if (!iTotalTime)
    return;

  SeekTime((int64_t)(iTotalTime * iPercent / 100));
}

float CVideoPlayer::GetPercentage()
{
  int64_t iTotalTime = m_processInfo->GetMaxTime();

  if (!iTotalTime)
    return 0.0f;

  return GetTime() * 100 / (float)iTotalTime;
}

float CVideoPlayer::GetCachePercentage() const
{
  std::unique_lock lock(m_StateSection);
  return (float) (m_State.cache_offset * 100); // NOTE: Percentage returned is relative
}

void CVideoPlayer::SetAVDelay(float fValue)
{
  m_processInfo->GetVideoSettingsLocked().SetAudioDelay(fValue);
  m_renderManager.SetDelay(static_cast<int>(fValue * 1000.0f));
}

float CVideoPlayer::GetAVDelay()
{
  return static_cast<float>(m_renderManager.GetDelay()) / 1000.0f;
}

void CVideoPlayer::SetSubTitleDelay(float fValue)
{
  m_processInfo->GetVideoSettingsLocked().SetSubtitleDelay(fValue);
  m_VideoPlayerVideo->SetSubtitleDelay(static_cast<double>(-fValue) * DVD_TIME_BASE);
}

float CVideoPlayer::GetSubTitleDelay()
{
  return (float) -m_VideoPlayerVideo->GetSubtitleDelay() / DVD_TIME_BASE;
}

bool CVideoPlayer::GetSubtitleVisible() const
{
  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);
    return pStream->IsSubtitleStreamEnabled();
  }

  return m_VideoPlayerVideo->IsSubtitleEnabled();
}

void CVideoPlayer::SetSubtitleVisible(bool bVisible)
{
  m_messenger.Put(
      std::make_shared<CDVDMsgBool>(CDVDMsg::PLAYER_SET_SUBTITLESTREAM_VISIBLE, bVisible));
  m_processInfo->GetVideoSettingsLocked().SetSubtitleVisible(bVisible);
  CVariant data;
  data["player"]["playerid"] = PlaylistTypeHint();
  data["property"]["subtitleenabled"] = bVisible;
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnPropertyChanged",
                                                     data);
}

void CVideoPlayer::SetEnableStream(CCurrentStream& current, bool isEnabled)
{
  // Guard against stale stream IDs reaching the demuxer after a stream
  // change. CloseStream() calls this method with stream identification coming
  // from m_Current* members that may belong to a previous demuxer session.
  // m_SelectionStreams mirrors the current demuxer's state, so a stale stream
  // from a prior session won't be found and EnableStream() won't be called.
  if (m_pDemuxer && STREAM_SOURCE_MASK(current.source) == STREAM_SOURCE_DEMUX &&
      m_SelectionStreams.Contains(current.type, current.source, current.demuxerId, current.id))
  {
    // Only a demuxer that really supports it stops delivering a disabled stream. Others
    // (e.g. ffmpeg) ignore the request and keep delivering, so there is nothing to reopen later.
    if (m_pDemuxer->EnableStream(current.demuxerId, current.id, isEnabled))
      current.demuxDisabled = !isEnabled;
  }
}

void CVideoPlayer::SetSubtitleVisibleInternal(bool bVisible)
{
  m_VideoPlayerVideo->EnableSubtitle(bVisible);

  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
    std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream)->EnableSubtitleStream(bVisible);

  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();
}

void CVideoPlayer::ReopenSubtitleStream(const SelectionStream& stream)
{
  CloseStream(m_CurrentSubtitle, false);
  const bool opened{OpenStream(m_CurrentSubtitle, stream.demuxerId, stream.id, stream.source)};

  // A bookmark's saved edition belongs to its seek. Its state may
  // already have left the queue by the time the subtitle track opens.
  if (!opened || STREAM_SOURCE_MASK(stream.source) != STREAM_SOURCE_DEMUX || m_seekStateTag ||
      m_messenger.HasPendingSeek())
    return;

  // Prefer the packets already read, then a demuxer-only reread.
  // Neither operation holds the queue lock. A user seek during either
  // one also supplies the new track with its packets.
  if (!GiveBackSubtitles() && !m_messenger.HasPendingSeek() && !RereadSubtitleData())
  {
    CDVDMsgPlayerSeek::CMode mode;
    mode.time = static_cast<double>(GetUpdatedTime());
    mode.backward = true;
    mode.accurate = true;
    mode.trickplay = true;
    mode.sync = true;
    m_messenger.PutSubtitleRefresh(std::make_shared<CDVDMsgPlayerSeek>(mode));
  }
}

bool CVideoPlayer::RereadSubtitleData()
{
  // Seeks the demuxer back on its own. The stream players keep their data, the packets
  // the demuxer replays for them are dropped in Process(). Only for a file, other inputs
  // seek in their own way and may reset the demuxer or restart the timeline. Not while
  // fast-forwarding or rewinding, the demuxer discards frames there. The player time
  // has to be the demuxer time. Returns false if not done, the player has to seek then.
  const bool ffrw{
      m_playSpeed != DVD_PLAYSPEED_NORMAL && m_playSpeed != DVD_PLAYSPEED_PAUSE &&
      !m_processInfo->IsTempoAllowed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL)};
  if (ffrw || m_offset_pts != 0.0 || !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_FILE))
    return false;

  // Replayed packets are found by dts, the demuxer has to be ahead of the clock
  const double clock{GetCaughtUpClock()};
  for (const CCurrentStream* current : {&m_CurrentAudio, &m_CurrentVideo})
  {
    if (current->id >= 0 && (current->dts == DVD_NOPTS_VALUE || current->dts < clock))
      return false;
  }

  // The playback time has EDL cuts removed, the demuxer time hasn't
  const std::chrono::milliseconds time{
      m_Edl.GetTimeAfterRestoringCuts(std::chrono::milliseconds{GetUpdatedTime()})};

  if (!m_pDemuxer->SeekTime(static_cast<double>(time.count()), true))
    return false;

  m_CurrentAudio.replaying = m_CurrentAudio.id >= 0;
  m_CurrentVideo.replaying = m_CurrentVideo.id >= 0;

  // Hades: the text lines on screen now that are stored before where the demuxer reads again, as
  // after a seek (SubtitleSeekSearch.h): FlushBuffers() starts that search, and a re-read has none.
  // The target is the one a seek to this time would give it.
  StartSubtitleSearch(DVD_MSEC_TO_TIME(static_cast<double>(time.count())) -
                      m_VideoPlayerVideo->GetSubtitleDelay());

  CLog::LogF(LOGDEBUG, "re-reading subtitle data from demuxer time {}", time.count());
  return true;
}

void CVideoPlayer::SetSubtitleVerticalPosition(int value, bool save)
{
  m_processInfo->GetVideoSettingsLocked().SetSubtitleVerticalPosition(value, save);
  m_renderManager.SetSubtitleVerticalPosition(value, save);
}

std::shared_ptr<TextCacheStruct_t> CVideoPlayer::GetTeletextCache()
{
  if (m_CurrentTeletext.id < 0)
    return nullptr;

  return m_VideoPlayerTeletext->GetTeletextCache();
}

bool CVideoPlayer::HasTeletextCache() const
{
  return m_CurrentTeletext.id >= 0;
}

void CVideoPlayer::LoadPage(int p, int sp, unsigned char* buffer)
{
  if (m_CurrentTeletext.id < 0)
      return;

  return m_VideoPlayerTeletext->LoadPage(p, sp, buffer);
}

void CVideoPlayer::SeekTime(int64_t iTime)
{
  int64_t seekOffset = iTime - GetTime();

  CDVDMsgPlayerSeek::CMode mode;
  mode.time = static_cast<double>(iTime);
  mode.backward = true;
  mode.accurate = true;
  mode.trickplay = false;
  mode.sync = true;

  PutSeek(mode, static_cast<double>(iTime), seekOffset); // (Hades)
  m_callback.OnPlayBackSeek(iTime, seekOffset);
  m_processInfo->SeekFinished(seekOffset);
}

bool CVideoPlayer::SeekTimeRelative(int64_t iTime)
{
  // Hades: a step asked for while another seek is on its way goes from that seek's target, as an
  // absolute seek (CSeekPending::RelativeTarget()); the player would take it from its clock and
  // leave the other seek out. EDL cuts are seeks to an absolute time already, below.
  if (const auto target = m_seekPending->RelativeTarget(static_cast<double>(iTime)))
  {
    SeekTime(std::max<int64_t>(llrint(*target), 0));
    return true;
  }

  int64_t abstime = GetTime() + iTime;

  // if the file has EDL cuts we can't rely on m_clock for relative seeks
  // EDL cuts remove time from the original file, hence we might seek to
  // positions too far from the current m_clock position. Seek to absolute
  // time instead
  if (m_Edl.HasCuts())
  {
    SeekTime(abstime);
    return true;
  }

  CDVDMsgPlayerSeek::CMode mode;
  mode.time = (int)iTime;
  mode.relative = true;
  mode.backward = (iTime < 0) ? true : false;
  mode.accurate = false;
  mode.trickplay = false;
  mode.sync = true;

  // Hades: the step is on its way until its message is gone (CSeekPending): one asked for after it
  // goes from its target, and the time reported meanwhile is where it goes
  auto message = std::make_shared<CDVDMsgPlayerSeek>(mode);
  message->SetPending(m_seekPending->Ticket(static_cast<double>(abstime)));
  message->SetOffset(iTime);
  m_messenger.Put(message);
  m_processInfo->SetStateSeeking(true);

  m_callback.OnPlayBackSeek(abstime, iTime);
  m_processInfo->SeekFinished(iTime);
  return true;
}

// return the time in milliseconds
int64_t CVideoPlayer::GetTime() const
{
  std::unique_lock lock(m_StateSection);
  // Hades: the target of a seek on its way (CSeekPending), but to the player itself
  if (IsCurrentThread())
    return llrint(m_State.time);
  return llrint(m_seekPending->Time(m_State.time));
}

void CVideoPlayer::SetSpeed(float speed)
{
  // can't rewind in menu as seeking isn't possible
  // forward is fine
  if (speed < 0 && IsInMenu())
    return;

  if (!CanSeek() && !CanPause())
    return;

  int iSpeed = static_cast<int>(speed * DVD_PLAYSPEED_NORMAL);

  if (!CanSeek())
  {
    if ((iSpeed != DVD_PLAYSPEED_NORMAL) && (iSpeed != DVD_PLAYSPEED_PAUSE))
      return;
  }

  float currentSpeed = m_processInfo->GetNewSpeed();
  m_processInfo->SetNewSpeed(speed);
  if (iSpeed != currentSpeed)
  {
    if (iSpeed == DVD_PLAYSPEED_NORMAL)
      m_callback.OnPlayBackResumed();
    else if (iSpeed == DVD_PLAYSPEED_PAUSE)
      m_callback.OnPlayBackPaused();

    if (iSpeed == DVD_PLAYSPEED_NORMAL)
    {
      float currentTempo = m_processInfo->GetNewTempo();
      if (currentTempo != 1.0f)
      {
        SetTempo(currentTempo);
        return;
      }
    }
    SetPlaySpeed(iSpeed);
  }
}

void CVideoPlayer::SetTempo(float tempo)
{
  tempo = floor(tempo * 100.0f + 0.5f) / 100.0f;
  if (m_processInfo->IsTempoAllowed(tempo))
  {
    int speed = tempo * DVD_PLAYSPEED_NORMAL;
    CDVDMsgPlayerSetSpeed::SpeedParams params = { speed, true };
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSetSpeed>(params));

    m_processInfo->SetNewTempo(tempo);
  }
}

void CVideoPlayer::FrameAdvance(int frames)
{
  float currentSpeed = m_processInfo->GetNewSpeed();
  if (currentSpeed != DVD_PLAYSPEED_PAUSE)
    return;

  m_messenger.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_FRAME_ADVANCE, frames));
}

bool CVideoPlayer::SupportsTempo() const
{
  return m_State.cantempo;
}

bool CVideoPlayer::OpenStream(CCurrentStream& current, int64_t demuxerId, int iStream, int source, bool reset /*= true*/)
{
  CDemuxStream* stream = NULL;
  CDVDStreamInfo hint;
  // Hades: the demuxer of a subtitle file, which becomes the player's only once its stream opened
  std::shared_ptr<CDVDDemux> subtitleDemuxer;

  // CloseFile() is waiting for this thread
  if (m_bStop)
    return false;

  CLog::Log(LOGINFO, "Opening stream: {} source: {}", iStream, source);

  if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_DEMUX_SUB)
  {
    int index = m_SelectionStreams.TypeIndexOf(current.type, source, demuxerId, iStream);
    if (index < 0)
      return false;
    const SelectionStream& st = m_SelectionStreams.Get(current.type, index);

    CLog::Log(LOGINFO, "Opening Subtitle file: {}", CURL::GetRedacted(st.filename));
    const auto demux = m_subtitleDemuxerMap.find(demuxerId);
    if (demux == m_subtitleDemuxerMap.end())
    {
      CLog::Log(LOGINFO, "No demuxer found for file {}", CURL::GetRedacted(st.filename));
      return false;
    }

    subtitleDemuxer = demux->second;

    double pts = m_VideoPlayerVideo->GetCurrentPts();
    if(pts == DVD_NOPTS_VALUE)
      pts = m_CurrentVideo.dts;
    if(pts == DVD_NOPTS_VALUE)
      pts = 0;
    // Hades: on the title's time where a title tells it (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME);
    // else with the offset that the picture shown was read with: the player reads seconds ahead,
    // and across a jump of the times m_offset_pts is already the one after it
    // (KODI::VIDEOPLAYER::PTS_OFFSET)
    if (m_titleShift.Told())
      pts = SubtitleFileTimeOf(pts);
    else
    {
      std::unique_lock lock(m_offsetMetadataSection);
      pts += m_offsetRead.At(pts);
    }
    if (!subtitleDemuxer->SeekTime((int)(1000.0 * pts / (double)DVD_TIME_BASE)))
      CLog::Log(LOGDEBUG, "{} - failed to start subtitle demuxing from: {:f}", __FUNCTION__, pts);
    stream = subtitleDemuxer->GetStream(demuxerId, iStream);
    if(!stream || stream->disabled)
      return false;

    hint.Assign(*stream, true);
  }
  else if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_TEXT)
  {
    int index = m_SelectionStreams.TypeIndexOf(current.type, source, demuxerId, iStream);
    if(index < 0)
      return false;

    hint.Clear();
    hint.filename = m_SelectionStreams.Get(current.type, index).filename;
    hint.fpsscale = m_CurrentVideo.hint.fpsscale;
    hint.fpsrate  = m_CurrentVideo.hint.fpsrate;
  }
  else if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_DEMUX)
  {
    if(!m_pDemuxer)
      return false;

    m_pDemuxer->OpenStream(demuxerId, iStream);

    stream = m_pDemuxer->GetStream(demuxerId, iStream);
    if (!stream || stream->disabled)
      return false;

    hint.Assign(*stream, true);

    if(m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
      hint.filename = "dvd";
  }
  else if(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_VIDEOMUX)
  {
    if(!m_pCCDemuxer)
      return false;

    stream = m_pCCDemuxer->GetStream(iStream);
    if(!stream || stream->disabled)
      return false;

    hint.Assign(*stream, false);
  }

  bool res;
  switch(current.type)
  {
    case StreamType::AUDIO:
      res = OpenAudioStream(hint, reset);
      break;
    case StreamType::VIDEO:
      res = OpenVideoStream(hint, reset);
      // Set the m_bFullScreenVideo flag now, before streamsReady, so the
      // renderer's Configure() sees a valid viewport via GetViewWindow().
      // The WINDOW_FULLSCREEN_VIDEO skin activation is deferred to
      // HandlePlaySpeed after streamsReady.
      if (res && m_playerOptions.fullscreen &&
          !CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo())
      {
        auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
        // Not waited for past CloseFile(), as in OpenVideoStream()
        gfx.SetFullScreenVideo(true, &GetStopEvent());
        const CRect view = gfx.GetViewWindow();
        CLog::Log(LOGDEBUG,
                  "CVideoPlayer::OpenStream: m_bFullScreenVideo set pre-Configure, "
                  "viewport {:.0f}x{:.0f}",
                  view.Width(), view.Height());
      }
      break;
    case StreamType::SUBTITLE:
      // A PGS palette carries no colorimetry of its own; it is authored to
      // match the video stream it accompanies, per BD-ROM Part 3.
      if (hint.codec == AV_CODEC_ID_HDMV_PGS_SUBTITLE)
      {
        hint.colorSpace = m_CurrentVideo.hint.colorSpace;
        hint.colorPrimaries = m_CurrentVideo.hint.colorPrimaries;
        hint.colorTransferCharacteristic = m_CurrentVideo.hint.colorTransferCharacteristic;
        // Hades: a Dolby Vision video whose base layer says nothing of its colours (profile 5,
        // and 10 with no other base layer: IPT-PQ-c2) is a PQ video in BT.2020 for its subtitles,
        // as the other profiles say of themselves
        const auto& dovi = m_CurrentVideo.hint.dovi;
        if (KODI::SUBTITLES::IptPQVideo(dovi.dv_profile, dovi.dv_bl_signal_compatibility_id) &&
            hint.colorTransferCharacteristic == AVCOL_TRC_UNSPECIFIED)
        {
          hint.colorSpace = AVCOL_SPC_BT2020_NCL;
          hint.colorPrimaries = AVCOL_PRI_BT2020;
          hint.colorTransferCharacteristic = AVCOL_TRC_SMPTE2084;
          CLog::Log(LOGINFO,
                    "CVideoPlayer::OpenStream - PGS of a Dolby Vision profile {} video, which says "
                    "nothing of its colours: taken as PQ in BT.2020",
                    static_cast<int>(dovi.dv_profile));
        }
      }
      // Hades: the lines of a subtitle file are kept on its time (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME)
      m_VideoPlayerSubtitle->SetFromFile(STREAM_SOURCE_MASK(source) == STREAM_SOURCE_DEMUX_SUB);
      res = OpenSubtitleStream(hint);
      if (res)
        UpdateSubtitleOffsetSequence(stream);
      break;
    case StreamType::TELETEXT:
      res = OpenTeletextStream(hint);
      break;
    case StreamType::RADIO_RDS:
      res = OpenRadioRDSStream(hint);
      break;
    case StreamType::AUDIO_ID3:
      res = OpenAudioID3Stream(hint);
      break;
    default:
      res = false;
      break;
  }

  if (res)
  {
    // Hades: the subtitle demuxer is the file of the subtitle stream that opened, and none for a
    // subtitle of another source: a file closed or replaced was still read in the place of audio
    // and video (its packets then thrown away), and sought at every seek. Of a file with several
    // streams (VobSub: one per language), the one chosen alone is delivered.
    if (current.type == StreamType::SUBTITLE)
    {
      m_pSubtitleDemuxer = subtitleDemuxer;
      if (m_pSubtitleDemuxer)
      {
        for (const CDemuxStream* fileStream : m_pSubtitleDemuxer->GetStreams())
          m_pSubtitleDemuxer->EnableStream(demuxerId, fileStream->uniqueId,
                                           fileStream->uniqueId == iStream);
      }
    }

    int oldId = current.id;
    current.id = iStream;
    current.demuxerId = demuxerId;
    current.source = source;
    current.demuxDisabled = false;
    current.replaying = false;
    current.hint = hint;
    current.stream = (void*)stream;
    current.lastdts = DVD_NOPTS_VALUE;
    if (oldId >= 0 && current.avsync != CCurrentStream::AV_SYNC_FORCE)
      current.avsync = CCurrentStream::AV_SYNC_CHECK;
    if(stream)
      current.changes = stream->changes;

    // Hades: the speech sync of subtitles follows the audio stream and the subtitles of a text file
    if (current.type == StreamType::AUDIO)
      m_speechSync->SetAudio(hint);
    else if (current.type == StreamType::SUBTITLE)
      m_speechSync->SetSubtitles(m_VideoPlayerSubtitle->GetFileLibass(),
                                 URIUtils::GetFileName(hint.filename));
  }
  else
  {
    if (stream && !m_bStop)
    {
      /* mark stream as disabled, to disallow further attempts*/
      CLog::Log(LOGWARNING, "{} - Unsupported stream {}. Stream disabled.", __FUNCTION__,
                stream->uniqueId);
      stream->disabled = true;

      CCurrentStream failedStream = current;
      failedStream.id = iStream;
      failedStream.demuxerId = demuxerId;
      failedStream.source = source;
      SetEnableStream(failedStream, false);
    }
  }

  UpdateContentState();
  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
  CServiceBroker::GetDataCacheCore().SignalVideoInfoChange();
  CServiceBroker::GetDataCacheCore().SignalSubtitleInfoChange();

  return res;
}

bool CVideoPlayer::OpenAudioStream(CDVDStreamInfo& hint, bool reset)
{
  m_syncStartPtsWait.reset();
  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentAudio.player);
  if(player == nullptr)
    return false;

  if(m_CurrentAudio.id < 0 ||
     m_CurrentAudio.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;

    // what the audio player reported about the stream that this one replaces is void (from the
    // call above on, it reports nothing more about it)
    m_messenger.Flush(CDVDMsg::PLAYER_AUDIO_OUTPUT_FAILED);

    {
      // Hades: the state of the display as it is now, and no change of it in between
      // (m_displayLostSection)
      std::unique_lock lock(m_displayLostSection);
      player->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, m_displayLost), 1);
    }

    static_cast<IDVDStreamPlayerAudio*>(player)->SetSpeed(m_streamPlayerSpeed);
    m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_STARTING;
    m_CurrentAudio.packets = 0;
  }
  else if (reset)
    player->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_RESET), 0);

  m_HasAudio = true;

  static_cast<IDVDStreamPlayerAudio*>(player)->SendMessage(
      std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_REQUEST_STATE), 1);

  return true;
}

bool CVideoPlayer::OpenVideoStream(CDVDStreamInfo& hint, bool reset)
{
  m_syncStartPtsWait.reset();
  m_CurrentVideo.starttimePending = false;
  if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    /* set aspect ratio as requested by navigator for dvd's */
    float aspect = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream)->GetVideoAspectRatio();
    if (aspect != 0.0f)
    {
      hint.aspect = static_cast<double>(aspect);
      hint.forced_aspect = true;
    }
    hint.dvd = true;
  }
  else if (m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
  {
    // set framerate if not set by demuxer
    if (hint.fpsrate == 0 || hint.fpsscale == 0)
    {
      int fpsidx = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_PVRPLAYBACK_FPS);
      if (fpsidx == 1)
      {
        hint.fpsscale = 1000;
        hint.fpsrate = 50000;
      }
      else if (fpsidx == 2)
      {
        hint.fpsscale = 1001;
        hint.fpsrate = 60000;
      }
    }
  }

  std::shared_ptr<CDVDInputStream::IMenus> pMenus = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);
  if(pMenus && pMenus->IsInMenu())
    hint.stills = true;
  // Hades: the pictures of the test patterns and of the still of a photo of HDR wait for their time
  // (VideoPlayerVideo)
  hint.hadesStills = m_hadesStills;

  if (hint.stereo_mode.empty())
  {
    CGUIComponent *gui = CServiceBroker::GetGUI();
    if (gui != nullptr)
    {
      const CStereoscopicsManager &stereoscopicsManager = gui->GetStereoscopicsManager();
      hint.stereo_mode = stereoscopicsManager.DetectStereoModeByString(m_item.GetDynPath());
    }
  }

  if (hint.flags & AV_DISPOSITION_ATTACHED_PIC)
    return false;

  // Hades: a 3D video of two views that plays one view because it is Dolby Vision whose base layer
  // is no picture by itself says so in the player information (KODI::MULTIVIEW::KeptToOneView());
  // the decoder says it where the processor does not keep up with both views
  CServiceBroker::GetDataCacheCore().SetVideoSecondView(hint.multiviewKeptToOne ? "dvipt" : "");
  CServiceBroker::GetDataCacheCore().SetVideoViewsHeldBy("");
  CServiceBroker::GetDataCacheCore().SetVideoViewsPace(1);

  CLog::Log(LOGINFO, "CVideoPlayer::OpenVideoStream - {}: {}",
            hint.progressive ? "progressive" : "not known to be progressive",
            hint.progressiveReason);

  bool nativeDV = false;
#ifdef HAVE_DVBRIDGE
  if (m_CurrentVideo.id < 0 || m_dvNewFile)
  {
    // for native Dolby Vision output in a transport mode, whatever the current mode; the mode
    // chosen for the stream holds for the whole stream. Also for the first video stream of a
    // file that is opened while another still plays, which reuses the open video stream
    // (m_CurrentVideo.id >= 0).
    m_dvNewFile = false;
    KODI::WINDOWING::MODE48::CMode48::NewVideo(); // (Hades: "Try 48 Hz on this display")
    // (what can be chosen for its output in the video settings depends on its profile)
    DVBRIDGE::VideoStreamOpened(hint);
    nativeDV = DVBRIDGE::WantsNativeOutputMode(hint);
    m_renderManager.SetNativeDVStream(nativeDV);
    // Hades: native Dolby Vision output keeps the cadence it always had: a stream that is
    // progressive only by the picture timing of its first access units is not so for it
    // (CDemuxStreamVideo::progressiveByTiming)
    if (nativeDV && hint.progressiveByTiming)
    {
      hint.progressive = false;
      hint.progressiveByTiming = false;
      hint.progressiveReason = "HEVC: frame_field_info_present_flag is 1; the picture timing of "
                               "its first access units is not taken for native Dolby Vision "
                               "output, which keeps the cadence it always had";
      CLog::Log(LOGINFO, "CVideoPlayer::OpenVideoStream - {}", hint.progressiveReason);
    }
    if (!nativeDV && hint.dovi.dv_profile != 0)
      DVBRIDGE::DolbyVisionWithoutNativeOutput(hint);
    // Hades: a video played in a window (a video screensaver, a skin's video control) gets no
    // mode of its own: it goes out natively where the mode of the menus carries the transport,
    // and the window system says when it starts and ends. Said, for the logs of a test.
    if (nativeDV && !m_playerOptions.fullscreen)
    {
      const auto power =
          CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
      CLog::Log(
          LOGINFO,
          "CVideoPlayer::OpenVideoStream - a Dolby Vision video played in a window{}: no mode "
          "is chosen for it, it goes out natively only if the mode of the menus carries the "
          "transport",
          power && power->IsInScreenSaver() ? " while a screensaver runs" : "");
    }
  }
#endif

  // Hades: the stream goes out as SDR, by the user's choice, where its HDR would be sent
  // (videoscreen.hadeshdrassdr, DVBRIDGE::HdrAsSdrFor()): the change of mode is told for an SDR video
  [[maybe_unused]] bool asSdr = false;
  // Hades: what the video is, for the whole-number multiples of its frame rate in the whitelist
  // (WholeMultiple.h): told for each video stream that opens; within a file it only gets worse
  {
    bool dolbyVision = nativeDV || hint.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION ||
                       hint.dovi.dv_profile != 0;
    bool hdr10Plus = hint.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS;
#ifdef HAVE_DVBRIDGE
    dolbyVision = dolbyVision || hint.doviMeasured || hint.doviFromHdr10Plus;
    // (HDR10+ metadata that the demuxer found in the first packets of the stream)
    hdr10Plus = hdr10Plus || DVBRIDGE::ChoiceSourceNow() == DVBRIDGE::ChoiceSource::HDR10PLUS;
    asSdr = DVBRIDGE::HdrAsSdrOfStream(
        dolbyVision,
        hdr10Plus || hint.hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
            hint.colorTransferCharacteristic == AVCOL_TRC_SMPTE2084,
        hint.hdrType == StreamHdrType::HDR_TYPE_HLG ||
            hint.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67);
#endif
    m_renderManager.SetWholeMultipleVideo(KODI::WINDOWING::WholeMultipleVideoOf(
        dolbyVision, hdr10Plus,
        hint.hdrType == StreamHdrType::HDR_TYPE_HLG ||
            hint.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67,
        hint.hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
            hint.colorTransferCharacteristic == AVCOL_TRC_SMPTE2084));
  }

  // set desired refresh rate
  if (m_CurrentVideo.id < 0 && m_playerOptions.fullscreen &&
      CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot())
  {
    const int adjustRefreshRate = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
        CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE);
    if (adjustRefreshRate != ADJUST_REFRESHRATE_OFF && hint.fpsrate != 0 && hint.fpsscale != 0)
    {
      const double framerate = DVD_TIME_BASE / CDVDCodecUtils::NormalizeFrameduration(
                                                   (double)DVD_TIME_BASE * hint.fpsscale /
                                                   (hint.fpsrate * (hint.interlaced ? 2 : 1)));

      RESOLUTION res = CResolutionUtils::ChooseBestResolution(
          static_cast<float>(framerate), hint.width, hint.height, !hint.stereo_mode.empty(),
          nativeDV, hint.progressive, m_renderManager.GetWholeMultipleVideo());
#ifdef HAVE_DVBRIDGE
      // Hades: the window system may hold this change of mode for the commit that sets up the
      // output of the video (its HDR signalling, or native Dolby Vision): one change of the
      // display instead of two
      // (Hades: an HDR video sent as SDR by the user's choice is told as an SDR one: asSdr)
      DVBRIDGE::ModeChangeForVideo(
          DVBRIDGE::OutputOfStream(
              nativeDV, hint.hdrType != StreamHdrType::HDR_TYPE_NONE && !asSdr,
              (hint.colorTransferCharacteristic == AVCOL_TRC_SMPTE2084 ||
               hint.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67) &&
                  !asSdr),
          static_cast<int>(res), hint.bitdepth > 8, DVBRIDGE::Stereo3DAsSdrOf(hint));
#endif
      {
        // Hades: the player sets the mode of its video (a window does not take it for its own:
        // CSettingsWindowResize)
        const KODI::WINDOWING::CVideoModeChange::CScope playerSetsMode;
        // CloseFile() blocks the app thread in StopThread(), don't wait for it past that
        CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(res, false,
                                                                           &GetStopEvent());
      }
#ifdef HAVE_DVBRIDGE
      DVBRIDGE::ModeChangeForVideoDone();
#endif
      if (m_bStop)
        return false;
      m_renderManager.TriggerUpdateResolution(framerate, hint.width, hint.height, hint.stereo_mode,
                                              nativeDV, hint.progressive);
    }
#ifdef HAVE_DVBRIDGE
    else if (adjustRefreshRate == ADJUST_REFRESHRATE_OFF)
    {
      // The refresh rate stays as the user set it. Only the size changes, when the current mode
      // cannot carry native Dolby Vision but a 3840x2160 mode at the same refresh rate exists
      // (a 1080p GUI), and back for a following stream without it; Kodi returns to the GUI mode
      // when playback stops.
      auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
      const RESOLUTION res = CResolutionUtils::ChooseDVResolutionWithoutAdjustment(nativeDV);
      if (res != gfx.GetVideoResolution())
      {
        const KODI::WINDOWING::CVideoModeChange::CScope playerSetsMode; // (Hades: as above)
        // (Hades: and, as above, not waited for once CloseFile() waits for this thread)
        gfx.SetVideoResolution(res, false, &GetStopEvent());
      }
      if (m_bStop)
        return false;
    }
#endif
  }

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentVideo.player);
  if(player == nullptr)
    return false;

  if(m_CurrentVideo.id < 0 ||
     m_CurrentVideo.hint != hint)
  {
    if (hint.codec == AV_CODEC_ID_MPEG2VIDEO || hint.codec == AV_CODEC_ID_H264)
      m_pCCDemuxer.reset();

    if (!player->OpenStream(hint))
      return false;
#ifdef HAVE_DVBRIDGE
    // (the decoder factory and the decoder took the choice as it is now)
    m_dvChoiceOpened = static_cast<int>(DVBRIDGE::GetOutputChoice());
#endif

    {
      // Hades: the state of the display as it is now, and no change of it in between
      // (m_displayLostSection)
      std::unique_lock lock(m_displayLostSection);
      player->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, m_displayLost), 1);
    }

    // look for any EDL files
    m_Edl.Clear();
    float fFramesPerSecond = 0.0f;
    if (m_CurrentVideo.hint.fpsscale > 0.0f)
      fFramesPerSecond = static_cast<float>(m_CurrentVideo.hint.fpsrate) / static_cast<float>(m_CurrentVideo.hint.fpsscale);
    m_Edl.ReadEditDecisionLists(m_item, fFramesPerSecond, GetSourceStreamLength());
    m_editionCutsInList.clear();
    if (!m_editionCuts.empty())
    {
      const size_t added = m_Edl.AddCuts(m_editionCuts, &m_editionCutsInList);
      CLog::Log(added == m_editionCuts.size() ? LOGINFO : LOGWARNING,
                "MKV editions: {} of {} cut(s) of the edition in the edit list", added,
                m_editionCuts.size());
    }
    CServiceBroker::GetDataCacheCore().SetEditList(m_Edl.GetEditList());
    CServiceBroker::GetDataCacheCore().SetCuts(m_Edl.GetCutMarkers());
    CServiceBroker::GetDataCacheCore().SetSceneMarkers(m_Edl.GetSceneMarkers());

    VECBOOKMARKS bm;
    if (CBookmark::GetBookmarksForFile(m_item.GetDynPath(), bm, {CBookmark::STANDARD}))
    {
      std::vector<std::chrono::milliseconds> pos = CBookmark::BookmarksToPositions(bm);
      SetBookmarks(pos);
    }

    static_cast<IDVDStreamPlayerVideo*>(player)->SetSpeed(m_streamPlayerSpeed);
    m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_STARTING;
    m_CurrentVideo.packets = 0;
  }
  else if (reset)
    player->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_RESET), 0);

  m_HasVideo = true;
  // Hades: a video stream ends a screen shown with no picture, and covers the background plane
  m_discMenuOnly = false;
  m_renderManager.SetDiscMenuWithoutPicture(nullptr);
#if defined(HAVE_LIBBLURAY)
  if (const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream))
    bluray->SetBackgroundVisible(false);
#endif

  static_cast<IDVDStreamPlayerVideo*>(player)->SendMessage(
      std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_REQUEST_STATE), 1);

  // open CC demuxer if video is mpeg2
  if ((hint.codec == AV_CODEC_ID_MPEG2VIDEO || hint.codec == AV_CODEC_ID_H264) && !m_pCCDemuxer)
  {
    m_pCCDemuxer = std::make_unique<CDVDDemuxCC>(hint.codec, hint.extradata.GetData(),
                                                 static_cast<int>(hint.extradata.GetSize()));
    m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_VIDEOMUX);
  }

  return true;
}

#ifdef HAVE_DVBRIDGE
bool CVideoPlayer::ReopenVideoOnly(const SelectionStream& st)
{
  KODI::VIDEOPLAYER::VideoOnlyInputs in;
  in.dvd = m_pInputStream && m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD);
  in.bluray = IsBlurayInput();
  in.inMenu = IsInMenuInternal();
  in.canSeek = m_State.canseek;
  in.realtime = m_pInputStream && m_pInputStream->IsRealtime();
  in.normalSpeed = m_playSpeed == DVD_PLAYSPEED_NORMAL;
  in.cachingDone = m_caching == CACHESTATE_DONE;
  in.audioInSync = m_CurrentAudio.id >= 0 &&
                   m_CurrentAudio.syncState == IDVDStreamPlayer::SYNC_INSYNC &&
                   m_CurrentAudio.dts != DVD_NOPTS_VALUE;
  in.videoInSync = m_CurrentVideo.syncState == IDVDStreamPlayer::SYNC_INSYNC;
  // (exactly FFmpeg's demuxer: not one that wraps others or comes from an add-on)
  in.plainDemuxer = m_pDemuxer && typeid(*m_pDemuxer) == typeid(CDVDDemuxFFmpeg);
  in.captionsFromVideo =
      m_CurrentSubtitle.id >= 0 && m_CurrentSubtitle.source == STREAM_SOURCE_VIDEOMUX;
  if (const char* why = KODI::VIDEOPLAYER::VideoOnlyRefusal(in))
  {
    CLog::Log(LOGINFO,
              "DVBridge: the video stream is opened again with an accurate seek of the whole "
              "player (the sound stops for as long as a seek): {}",
              why);
    return false;
  }

  // The demuxer goes back to the key frame before the clock, as a seek of the player computes its
  // target (the PLAYER_SEEK handler)
  const double clock = m_clock.GetClock();
  double time = (clock + m_State.time_offset) / 1000l;
  if (m_pInputStream->GetIPosTime() == nullptr)
    time -= m_State.time_offset / 1000l;
  double start = DVD_NOPTS_VALUE;
  if (!m_pDemuxer->SeekTime(time, true, &start))
  {
    CLog::Log(LOGINFO,
              "DVBridge: the video stream is opened again with an accurate seek of the whole "
              "player: the demuxer could not go back to {:.0f} ms alone",
              time);
    return false;
  }
  // (it went back no further than what the audio player has; else what lies in between would be
  // missing from the audio)
  if (start != DVD_NOPTS_VALUE && start > m_CurrentAudio.dts)
  {
    CLog::Log(LOGINFO,
              "DVBridge: the video stream is opened again with an accurate seek of the whole "
              "player: the demuxer went to {} ms, past the audio already read",
              DVD_TIME_TO_MSEC(start));
    return false;
  }

  m_videoOnly = VideoOnlyState{};
  m_videoOnly.audio.Arm(m_CurrentAudio.dts);
  m_videoOnly.subtitle.Arm(m_CurrentSubtitle.id >= 0 ? m_CurrentSubtitle.dts : DVD_NOPTS_VALUE);
  m_videoOnly.teletext.Arm(m_CurrentTeletext.id >= 0 ? m_CurrentTeletext.dts : DVD_NOPTS_VALUE);
  m_videoOnly.rds.Arm(m_CurrentRadioRDS.id >= 0 ? m_CurrentRadioRDS.dts : DVD_NOPTS_VALUE);
  m_videoOnly.id3.Arm(m_CurrentAudioID3.id >= 0 ? m_CurrentAudioID3.dts : DVD_NOPTS_VALUE);
  m_videoOnly.at = std::chrono::steady_clock::now();
  m_videoOnly.active = true;

  CloseStream(m_CurrentVideo, false);
  OpenStream(m_CurrentVideo, st.demuxerId, st.id, st.source);
  if (m_CurrentVideo.id < 0)
  {
    // (the stream did not open again: the whole player, which tries it once more)
    EndVideoOnly("the video stream did not open");
    CLog::Log(LOGWARNING,
              "DVBridge: the video stream did not open again alone: the whole player seeks");
    return false;
  }
  // Its packets before the clock (and a margin) are decoded, not shown, as after an accurate seek
  // (CheckPlayerInit()); its decoder starts at the key frame, or at the next one
  m_CurrentVideo.startpts = KODI::VIDEOPLAYER::StartPts(clock);
  // (no buffering for a video that is starting: the stall check waits as after a sync)
  m_syncTimer.Set(3000ms);
  CLog::Log(LOGINFO,
            "DVBridge: the video stream is opened again alone, the audio left playing: the demuxer "
            "went back to {} ms for it, its pictures from {} ms are shown, and what the other "
            "streams read again up to {} ms (audio) is thrown away",
            start != DVD_NOPTS_VALUE ? std::to_string(DVD_TIME_TO_MSEC(start))
                                     : std::string("its key frame"),
            static_cast<int64_t>(DVD_TIME_TO_MSEC(m_CurrentVideo.startpts)),
            static_cast<int64_t>(DVD_TIME_TO_MSEC(m_CurrentAudio.dts)));
  return true;
}

void CVideoPlayer::EndVideoOnly(const char* why)
{
  if (!m_videoOnly.active)
    return;
  if (why)
    CLog::Log(LOGINFO,
              "DVBridge: the video stream opened again alone: no more packets are thrown away "
              "({}; audio packets thrown away: {})",
              why, m_videoOnly.audio.Dropped());
  else
    CLog::Log(LOGINFO,
              "DVBridge: the video stream opened again alone: done ({} audio, {} subtitle packets "
              "read again thrown away)",
              m_videoOnly.audio.Dropped(), m_videoOnly.subtitle.Dropped());
  m_videoOnly = VideoOnlyState{};
}

bool CVideoPlayer::DropRequeued(KODI::VIDEOPLAYER::CRequeueFilter& filter, DemuxPacket* packet)
{
  if (!filter.Drop(packet->dts, packet->pts))
    return false;
  CDVDDemuxUtils::FreeDemuxPacket(packet);
  return true;
}

bool CVideoPlayer::DVChoiceChanged() const
{
  return m_CurrentVideo.id >= 0 && m_dvChoiceOpened != static_cast<int>(DVBRIDGE::GetOutputChoice());
}
#endif

bool CVideoPlayer::IsBlurayInput() const
{
#if defined(HAVE_LIBBLURAY)
  return std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream) != nullptr;
#else
  return false;
#endif
}

void CVideoPlayer::FollowSubtitleOffsetPlayItem(const DemuxPacket& packet)
{
#if defined(HAVE_LIBBLURAY)
  // Hades: a playlist names the sequence of a subtitle stream for each play item, and the next one,
  // joined without the streams opened again, may name another: from the first packet read of it
  // on, the pictures follow that one (those before, shown later, the one before)
  if (m_CurrentSubtitle.id < 0 || !m_pDemuxer)
    return;
  const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
  if (!bluray || bluray->GetPlayItem() == m_subtitleOffsetPlayItem)
    return;
  const double from{packet.dts != DVD_NOPTS_VALUE ? packet.dts : packet.pts};
  if (from == DVD_NOPTS_VALUE)
    return;
  UpdateSubtitleOffsetSequence(
      m_pDemuxer->GetStream(m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id), from);
#endif
}

void CVideoPlayer::UpdateSubtitleOffsetSequence(const CDemuxStream* stream, double from)
{
  int sequence{-1};
  bool isBluray{false};
  // Hades: where the answer comes from, for kodi.log. It stays nullptr where the title does not
  // place its subtitles in depth (a 2D title, or a 3D one whose second view is not read), and
  // then nothing is logged.
  const char* why{nullptr};

#if defined(HAVE_LIBBLURAY)
  const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
  isBluray = bluray != nullptr;
  if (bluray)
    m_subtitleOffsetPlayItem = bluray->GetPlayItem();
  if (bluray && stream && stream->dvdNavId > 0)
    sequence = bluray->GetSubtitleOffsetSequence(static_cast<unsigned int>(stream->dvdNavId), why);
  else if (bluray && stream && bluray->IsStereoscopic())
    why = "it does not come from the disc";
#endif

  // MakeMKV copies the playlist's sequence into a "3d-plane" tag. Without one, guess that PG
  // stream n follows sequence n, which many discs do not.
  if (!isBluray && stream && m_pDemuxer)
  {
    std::unique_lock lock(m_offsetMetadataSection);
    const auto* tagged = dynamic_cast<const CDemuxStreamSubtitleFFmpeg*>(stream);
    if (!m_offsetMetadata)
    {
      // not a remux decoded in its two views: the title places nothing in depth
    }
    else if (stream->demuxerId != m_pDemuxer->GetDemuxerId())
      why = "it does not come from the video's file";
    else if (stream->codec != AV_CODEC_ID_HDMV_PGS_SUBTITLE)
      why = "it is not a Blu-ray subtitle stream";
    else if (tagged && tagged->m_offsetSequence)
    {
      if (*tagged->m_offsetSequence != KODI::VIDEO::BLURAY::NO_OFFSET_SEQUENCE)
      {
        sequence = static_cast<int>(*tagged->m_offsetSequence);
        why = "named by its 3d-plane tag";
      }
      else
        why = "its 3d-plane tag names none";
    }
    else
    {
      int index{0};
      for (const CDemuxStream* candidate : m_pDemuxer->GetStreams())
      {
        if (candidate->codec != AV_CODEC_ID_HDMV_PGS_SUBTITLE)
          continue;
        if (candidate->uniqueId == stream->uniqueId)
        {
          sequence = index;
          why = "guessed from its place among the PGS streams, as it has no 3d-plane tag";
          break;
        }
        ++index;
      }
    }
  }

  // Hades: one line without debug logging each time the subtitle stream of a title that places
  // its subtitles in depth, or the sequence it follows, changes
  // Hades: ... for the pictures of a play item joined from its first packet on, else for all
  {
    std::unique_lock lock(m_offsetMetadataSection);
    if (from == DVD_NOPTS_VALUE)
      m_sequenceRead.Reset(sequence);
    else
      m_sequenceRead.Changed(from, sequence);
  }
  const int previous{m_subtitleOffsetSequence.exchange(sequence)};
  if (sequence != previous)
    m_subtitleOffsetCarried = -1;
  const int streamId{stream ? stream->uniqueId : -1};
  if (!why || (sequence == previous && streamId == m_subtitleOffsetLogStream))
    return;

  m_subtitleOffsetLogStream = streamId;
  const std::string name{isBluray && stream && stream->dvdNavId > 0
                             ? StringUtils::Format("PID {:#06x} (play item {})", stream->dvdNavId,
                                                   m_subtitleOffsetPlayItem)
                             : StringUtils::Format("stream {}", streamId)};
  const std::string language{stream && !stream->language.IsEmpty() ? stream->language.AsBcp47()
                                                                   : "-"};
  if (sequence >= 0)
    CLog::Log(LOGINFO,
              "CVideoPlayer::{} - 3D subtitles: {} [{}] follows plane offset sequence {} ({}), "
              "applied while the output is 3D; the disc's own menus keep the depth setting",
              __FUNCTION__, name, language, sequence, why);
  else
    CLog::Log(LOGINFO,
              "CVideoPlayer::{} - 3D subtitles: {} [{}] follows no plane offset sequence ({}): "
              "the depth setting places it",
              __FUNCTION__, name, language, why);
}

std::optional<int> CVideoPlayer::GetSubtitlePlaneOffset(double pts)
{
  std::unique_lock lock(m_offsetMetadataSection);
  // Hades: the sequence that the play item of this picture named (m_sequenceRead)
  const int sequence{m_sequenceRead.At(pts)};
  if (sequence < 0 || !m_offsetMetadata)
    return std::nullopt;

  // The store is keyed by the demuxer's timestamps and this is a presentation time, which
  // ReadPacket() has already had m_offset_pts taken off (see UpdateCorrection).
  // Hades: ... the offset that this picture was read with: the player reads seconds ahead, and
  // across a jump of the times (the next clip of the playlist) m_offset_pts is already the one of
  // the pictures read after it (KODI::VIDEOPLAYER::PTS_OFFSET)
  return m_offsetMetadata->GetOffset(pts + m_offsetRead.At(pts),
                                     static_cast<unsigned int>(sequence));
}

void CVideoPlayer::UpdateSubtitleFileTime()
{
  namespace F = KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME;
  const double clock{m_clock.GetClock()};
  const std::optional<double> shift{m_titleShift.Told() ? std::optional<double>(m_titleShift.At(clock))
                                                        : std::nullopt};
  m_overlayContainer.SetTitleShift(shift);
  if (!shift)
    return;
  if (m_pSubtitleDemuxer && F::Moved(m_subtitleFilePlaced, *shift))
  {
    const double title{clock + *shift};
    CLog::Log(LOGINFO,
              "CVideoPlayer - the title's time jumped by {:+.3f} s against the player's clock (another "
              "playlist): the subtitle file is read again from {:.3f} s",
              (*shift - *m_subtitleFilePlaced) / DVD_TIME_BASE, title / DVD_TIME_BASE);
    m_VideoPlayerSubtitle->ReadFileAgain();
    if (!m_pSubtitleDemuxer->SeekTime(DVD_TIME_TO_MSEC(title), true))
      CLog::Log(LOGDEBUG, "failed to seek the subtitle demuxer to {:.3f} s", title / DVD_TIME_BASE);
  }
  m_subtitleFilePlaced = shift;
}

double CVideoPlayer::SubtitleFileTimeOf(double pts) const
{
  if (!m_titleShift.Told() || pts == DVD_NOPTS_VALUE)
    return pts;
  return pts + m_titleShift.At(pts);
}

void CVideoPlayer::OffsetReadAnew()
{
  std::unique_lock lock(m_offsetMetadataSection);
  m_offsetRead.Reset(m_offset_pts);
  // (Hades: and what is read from now on follows the sequence of now, until a play item joined
  // names another)
  m_sequenceRead.Reset(m_subtitleOffsetSequence);
  // (Hades: and the title's time of what is read from now on is told again)
  m_titleShift.Anew();
}

bool CVideoPlayer::SubtitleDepthFromDisc()
{
  // Hades: a stream follows a sequence that the title carries: the disc places it. Seen once, it
  // is kept while the stream follows that sequence, so that the moments the title says nothing
  // about (after a seek, before the first group of pictures) are placed as they always were, by
  // the setting, and the depth never goes from measured to the disc's and back. A sequence the
  // title does not carry (a guess that is wrong, a remux whose offsets were lost) places nothing:
  // the depth is then measured where it can be.
  const int sequence{m_subtitleOffsetSequence};
  if (sequence < 0)
    return false;
  if (m_subtitleOffsetCarried == sequence)
    return true;

  std::unique_lock lock(m_offsetMetadataSection);
  if (!m_offsetMetadata || !m_offsetMetadata->Carries(static_cast<unsigned int>(sequence)))
    return false;
  m_subtitleOffsetCarried = sequence;
  return true;
}

bool CVideoPlayer::OpenSubtitleStream(const CDVDStreamInfo& hint)
{
  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentSubtitle.player);
  if(player == nullptr)
    return false;

  if(m_CurrentSubtitle.id < 0 ||
     m_CurrentSubtitle.hint != hint)
  {
    // Hades: a text stream of a source that is not realtime remembers its lines, to give back
    // after a seek those read before it (CSubtitleSeekMemory)
    m_VideoPlayerSubtitle->AllowSeekMemory(m_pInputStream && !m_pInputStream->IsRealtime());
    // what a search found for the stream before is not this one's
    m_subtitleSearch->Stop();
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

void CVideoPlayer::AdaptForcedSubtitles()
{
  SelectionStream ss = m_SelectionStreams.Get(StreamType::SUBTITLE, GetSubtitle());
  if (ss.flags & StreamFlags::FLAG_FORCED)
  {
    // Hades: the forced stream of the new language is the one chosen
    ForgetForcedStandIn();
    SelectionStream as = m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream());
    bool isVisible = false;
    for (const auto& stream : m_SelectionStreams.Get(StreamType::SUBTITLE))
    {
      if (stream.flags & StreamFlags::FLAG_FORCED && stream.language.Matches(as.language))
      {
        if (OpenStream(m_CurrentSubtitle, stream.demuxerId, stream.id, stream.source))
        {
          isVisible = true;
          break;
        }
      }
    }
    // SetEnableStream only if not visible, when visible OpenStream already implied that stream is enabled
    if (!isVisible)
      SetEnableStream(m_CurrentSubtitle, false);

    SetSubtitleVisibleInternal(isVisible);
  }
  // Hades: hidden, the picture stream in the language of the new audio is read for the forced
  // objects of its pictures, in place of the one chosen (ForcedSubtitleStandIn.h); where there is
  // none, the stream read stays as it was
  else if (!m_VideoPlayerVideo->IsSubtitleEnabled())
    ReadForcedInAudioLanguage(ss);
}

bool CVideoPlayer::ReadForcedInAudioLanguage(const SelectionStream& chosen)
{
  // a DVD's navigator and a Blu-ray's menus choose the subtitles themselves, by the disc's program
  if (!m_pInputStream || m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) ||
      (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) && m_State.menuType != MenuType::NONE))
    return false;

  const SelectionStream as{m_SelectionStreams.Get(StreamType::AUDIO, GetAudioStream())};
  // in the order the player tries them
  PredicateSubtitlePriority psp(as.language, m_processInfo->GetVideoSettings().m_SubtitleStream);
  const std::vector<SelectionStream> streams{m_SelectionStreams.Get(StreamType::SUBTITLE, psp)};
  int chosenAt = -1;
  for (size_t i = 0; i < streams.size(); ++i)
  {
    if (streams[i].source == chosen.source && streams[i].demuxerId == chosen.demuxerId &&
        streams[i].id == chosen.id)
      chosenAt = static_cast<int>(i);
  }

  const int at = KODI::VIDEOPLAYER::FORCEDSUBTITLES::StandIn(
      streams, chosenAt,
      [](const SelectionStream& s)
      {
        return StreamUtils::IsCodecSupportForcedOverlay(s.codecId) &&
               STREAM_SOURCE_MASK(s.source) != STREAM_SOURCE_NAV;
      },
      [&as](const SelectionStream& s) { return s.language.Matches(as.language); });
  if (at < 0)
    return false;

  const SelectionStream& read = streams[at];
  if (at == chosenAt || chosen.source == STREAM_SOURCE_NONE)
    m_subtitleStandInFor = {};
  else
  {
    m_subtitleStandInFor = {chosen.source, chosen.demuxerId, chosen.id};
    CLog::Log(LOGINFO,
              "CVideoPlayer: subtitles hidden: stream {} ({}) is read for the forced objects of its "
              "pictures, in the language of the audio, in place of stream {} ({})",
              read.type_index, read.language.AsIso6392T(), chosen.type_index,
              chosen.language.AsIso6392T());
  }

  // (on a Blu-ray, the disc is told, so that its choice is this one); hidden, it is left in the
  // demuxer as Kodi leaves a hidden stream (SetEnableStream())
  if (!read.IsCurrent(m_CurrentSubtitle))
  {
    TellDiscStreamChoice(StreamType::SUBTITLE, read.demuxerId, read.id, read.source, false);
    ReopenSubtitleStream(read);
    SetEnableStream(m_CurrentSubtitle, false);
  }
  else
    UpdateContentState();
  return true;
}

void CVideoPlayer::EndForcedStandIn()
{
  if (m_subtitleStandInFor.source == STREAM_SOURCE_NONE)
    return;
  const int index{m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, m_subtitleStandInFor.source,
                                                 m_subtitleStandInFor.demuxerId,
                                                 m_subtitleStandInFor.id)};
  m_subtitleStandInFor = {};
  if (index < 0)
  {
    // gone with a change of the streams: the one read stays
    UpdateContentState();
    return;
  }
  const SelectionStream chosen{m_SelectionStreams.Get(StreamType::SUBTITLE, index)};
  CLog::Log(LOGINFO, "CVideoPlayer: subtitles shown: stream {} ({}) comes back", chosen.type_index,
            chosen.language.AsIso6392T());
  // (one disabled in the demuxer while hidden is reopened by the caller, as Kodi does)
  if (!chosen.IsCurrent(m_CurrentSubtitle))
  {
    TellDiscStreamChoice(StreamType::SUBTITLE, chosen.demuxerId, chosen.id, chosen.source, true);
    ReopenSubtitleStream(chosen);
  }
  else
    UpdateContentState();
}

void CVideoPlayer::ForgetForcedStandIn()
{
  if (m_subtitleStandInFor.source == STREAM_SOURCE_NONE)
    return;
  m_subtitleStandInFor = {};
  UpdateContentState();
}

void CVideoPlayer::KeepHiddenChoice(const SelectionStream& chosen)
{
  if (STREAM_SOURCE_MASK(chosen.source) != STREAM_SOURCE_NAV)
    m_subtitleStandInFor = {chosen.source, chosen.demuxerId, chosen.id};
}

bool CVideoPlayer::OpenTeletextStream(CDVDStreamInfo& hint)
{
  if (!m_VideoPlayerTeletext->CheckStream(hint))
    return false;

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentTeletext.player);
  if(player == nullptr)
    return false;

  if(m_CurrentTeletext.id < 0 ||
     m_CurrentTeletext.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

bool CVideoPlayer::OpenRadioRDSStream(CDVDStreamInfo& hint)
{
  if (!m_VideoPlayerRadioRDS->CheckStream(hint))
    return false;

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentRadioRDS.player);
  if(player == nullptr)
    return false;

  if(m_CurrentRadioRDS.id < 0 ||
     m_CurrentRadioRDS.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

bool CVideoPlayer::OpenAudioID3Stream(CDVDStreamInfo& hint)
{
  if (!m_VideoPlayerAudioID3->CheckStream(hint))
    return false;

  IDVDStreamPlayer* player = GetStreamPlayer(m_CurrentAudioID3.player);
  if (player == nullptr)
    return false;

  if (m_CurrentAudioID3.id < 0 || m_CurrentAudioID3.hint != hint)
  {
    if (!player->OpenStream(hint))
      return false;
  }

  return true;
}

bool CVideoPlayer::CloseStream(CCurrentStream& current, bool bWaitForBuffers, bool nextFollows)
{
  if (current.id < 0)
    return false;

  CLog::Log(LOGINFO, "Closing stream player {}", current.player);

  if(bWaitForBuffers)
    SetCaching(CACHESTATE_DONE);

  //! @todo: CloseStream() primarily closes a stream player. SetEnableStream()
  //! call below should be moved away from this method to the places where
  //! stream enable/disable is actually intended, avoiding stale stream
  //! identification from reaching the demuxer.
  SetEnableStream(current, false);

  // Hades: a subtitle file whose stream is closed is read no more (OpenStream())
  if (STREAM_SOURCE_MASK(current.source) == STREAM_SOURCE_DEMUX_SUB)
    m_pSubtitleDemuxer.reset();

  IDVDStreamPlayer* player = GetStreamPlayer(current.player);
  if (player)
  {
    if ((current.type == StreamType::AUDIO && current.syncState != IDVDStreamPlayer::SYNC_INSYNC) ||
        (current.type == StreamType::VIDEO && current.syncState != IDVDStreamPlayer::SYNC_INSYNC) ||
        m_bAbortRequest)
      bWaitForBuffers = false;
    // Hades: the audio closed for another stream keeps its output for it, unless the playback is
    // being stopped
    if (nextFollows && current.player == VideoPlayer_AUDIO && !m_bAbortRequest)
      static_cast<IDVDStreamPlayerAudio*>(player)->CloseStreamForNext(bWaitForBuffers);
    else
      player->CloseStream(bWaitForBuffers);

    // the audio player is stopped: what it reported about its output is void
    if (current.type == StreamType::AUDIO)
      m_messenger.Flush(CDVDMsg::PLAYER_AUDIO_OUTPUT_FAILED);
  }

  // Hades: the speech sync of subtitles has no audio, or no subtitles, from here
  if (current.type == StreamType::AUDIO)
    m_speechSync->SetAudio(CDVDStreamInfo());
  else if (current.type == StreamType::SUBTITLE)
    m_speechSync->SetSubtitles(nullptr, "");

  current.Clear();
  return true;
}

void CVideoPlayer::StartSubtitleSearch(double target)
{
  m_subtitleSearch->Stop();
  // a stream of the file's own demuxer, of a file that is not realtime, on the player's timeline
  if (m_CurrentSubtitle.id < 0 || m_CurrentSubtitle.source != STREAM_SOURCE_DEMUX ||
      !m_pInputStream || m_pInputStream->IsRealtime() ||
      !m_pInputStream->IsStreamType(DVDSTREAM_TYPE_FILE) || m_offset_pts != 0.0 ||
      m_State.time_offset != 0.0 || !m_VideoPlayerSubtitle->SearchesAfterSeek())
    return;
  auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer.get());
  if (!ffmpeg || ffmpeg->GetDemuxerId() != m_CurrentSubtitle.demuxerId)
    return;
  // Hades: the search reads the file over a connection of its own: not from a server that refused
  // a second connection to a file (XFILE::CHttpSourceMemory), where it would take the player's
  if (XFILE::CHttpSourceMemory::AllowsOneConnectionFor(m_item.GetDynPath()))
  {
    CLog::Log(LOGINFO,
              "CSubtitleSeekSearch: not searched: the server of the video allows one connection to "
              "it, which the player has");
    return;
  }
  CDVDDemuxFFmpeg::MatroskaStream stream;
  if (!ffmpeg->GetMatroskaStream(m_CurrentSubtitle.id, stream))
    return;
  CSubtitleSeekSearch::Target t;
  t.path = m_item.GetDynPath();
  t.size = m_pInputStream->GetLength();
  t.stream = stream.index;
  t.trackStreams = stream.trackStreams;
  t.timeBaseNum = stream.timeBaseNum;
  t.timeBaseDen = stream.timeBaseDen;
  t.startTime = stream.startTime;
  t.streamId = m_CurrentSubtitle.id;
  t.demuxerId = m_CurrentSubtitle.demuxerId;
  t.target = target;
  t.readRate = m_cacheReadRate;
  m_subtitleSearch->Start(t);
}

void CVideoPlayer::DeliverFoundSubtitles()
{
  const double now =
      m_clock.GetClock() + m_State.time_offset - m_VideoPlayerVideo->GetSubtitleDelay();
  m_subtitleSearch->SetClock(now);
  std::vector<DemuxPacket*> found = m_subtitleSearch->Take();
  if (found.empty())
    return;
  // a line is shown while it is on screen: from the target (the clock is set to it at the seek) on
  const double from = std::max(now, m_subtitleSearch->LatestTarget());
  int ended = 0;
  for (DemuxPacket* pkt : found)
  {
    if (pkt->iStreamId == m_CurrentSubtitle.id && pkt->demuxerId == m_CurrentSubtitle.demuxerId)
    {
      UpdateCorrection(pkt, m_offset_pts);
      if (pkt->pts != DVD_NOPTS_VALUE && pkt->pts + pkt->duration > from)
        m_VideoPlayerSubtitle->GiveFound(pkt);
      else
        ended++;
    }
    CDVDDemuxUtils::FreeDemuxPacket(pkt);
  }
  if (ended > 0)
    CLog::Log(LOGINFO,
              "CSubtitleSeekSearch: {} subtitle line(s) found after the seek to {:.3f} s had ended "
              "by the time they were found: not shown",
              ended, m_subtitleSearch->LatestTarget() / DVD_TIME_BASE);
}

void CVideoPlayer::FlushBuffers(double pts, bool accurate, bool sync)
{
  // Hades: the end of a file of the test patterns drains its decoder again after this
  m_hadesStillsDrained = false;
  m_syncStartPtsWait.reset();
  m_syncWait.reset();
#ifdef HAVE_DVBRIDGE
  // Hades: nothing read before the flush is read again after it
  if (m_videoOnly.active)
    EndVideoOnly("the buffers are flushed (a seek)");
#endif
  CLog::Log(LOGDEBUG, "CVideoPlayer::FlushBuffers - flushing buffers");

  // Hades: the reading goes on from elsewhere: the subtitle packets kept for a switch of stream
  // begin again at what is read next
  m_subtitleTracks.Reset();
  // Hades: ... and nothing read before is shown: what is, is read with the offset of now
  OffsetReadAnew();
  // Hades: the sound heard by the speech sync of subtitles starts again elsewhere
  m_speechSync->Flush();

  // Hades: what was read and will not be shown: the BD-J application gets what was held for
  // it now (a seek, a jump), as without presentation timing
  ReleaseAllBdjPresented();

  double startpts;
  if (accurate)
    startpts = pts;
  else
    startpts = DVD_NOPTS_VALUE;

  m_SpeedState.Reset(pts);

  if (sync)
  {
    m_CurrentAudio.inited = false;
    m_CurrentAudio.avsync = CCurrentStream::AV_SYNC_FORCE;
    m_CurrentAudio.starttime = DVD_NOPTS_VALUE;
    m_CurrentVideo.inited = false;
    m_CurrentVideo.avsync = CCurrentStream::AV_SYNC_FORCE;
    m_CurrentVideo.starttime = DVD_NOPTS_VALUE;
    m_CurrentVideo.starttimePending = false;
    m_CurrentSubtitle.inited = false;
    m_CurrentTeletext.inited = false;
    m_CurrentRadioRDS.inited  = false;
  }

  m_CurrentAudio.dts         = DVD_NOPTS_VALUE;
  m_CurrentAudio.replaying = false;
  m_CurrentAudio.startpts    = startpts;
  m_CurrentAudio.packets = 0;

  m_CurrentVideo.dts         = DVD_NOPTS_VALUE;
  m_CurrentVideo.replaying = false;
  m_CurrentVideo.startpts    = startpts;
  m_CurrentVideo.packets = 0;

  m_CurrentSubtitle.dts      = DVD_NOPTS_VALUE;
  m_CurrentSubtitle.startpts = startpts;
  m_CurrentSubtitle.packets = 0;

  m_CurrentTeletext.dts      = DVD_NOPTS_VALUE;
  m_CurrentTeletext.startpts = startpts;
  m_CurrentTeletext.packets = 0;

  m_CurrentRadioRDS.dts      = DVD_NOPTS_VALUE;
  m_CurrentRadioRDS.startpts = startpts;
  m_CurrentRadioRDS.packets = 0;

  m_CurrentAudioID3.dts = DVD_NOPTS_VALUE;
  m_CurrentAudioID3.startpts = startpts;
  m_CurrentAudioID3.packets = 0;

  m_VideoPlayerAudio->Flush(sync);
  m_VideoPlayerVideo->Flush(sync);
  m_VideoPlayerSubtitle->Flush();
  // Hades: the text lines read before the seek that are on screen at its target; the demuxer only
  // reads again from the video keyframe, and the text codecs dropped them all in the flush
  if (pts != DVD_NOPTS_VALUE)
    m_VideoPlayerSubtitle->RecallAfterSeek(pts - m_VideoPlayerVideo->GetSubtitleDelay());
  m_VideoPlayerTeletext->Flush();
  m_VideoPlayerRadioRDS->Flush();
  m_VideoPlayerAudioID3->Flush();
  if (m_discPip) // (Hades)
    m_discPip->Flush();

  // drop queued pre-seek frames to avoid starving RenderManager's buffer pool so post-seek overlays/subtitles do not get dropped
  if (sync)
    m_renderManager.DiscardBuffer();

  if (m_playSpeed == DVD_PLAYSPEED_NORMAL || m_playSpeed == DVD_PLAYSPEED_PAUSE ||
      m_processInfo->IsTempoAllowed(static_cast<float>(m_playSpeed) / DVD_PLAYSPEED_NORMAL))
  {
    // make sure players are properly flushed, should put them in stalled state
    // Hades: only the stream players whose stream is open take part. One whose stream is not open
    // has no queue (Put() refuses the message: MSGQ_NOT_INITIALIZED) and no thread to answer, and
    // this waited the whole second of the message for it (measured on the host with this code:
    // 1000 ms, against 5 ms with the open one alone): at each seek of a file with no audio or no
    // video, and at each flush while a disc changes playlists. Found by CroqueMr (CB1).
    unsigned int sources = 0;
    if (m_VideoPlayerAudio->IsInited())
      sources |= SYNCSOURCE_AUDIO;
    if (m_VideoPlayerVideo->IsInited())
      sources |= SYNCSOURCE_VIDEO;
    if (sources != 0)
    {
      auto msg = std::make_shared<CDVDMsgGeneralSynchronize>(1s, sources);
      if (sources & SYNCSOURCE_AUDIO)
        m_VideoPlayerAudio->SendMessage(msg, 1);
      if (sources & SYNCSOURCE_VIDEO)
        m_VideoPlayerVideo->SendMessage(msg, 1);
      msg->Wait(m_bStop, 0);
    }
    // (in the log when the players left out change)
    const unsigned int notOpen = ~sources & (SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO);
    if (notOpen != m_flushNotOpenTold)
    {
      m_flushNotOpenTold = notOpen;
      if (notOpen != 0)
        CLog::Log(LOGINFO,
                  "VideoPlayer: a flush of the buffers does not wait for the {} player, whose "
                  "stream is not open (it waited 1 s for it before)",
                  notOpen == SYNCSOURCE_AUDIO   ? "audio"
                  : notOpen == SYNCSOURCE_VIDEO ? "video"
                                                : "audio and the video");
    }

    // purge any pending PLAYER_STARTED messages
    m_messenger.Flush(CDVDMsg::PLAYER_STARTED);

    // we should now wait for init cache
    SetCaching(CACHESTATE_FLUSH);
    if (sync)
    {
      m_CurrentAudio.syncState = IDVDStreamPlayer::SYNC_STARTING;
      m_CurrentVideo.syncState = IDVDStreamPlayer::SYNC_STARTING;
    }
  }

  if(pts != DVD_NOPTS_VALUE && sync)
    m_clock.Discontinuity(pts);
  // Hades: the text lines on screen at the target that are stored before where the demuxer reads
  // again: looked for in the file on a thread of their own (SubtitleSeekSearch.h)
  if (pts != DVD_NOPTS_VALUE && sync)
    StartSubtitleSearch(pts - m_VideoPlayerVideo->GetSubtitleDelay());
  else
    m_subtitleSearch->Stop();
  UpdatePlayState(0);

  m_demuxerSpeed = DVD_PLAYSPEED_NORMAL;
  if (m_pDemuxer)
    m_pDemuxer->SetSpeed(DVD_PLAYSPEED_NORMAL);
}

// since we call ffmpeg functions to decode, this is being called in the same thread as ::Process() is
int CVideoPlayer::OnDiscNavResult(void* pData, int iMessage)
{
  if (!m_pInputStream)
    return 0;

#if defined(HAVE_LIBBLURAY)
  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
  {
    switch (iMessage)
    {
    case BD_EVENT_MENU_OVERLAY:
      m_overlayContainer.ProcessAndAddOverlayIfValid(
          *static_cast<std::shared_ptr<CDVDOverlay>*>(pData));
      break;
    case BD_EVENT_SECONDARY_VIDEO:
    {
      // Hades: the picture-in-picture commentary, on, off or another: taken by UpdateDiscPip()
      std::unique_lock lock(m_discPipSection);
      m_discPipState = *static_cast<const KODI::BLURAYPIP::State*>(pData);
      m_discPipTold = true;
      break;
    }
    case BD_EVENT_MENU:
      // Interactive menu visible?
      if (*static_cast<uint32_t*>(pData) == false)
      {
        m_dvd.state = DVDSTATE_NORMAL;
        m_dvd.iDVDStillTime = 0ms;
        CLog::Log(LOGDEBUG, "BD_EVENT_MENU - libbluray leave menu (DVDSTATE_NORMAL)");
      }
      else
      {
        // The disc may open a menu itself, so close the player controls as ShowVideoMenu does
        CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnMenu");
      }
      break;
    case BD_EVENT_BDJ_PRESENTATION_STAMP:
    {
      if (!pData)
      {
        // the input stream waits inside the read for the BD-J application
        ReleaseBdjPresented(true);
        break;
      }
      // stamped with the last packet handed on, which is where the reading is (a little before
      // it, by what the demuxer buffers: released early rather than late). Consecutive stamps at
      // the same time collapse into the newest number.
      const uint32_t seq = *static_cast<const uint32_t*>(pData);
      const double stamp =
          m_CurrentVideo.dts != DVD_NOPTS_VALUE ? m_CurrentVideo.dts : m_CurrentAudio.dts;
      if (!m_bdjStamps.empty() && m_bdjStamps.back().pts == stamp)
        m_bdjStamps.back().seq = seq;
      else
        m_bdjStamps.push_back({stamp, seq});
      break;
    }
    case BD_EVENT_PLAYLIST_STOP:
      m_dvd.state = DVDSTATE_NORMAL;
      m_dvd.iDVDStillTime = 0ms;
      // while the demuxer is being opened no streams are open yet, and a queued flush would only
      // discard the first packets of the streams opened next. The subtitle player isn't closed
      // on a stream change, so its overlays are flushed now.
      if (m_CurrentAudio.id >= 0 || m_CurrentVideo.id >= 0)
        m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_FLUSH));
      else
        m_VideoPlayerSubtitle->Flush();
      break;
    case BD_EVENT_AUDIO_STREAM:
      m_dvd.iSelectedAudioStream = *static_cast<int*>(pData);
      break;

    case BD_EVENT_PG_TEXTST_STREAM:
      m_dvd.iSelectedSPUStream = *static_cast<int*>(pData);
      break;
    case BD_EVENT_PG_TEXTST:
    {
      bool enable = (*static_cast<int*>(pData) != 0);
      // Hades: the disc says whether its own subtitles show (at every playlist start, and when its
      // menu or application sets it). An external subtitle (a file, or one an add-on gave) is not
      // the disc's: it stays as the user set it
      const int source = STREAM_SOURCE_MASK(m_CurrentSubtitle.source);
      if (source == STREAM_SOURCE_DEMUX_SUB || source == STREAM_SOURCE_TEXT)
      {
        CLog::Log(LOGINFO,
                  "CVideoPlayer::OnDiscNavResult - the disc turns its subtitles {}: not applied to "
                  "the external subtitle shown",
                  enable ? "on" : "off");
        break;
      }
      m_VideoPlayerVideo->EnableSubtitle(enable);
      // Kept with the menu's stream choices (see UpdateContentState), so that the disc played
      // without its menu shows what the menu chose
      if (std::static_pointer_cast<CDVDInputStreamBluray>(m_pInputStream)->GetSupportedMenuType() ==
          MenuType::NATIVE)
        m_processInfo->GetVideoSettingsLocked().SetSubtitleVisible(enable);
    }
    break;
    case BD_EVENT_STILL_TIME:
    {
      if (m_dvd.state != DVDSTATE_STILL)
      {
        // else notify the player we have received a still frame

        m_dvd.iDVDStillTime = std::chrono::milliseconds(*static_cast<int*>(pData));
        m_dvd.iDVDStillStartTime = std::chrono::steady_clock::now();

        if (m_dvd.iDVDStillTime > 0ms)
          m_dvd.iDVDStillTime *= 1000;

        /* adjust for the output delay in the video queue */
        std::chrono::milliseconds time = 0ms;
        if (m_CurrentVideo.stream && m_dvd.iDVDStillTime > 0ms)
        {
          time = std::chrono::milliseconds(
              static_cast<int>(m_VideoPlayerVideo->GetOutputDelay() / (DVD_TIME_BASE / 1000)));
          if (time < 10000ms && time > 0ms)
            m_dvd.iDVDStillTime += time;
        }
        m_dvd.state = DVDSTATE_STILL;
        CLog::Log(LOGDEBUG, "BD_EVENT_STILL_TIME - waiting {} msec, with delay of {} msec",
                  m_dvd.iDVDStillTime.count(), time.count());
      }
    }
    break;
    case BD_EVENT_STILL:
    {
      bool on = static_cast<bool>(*static_cast<int*>(pData));
      if (on && m_dvd.state != DVDSTATE_STILL)
      {
        m_dvd.state = DVDSTATE_STILL;
        m_dvd.iDVDStillStartTime = std::chrono::steady_clock::now();
        m_dvd.iDVDStillTime = 0ms;
        CLog::Log(LOGDEBUG, "CDVDPlayer::OnDVDNavResult - libbluray DVDSTATE_STILL start");
      }
      else if (!on && m_dvd.state == DVDSTATE_STILL)
      {
        m_dvd.state = DVDSTATE_NORMAL;
        m_dvd.iDVDStillStartTime = {};
        m_dvd.iDVDStillTime = 0ms;
        CLog::Log(LOGDEBUG, "CDVDPlayer::OnDVDNavResult - libbluray DVDSTATE_STILL end");
      }
    }
    break;
    case BD_EVENT_MENU_ERROR:
    {
      m_dvd.state = DVDSTATE_NORMAL;
      CLog::Log(LOGDEBUG, "CVideoPlayer::OnDiscNavResult - libbluray menu not supported (DVDSTATE_NORMAL)");
      CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnBlurayMenuError");
    }
    break;
    case BD_EVENT_ENC_ERROR:
    {
      m_dvd.state = DVDSTATE_NORMAL;
      CLog::Log(LOGDEBUG, "CVideoPlayer::OnDiscNavResult - libbluray the disc/file is encrypted and can't be played (DVDSTATE_NORMAL)");
      CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player,
                                                         "OnBlurayEncryptedError");
    }
    break;
    case BD_EVENT_DISCONTINUITY:
      CLog::Log(LOGDEBUG,
                "CVideoPlayer::OnDiscNavResult - libbluray discontinuity detected (DEMUXER_RESET)");
      m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::DEMUXER_RESET));
      break;
    default:
      break;
    }

    return 0;
  }
#endif

  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
  {
    std::shared_ptr<CDVDInputStreamNavigator> pStream = std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);

    switch (iMessage)
    {
    case DVDNAV_STILL_FRAME:
      {
        //CLog::Log(LOGDEBUG, "DVDNAV_STILL_FRAME");

        dvdnav_still_event_t *still_event = static_cast<dvdnav_still_event_t*>(pData);
        // should wait the specified time here while we let the player running
        // after that call dvdnav_still_skip(m_dvdnav);

        if (m_dvd.state != DVDSTATE_STILL)
        {
          // else notify the player we have received a still frame

          if(still_event->length < 0xff)
            m_dvd.iDVDStillTime = std::chrono::seconds(still_event->length);
          else
            m_dvd.iDVDStillTime = 0ms;

          m_dvd.iDVDStillStartTime = std::chrono::steady_clock::now();

          /* adjust for the output delay in the video queue */
          std::chrono::milliseconds time = 0ms;
          if (m_CurrentVideo.stream && m_dvd.iDVDStillTime > 0ms)
          {
            time = std::chrono::milliseconds(
                static_cast<int>(m_VideoPlayerVideo->GetOutputDelay() / (DVD_TIME_BASE / 1000)));
            if (time < 10000ms && time > 0ms)
              m_dvd.iDVDStillTime += time;
          }
          m_dvd.state = DVDSTATE_STILL;
          CLog::Log(LOGDEBUG, "DVDNAV_STILL_FRAME - waiting {} sec, with delay of {} msec",
                    still_event->length, time.count());
        }
        return NAVRESULT_HOLD;
      }
      break;
    case DVDNAV_SPU_CLUT_CHANGE:
      {
        m_VideoPlayerSubtitle->SendMessage(
            std::make_shared<CDVDMsgSubtitleClutChange>((uint8_t*)pData));
      }
      break;
    case DVDNAV_SPU_STREAM_CHANGE:
      {
        dvdnav_spu_stream_change_event_t* event = static_cast<dvdnav_spu_stream_change_event_t*>(pData);

        int iStream = event->physical_wide;
        bool visible = !(iStream & 0x80);

        SetSubtitleVisibleInternal(visible);

        if (iStream >= 0)
          m_dvd.iSelectedSPUStream = (iStream & ~0x80);
        else
          m_dvd.iSelectedSPUStream = -1;

        m_CurrentSubtitle.stream = NULL;
      }
      break;
    case DVDNAV_AUDIO_STREAM_CHANGE:
      {
        dvdnav_audio_stream_change_event_t* event = static_cast<dvdnav_audio_stream_change_event_t*>(pData);
        // Tell system what audiostream should be opened by default
        m_dvd.iSelectedAudioStream = event->physical;
        m_CurrentAudio.stream = NULL;
      }
      break;
    case DVDNAV_HIGHLIGHT:
      {
        //dvdnav_highlight_event_t* pInfo = (dvdnav_highlight_event_t*)pData;
        int iButton = pStream->GetCurrentButton();
        CLog::Log(LOGDEBUG, "DVDNAV_HIGHLIGHT: Highlight button {}", iButton);
        m_VideoPlayerSubtitle->UpdateOverlayInfo(std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream), LIBDVDNAV_BUTTON_NORMAL);
      }
      break;
    case DVDNAV_VTS_CHANGE:
      {
        //dvdnav_vts_change_event_t* vts_change_event = (dvdnav_vts_change_event_t*)pData;
        CLog::Log(LOGDEBUG, "DVDNAV_VTS_CHANGE");

        //Make sure we clear all the old overlays here, or else old forced items are left.
        m_overlayContainer.Clear();

        //Force an aspect ratio that is set in the dvdheaders if available
        m_CurrentVideo.hint.aspect = static_cast<double>(pStream->GetVideoAspectRatio());
        if( m_VideoPlayerVideo->IsInited() )
          m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgDouble>(
              CDVDMsg::VIDEO_SET_ASPECT, m_CurrentVideo.hint.aspect));

        m_SelectionStreams.Clear(StreamType::NONE, STREAM_SOURCE_NAV);
        m_SelectionStreams.Update(m_pInputStream, m_pDemuxer.get());
        UpdateContent();

        return NAVRESULT_HOLD;
      }
      break;
    case DVDNAV_CELL_CHANGE:
      {
        //dvdnav_cell_change_event_t* cell_change_event = (dvdnav_cell_change_event_t*)pData;
        CLog::Log(LOGDEBUG, "DVDNAV_CELL_CHANGE");

        if (m_dvd.state != DVDSTATE_STILL)
          m_dvd.state = DVDSTATE_NORMAL;

        // A title can change without the demuxer being reopened, so record it here too
        SaveInputStreamState();
      }
      break;
    case DVDNAV_NAV_PACKET:
      {
          //pci_t* pci = (pci_t*)pData;

          // this should be possible to use to make sure we get
          // seamless transitions over these boundaries
          // if we remember the old vobunits boundaries
          // when a packet comes out of demuxer that has
          // pts values outside that boundary, it belongs
          // to the new vobunit, which has new timestamps
          UpdatePlayState(0);
      }
      break;
    case DVDNAV_HOP_CHANNEL:
      {
        // This event is issued whenever a non-seamless operation has been executed.
        // Applications with fifos should drop the fifos content to speed up responsiveness.
        CLog::Log(LOGDEBUG, "DVDNAV_HOP_CHANNEL");
        if(m_dvd.state == DVDSTATE_SEEK)
          m_dvd.state = DVDSTATE_NORMAL;
        else
        {
          bool sync = !IsInMenuInternal();
          FlushBuffers(DVD_NOPTS_VALUE, false, sync);
          m_dvd.syncClock = true;
          m_dvd.state = DVDSTATE_NORMAL;
          if (m_pDemuxer)
            m_pDemuxer->Flush();
        }

        return NAVRESULT_ERROR;
      }
      break;
    case DVDNAV_STOP:
      {
        CLog::Log(LOGDEBUG, "DVDNAV_STOP");
        m_dvd.state = DVDSTATE_NORMAL;
      }
      break;
    case DVDNAV_ERROR:
      {
        CLog::Log(LOGDEBUG, "DVDNAV_ERROR");
        m_dvd.state = DVDSTATE_NORMAL;
        CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player,
                                                           "OnPlaybackFailed");
      }
      break;
    default:
    {}
      break;
    }
  }
  return NAVRESULT_NOP;
}

void CVideoPlayer::GetVideoResolution(unsigned int &width, unsigned int &height)
{
  RESOLUTION_INFO res = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  width = res.iWidth;
  height = res.iHeight;
}

bool CVideoPlayer::OnAction(const CAction &action)
{
#define THREAD_ACTION(action) \
  do \
  { \
    if (!IsCurrentThread()) \
    { \
      m_messenger.Put( \
          std::make_shared<CDVDMsgType<CAction>>(CDVDMsg::GENERAL_GUI_ACTION, action)); \
      return true; \
    } \
  } while (false)

  std::shared_ptr<CDVDInputStream::IMenus> pMenus = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);
  if (pMenus)
  {
    if (m_dvd.state == DVDSTATE_STILL && m_dvd.iDVDStillTime != 0ms &&
        pMenus->GetTotalButtons() == 0)
    {
      switch(action.GetID())
      {
        case ACTION_NEXT_ITEM:
        case ACTION_MOVE_RIGHT:
        case ACTION_MOVE_UP:
        case ACTION_SELECT_ITEM:
          {
            THREAD_ACTION(action);
            /* this will force us out of the stillframe */
            CLog::Log(LOGDEBUG, "{} - User asked to exit stillframe", __FUNCTION__);
            m_dvd.iDVDStillStartTime = {};
            m_dvd.iDVDStillTime = 1ms;
          }
          return true;
      }
    }


    switch (action.GetID())
    {
/* this code is disabled to allow switching playlist items (dvdimage "stacks") */
#if 0
    case ACTION_PREV_ITEM:  // SKIP-:
      {
        THREAD_ACTION(action);
        CLog::Log(LOGDEBUG, " - pushed prev");
        pMenus->OnPrevious();
        m_processInfo->SeekFinished(0);
        return true;
      }
      break;
    case ACTION_NEXT_ITEM:  // SKIP+:
      {
        THREAD_ACTION(action);
        CLog::Log(LOGDEBUG, " - pushed next");
        pMenus->OnNext();
        m_processInfo->SeekFinished(0);
        return true;
      }
      break;
#endif
    case ACTION_SHOW_VIDEOMENU:   // start button
      {
        THREAD_ACTION(action);
        CLog::LogF(LOGDEBUG, "Trying to go to the menu");
        if (pMenus->OnMenu())
        {
          if (m_playSpeed == DVD_PLAYSPEED_PAUSE)
          {
            SetPlaySpeed(DVD_PLAYSPEED_NORMAL);
            m_callback.OnPlayBackResumed();
          }

          // Let everyone know that we've gone to the menu
          CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnMenu");
        }
        return true;
      }
      break;
    }

    if (pMenus->IsInMenu())
    {
      switch (action.GetID())
      {
      case ACTION_NEXT_ITEM:
        THREAD_ACTION(action);
        CLog::Log(LOGDEBUG, " - pushed next in menu, stream will decide");
        // (Hades: from the chapter asked for while a step to it is under way, m_chapterTarget)
        if (const int from = m_chapterTarget.From(GetChapter());
            pMenus->CanSeek() && GetChapterCount() > 0 && from < GetChapterCount())
        {
          m_chapterTarget.Asked(from + 1);
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(from + 1));
        }
        else
          pMenus->OnNext();

        m_processInfo->SeekFinished(0);
        return true;
      case ACTION_PREV_ITEM:
        THREAD_ACTION(action);
        CLog::Log(LOGDEBUG, " - pushed prev in menu, stream will decide");
        if (pMenus->CanSeek() && GetChapterCount() > 0 && GetChapter() > 0)
        {
          const int previous = PreviousChapterOfStep();
          m_chapterTarget.Asked(previous);
          m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(previous));
        }
        else
          pMenus->OnPrevious();

        m_processInfo->SeekFinished(0);
        return true;
      case ACTION_PREVIOUS_MENU:
      case ACTION_NAV_BACK:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - menu back");
          pMenus->OnBack();
        }
        break;
      case ACTION_MOVE_LEFT:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move left");
          pMenus->OnLeft();
        }
        break;
      case ACTION_MOVE_RIGHT:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move right");
          pMenus->OnRight();
        }
        break;
      case ACTION_MOVE_UP:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move up");
          pMenus->OnUp();
        }
        break;
      case ACTION_MOVE_DOWN:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - move down");
          pMenus->OnDown();
        }
        break;

      case ACTION_MOUSE_MOVE:
      case ACTION_MOUSE_LEFT_CLICK:
        {
          CRect rs, rd, rv;
          m_renderManager.GetVideoRect(rs, rd, rv);
          CPoint pt(action.GetAmount(), action.GetAmount(1));
          if (!rd.PtInRect(pt))
            return false; // out of bounds
          THREAD_ACTION(action);
          // convert to video coords...
          pt -= CPoint(rd.x1, rd.y1);
          pt.x *= rs.Width() / rd.Width();
          pt.y *= rs.Height() / rd.Height();
          pt += CPoint(rs.x1, rs.y1);
          if (action.GetID() == ACTION_MOUSE_LEFT_CLICK)
          {
            if (pMenus->OnMouseClick(pt))
              return true;
            else
            {
              CServiceBroker::GetAppMessenger()->PostMsg(
                  TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                  static_cast<void*>(new CAction(ACTION_TRIGGER_OSD)));
              return false;
            }
          }
          return pMenus->OnMouseMove(pt);
        }
        break;
      case ACTION_SELECT_ITEM:
        {
          THREAD_ACTION(action);
          CLog::Log(LOGDEBUG, " - button select");
          // show button pushed overlay
          if(m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD))
            m_VideoPlayerSubtitle->UpdateOverlayInfo(std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream), LIBDVDNAV_BUTTON_CLICKED);

          pMenus->ActivateButton();
        }
        break;
        case ACTION_TELETEXT_RED:
        case ACTION_TELETEXT_GREEN:
        case ACTION_TELETEXT_YELLOW:
        case ACTION_TELETEXT_BLUE:
        {
          // Hades: in a disc menu the colour keys of the remote are "Red", "Green", "Yellow" and
          // "Blue" (the VideoMenu keymap). They go to a disc that uses them (a BD-J title, whose
          // application may ask for them); any other disc menu leaves them to what they did there
          // before: the action of the global keymap for the same button, decided here, before the
          // key goes to the thread that plays
#if defined(HAVE_LIBBLURAY)
          const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInputStream);
          if (bluray && bluray->TakesColourKeys())
          {
            THREAD_ACTION(action);
            bluray->ColourKey(action.GetID() - ACTION_TELETEXT_RED);
            return true;
          }
#endif
          const CAction global = CServiceBroker::GetInputManager().GetAction(
              -1, CKey(action.GetButtonCode(), 0u), false);
          if (global.GetID() == ACTION_NONE)
            return false;
          CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                                                     static_cast<void*>(new CAction(global)));
          return true;
        }
      case REMOTE_0:
      case REMOTE_1:
      case REMOTE_2:
      case REMOTE_3:
      case REMOTE_4:
      case REMOTE_5:
      case REMOTE_6:
      case REMOTE_7:
      case REMOTE_8:
      case REMOTE_9:
        {
          THREAD_ACTION(action);
          // Offset from key codes back to button number
          int button = action.GetID() - REMOTE_0;
          CLog::Log(LOGDEBUG, " - button pressed {}", button);
          pMenus->SelectButton(button);
        }
       break;
      default:
        return false;
        break;
      }
      return true; // message is handled
    }
  }

  pMenus.reset();

  switch (action.GetID())
  {
    case ACTION_NEXT_ITEM:
      // (Hades: from the chapter asked for while a step to it is under way, m_chapterTarget: two
      // presses in a row went to the same chapter)
      if (const int from = m_chapterTarget.From(GetChapter());
          GetChapter() > 0 && from < GetChapterCount())
      {
        m_chapterTarget.Asked(from + 1);
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(from + 1));
        m_processInfo->SeekFinished(0);
        return true;
      }
      else if (SeekScene(Direction::FORWARD))
        return true;
      else
        break;
    case ACTION_PREV_ITEM:
      if (GetChapter() > 0)
      {
        const int previous = PreviousChapterOfStep();
        m_chapterTarget.Asked(previous);
        m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(previous));
        m_processInfo->SeekFinished(0);
        return true;
      }
      else if (SeekScene(Direction::BACKWARD))
        return true;
      else
        break;
    case ACTION_TOGGLE_COMMSKIP:
      m_SkipCommercials = !m_SkipCommercials;
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::Player, "OnToggleSkipCommercials", CVariant{m_SkipCommercials});
      break;

    case ACTION_DISC_COMMENTARY: // (Hades)
      THREAD_ACTION(action);
      NextDiscCommentary();
      return true;

    case ACTION_PLAYER_DEBUG:
      m_renderManager.ToggleDebug();
      break;
    case ACTION_PLAYER_DEBUG_VIDEO:
      m_renderManager.ToggleDebugVideo();
      break;

    case ACTION_PLAYER_PROCESS_INFO:
      CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnProcessInfo");
      return true;
  }

  // return false to inform the caller we didn't handle the message
  return false;
}

bool CVideoPlayer::IsInMenuInternal() const
{
  std::shared_ptr<CDVDInputStream::IMenus> pStream = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);
  if (pStream)
  {
    if (m_dvd.state == DVDSTATE_STILL)
      return true;
    else
      return pStream->IsInMenu();
  }
  return false;
}


bool CVideoPlayer::IsInMenu() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.isInMenu;
}

MenuType CVideoPlayer::GetSupportedMenuType() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.menuType;
}

std::string CVideoPlayer::GetPlayerState()
{
  std::unique_lock lock(m_StateSection);
  return m_State.player_state;
}

bool CVideoPlayer::SetPlayerState(const std::string& state)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetState>(state));
  return true;
}

int CVideoPlayer::GetChapterCount() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.chapters.size();
}

int CVideoPlayer::GetChapter() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.chapter;
}

void CVideoPlayer::GetChapterName(std::string& strChapterName, int chapterIdx) const
{
  std::unique_lock lock(m_StateSection);
  if (chapterIdx == -1 && m_State.chapter > 0 && m_State.chapter <= (int) m_State.chapters.size())
    strChapterName = m_State.chapters[m_State.chapter - 1].first;
  else if (chapterIdx > 0 && chapterIdx <= (int) m_State.chapters.size())
    strChapterName = m_State.chapters[chapterIdx - 1].first;
}

int CVideoPlayer::SeekChapter(int iChapter)
{
  if (GetChapter() > 0)
  {
    if (iChapter < 0)
      iChapter = 0;
    if (iChapter > GetChapterCount())
      return 0;

    // Seek to the chapter.
    m_chapterTarget.Asked(std::max(1, iChapter)); // (Hades)
    m_messenger.Put(std::make_shared<CDVDMsgPlayerSeekChapter>(iChapter));
    SynchronizeDemuxer();
  }

  return 0;
}

int64_t CVideoPlayer::GetChapterPos(int chapterIdx) const
{
  std::unique_lock lock(m_StateSection);
  if (chapterIdx > 0 && chapterIdx <= static_cast<int>(m_State.chapters.size()))
    return std::chrono::round<std::chrono::seconds>(m_State.chapters[chapterIdx - 1].second)
        .count();

  return -1;
}

std::optional<std::chrono::milliseconds> CVideoPlayer::GetChapterPosMs(int chapterIdx) const
{
  std::unique_lock lock(m_StateSection);
  if (chapterIdx > 0 && chapterIdx <= static_cast<int>(m_State.chapters.size()))
    return m_State.chapters[chapterIdx - 1].second;

  return std::nullopt;
}

int CVideoPlayer::ToRawChapter(int visibleChapter) const
{
  std::unique_lock lock(m_StateSection);
  if (visibleChapter > 0 && visibleChapter <= static_cast<int>(m_State.rawChapters.size()))
    return m_State.rawChapters[visibleChapter - 1];

  return visibleChapter;
}

int CVideoPlayer::PreviousChapterOfStep()
{
  // (at the start of the chapter asked for, within the 5 seconds of GetPreviousChapter())
  const int asked = m_chapterTarget.From(0);
  return asked > 0 ? std::max(1, asked - 1) : std::max(1, GetPreviousChapter());
}

int CVideoPlayer::GetPreviousChapter()
{
  // 5-second grace period from chapter start to skip backwards to previous chapter
  // Afterwards skip to start of current chapter.
  const int chapter = GetChapter();

  // Hades: a chapter of the test patterns is a pattern: back is always the pattern before
  if (m_hadesPatterns)
    return chapter > 1 ? chapter - 1 : chapter;

  if (chapter > 0 && (GetTime() < (GetChapterPos(chapter) + 5) * 1000))
    return chapter - 1;
  else
    return chapter;
}

bool CVideoPlayer::HasBookmarks() const
{
  std::unique_lock lock(m_StateSection);
  return !m_State.m_bookmarks.empty();
}

std::vector<std::chrono::milliseconds> CVideoPlayer::GetBookmarks() const
{
  std::unique_lock lock(m_StateSection);
  return m_State.m_bookmarks;
}

void CVideoPlayer::SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
{
  std::unique_lock lock(m_StateSection);
  m_State.m_bookmarks = bookmarks;
  CServiceBroker::GetDataCacheCore().SetBookmarks(bookmarks);
}

int CVideoPlayer::GetPreviousBookmark(std::chrono::milliseconds ts)
{
  std::unique_lock lock(m_StateSection);
  std::vector<std::chrono::milliseconds> bookmarks = m_State.m_bookmarks;

  if (bookmarks.empty())
    return -1;

  // Add grace period of 5 seconds to make it easier to skip backwards through bookmarks
  //! @todo reduce to 2 seconds if seek accuracy can be improved
  const std::chrono::milliseconds adjusted_ts = ts - 5s;

  size_t idx{0};
  while (idx < bookmarks.size() && bookmarks[idx] < adjusted_ts)
    ++idx;

  return idx > 0 ? static_cast<int>(idx) - 1 : -1;
}

int CVideoPlayer::GetNextBookmark(std::chrono::milliseconds ts)
{
  std::unique_lock lock(m_StateSection);
  std::vector<std::chrono::milliseconds> bookmarks = m_State.m_bookmarks;

  if (bookmarks.empty())
    return -1;

  size_t idx{0};
  while (idx < bookmarks.size() && bookmarks[idx] <= ts)
    ++idx;

  return idx < bookmarks.size() ? idx : -1;
}

std::optional<std::chrono::milliseconds> CVideoPlayer::GetBookmarkPos(int idx)
{
  std::unique_lock lock(m_StateSection);
  if (idx >= 0 && static_cast<size_t>(idx) < m_State.m_bookmarks.size())
    return m_State.m_bookmarks[idx];
  else
    return std::nullopt;
}

void CVideoPlayer::AddSubtitle(const std::string& strSubPath)
{
  m_messenger.Put(
      std::make_shared<CDVDMsgType<std::string>>(CDVDMsg::SUBTITLE_ADDFILE, strSubPath));
}

bool CVideoPlayer::IsCaching() const
{
  std::unique_lock lock(m_StateSection);
  return !m_State.isInMenu && m_State.caching;
}

int CVideoPlayer::GetCacheLevel() const
{
  std::unique_lock lock(m_StateSection);
  return (int)(m_State.cache_level * 100);
}

double CVideoPlayer::GetQueueTime()
{
  int a = m_VideoPlayerAudio->GetLevel();
  int v = m_processInfo->GetLevelVQ();
  return std::max(a, v) * m_messageQueueTimeSize * 1000.0 / 100.0;
}

int CVideoPlayer::AddSubtitleFile(const std::string& filename, const std::string& subfilename)
{
  std::string ext = URIUtils::GetExtension(filename);
  std::string vobsubfile = subfilename;
  if (ext == ".idx" || ext == ".sup")
  {
    std::shared_ptr<CDVDDemux> pDemux;
    if (ext == ".idx")
    {
      if (vobsubfile.empty())
      {
        // find corresponding .sub (e.g. in case of manually selected .idx sub)
        vobsubfile = CUtil::GetVobSubSubFromIdx(filename);
        if (vobsubfile.empty())
          return -1;
      }

      auto pDemuxVobsub = std::make_shared<CDVDDemuxVobsub>();
      if (!pDemuxVobsub->Open(filename, STREAM_SOURCE_NONE, vobsubfile))
        return -1;

      m_SelectionStreams.Update(nullptr, pDemuxVobsub.get(), vobsubfile);
      pDemux = pDemuxVobsub;
    }
    else // .sup file
    {
      CFileItem item(filename, false);
      std::shared_ptr<CDVDInputStream> pInput;
      pInput = CDVDFactoryInputStream::CreateInputStream(nullptr, item);
      if (!pInput || !pInput->Open())
        return -1;

      auto pDemuxFFmpeg = std::make_shared<CDVDDemuxFFmpeg>();
      if (!pDemuxFFmpeg->Open(pInput, false))
        return -1;

      m_SelectionStreams.Update(nullptr, pDemuxFFmpeg.get(), filename);
      pDemux = pDemuxFFmpeg;
    }

    ExternalStreamInfo info = CUtil::GetExternalStreamDetailsFromFilename(
        m_item.GetDynPath(), filename,
        m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag() : nullptr);

    for (auto sub : pDemux->GetStreams())
    {
      if (sub->type != StreamType::SUBTITLE)
        continue;

      int index = m_SelectionStreams.TypeIndexOf(
          StreamType::SUBTITLE, m_SelectionStreams.Source(STREAM_SOURCE_DEMUX_SUB, filename),
          sub->demuxerId, sub->uniqueId);
      SelectionStream& stream = m_SelectionStreams.Get(StreamType::SUBTITLE, index);

      if (stream.name.empty())
        stream.name = info.name;

      if (stream.language.IsEmpty())
        stream.language = info.language;

      if (static_cast<StreamFlags>(info.flag) != StreamFlags::FLAG_NONE)
        stream.flags = static_cast<StreamFlags>(info.flag);
    }

    UpdateContent();
    // the demuxer id is unique
    m_subtitleDemuxerMap[pDemux->GetDemuxerId()] = pDemux;
    return m_SelectionStreams.TypeIndexOf(
        StreamType::SUBTITLE, m_SelectionStreams.Source(STREAM_SOURCE_DEMUX_SUB, filename),
        pDemux->GetDemuxerId(), 0);
  }

  if(ext == ".sub")
  {
    // if this looks like vobsub file (i.e. .idx found), add it as such
    std::string vobsubidx = CUtil::GetVobSubIdxFromSub(filename);
    if (!vobsubidx.empty())
      return AddSubtitleFile(vobsubidx, filename);
  }

  SelectionStream s;
  s.source   = m_SelectionStreams.Source(STREAM_SOURCE_TEXT, filename);
  s.type = StreamType::SUBTITLE;
  s.id       = 0;
  s.filename = filename;
  ExternalStreamInfo info = CUtil::GetExternalStreamDetailsFromFilename(
      m_item.GetDynPath(), filename, m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag() : nullptr);
  s.name = info.name;
  s.language = info.language;
  if (static_cast<StreamFlags>(info.flag) != StreamFlags::FLAG_NONE)
    s.flags = static_cast<StreamFlags>(info.flag);

  m_SelectionStreams.Update(s);
  UpdateContent();
  return m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, s.source, s.demuxerId, s.id);
}

namespace
{
int CalculateCurrentChapter(
    std::chrono::milliseconds currentTime,
    const std::vector<std::pair<std::string, std::chrono::milliseconds>>& chapters)
{
  // Chapters are assumed to be sorted in increasing timestamp order
  if (chapters.empty() || currentTime < chapters[0].second)
    return 0;

  const std::size_t end = chapters.size() - 1;

  for (std::size_t i = 0; i < end; ++i)
  {
    if (currentTime >= chapters[i].second && currentTime < chapters[i + 1].second)
      return i + 1;
  }
  if (currentTime >= chapters[end].second)
    return static_cast<int>(end + 1);

  return 0;
}

// A chapter is fully cut (i.e. not reachable/visible to the user) if its whole
// [start, end) span, on the original (pre-EDL) timeline, is covered by the union of one or
// more contiguous/overlapping EDL CUTs.
bool IsChapterFullyCut(const CEdl& edl,
                       std::chrono::milliseconds chapterStart,
                       std::chrono::milliseconds chapterEnd)
{
  if (!edl.HasCuts())
    return false;

  // GetRawEditList() is sorted ascending by start
  std::chrono::milliseconds covered{chapterStart};
  for (const EDL::Edit& edit : edl.GetRawEditList())
  {
    if (edit.action != EDL::Action::CUT || edit.end <= covered)
      continue;
    if (edit.start > covered)
      break; // gap between cuts - some visible content remains

    covered = edit.end;
    if (covered >= chapterEnd)
      return true;
  }
  return false;
}

// Translate a raw demuxer/inputstream chapter number to the corresponding 1-based visible
// chapter number using a just-built rawChapters map. Returns 0 if rawChapter has no visible
// counterpart (e.g. it was filtered out as fully cut).
int ToVisibleChapter(const std::vector<int>& rawChapters, int rawChapter)
{
  const auto it = std::ranges::find(rawChapters, rawChapter);
  if (it != rawChapters.end())
    return static_cast<int>(std::distance(rawChapters.begin(), it)) + 1;

  return 0;
}
} // namespace

void CVideoPlayer::UpdatePlayState(double timeout)
{
  if (m_State.timestamp != 0 &&
      m_State.timestamp + DVD_MSEC_TO_TIME(timeout) > m_clock.GetAbsoluteClock())
    return;

  SPlayerState state(m_State);

  state.dts = DVD_NOPTS_VALUE;
  if (m_CurrentVideo.dts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentVideo.dts;
  else if (m_CurrentAudio.dts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentAudio.dts;
  else if (m_CurrentVideo.startpts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentVideo.startpts;
  else if (m_CurrentAudio.startpts != DVD_NOPTS_VALUE)
    state.dts = m_CurrentAudio.startpts;

  state.startTime = 0;
  state.timeMin = 0;

  std::shared_ptr<CDVDInputStream::IMenus> pMenu = std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInputStream);

  bool chapterNbEnabled{false};

  if (m_pDemuxer)
  {
    const std::chrono::milliseconds rawStreamLength{DemuxStreamLength()}; // (Hades)

    state.chapters.clear();
    state.rawChapters.clear();
    if (const int chapterCount = m_pDemuxer->GetChapterCount(); chapterCount > 0)
    {
      for (int i = 0, ie = chapterCount; i < ie; ++i)
      {
        const std::chrono::milliseconds rawStart{m_pDemuxer->GetChapterPos(i + 1)};
        // GetStreamLength() returns 0 when the duration is unknown (e.g. live/network
        // streams)
        const std::chrono::milliseconds rawEnd{
            i + 1 < ie ? m_pDemuxer->GetChapterPos(i + 2)
                       : (rawStreamLength > rawStart ? rawStreamLength
                                                     : std::chrono::milliseconds::max())};
        if (IsChapterFullyCut(m_Edl, rawStart, rawEnd))
          continue;

        auto& p = state.chapters.emplace_back(std::string{}, m_Edl.GetTimeWithoutCuts(rawStart));
        m_pDemuxer->GetChapterName(p.first, i + 1);
        state.rawChapters.emplace_back(i + 1);
      }
    }

    if (IsInMenuInternal() && pMenu && !pMenu->CanSeek())
    {
      state.chapter = 0;
    }
    else
    {
      state.chapter = ToVisibleChapter(state.rawChapters, m_pDemuxer->GetChapter());
      chapterNbEnabled = true;
    }

    state.time = DVD_TIME_TO_MSEC(GetCaughtUpClock());

    state.timeMax = static_cast<double>(rawStreamLength.count());
  }

  state.canpause = false;
  state.canseek = false;
  state.cantempo = false;
  state.isInMenu = false;
  state.menuType = MenuType::NONE;

  if (m_pInputStream)
  {
    CDVDInputStream::ITimes* pTimes = m_pInputStream->GetITimes();
    CDVDInputStream::IDisplayTime* pDisplayTime = m_pInputStream->GetIDisplayTime();

    CDVDInputStream::ITimes::Times times;
    const bool haveTimes = pTimes && pTimes->GetTimes(times);

    // Raw (pre-EDL) upper bound of the stream, needed below to tell whether the last
    // chapter is fully contained within a trailing EDL cut.
    std::chrono::milliseconds rawStreamEnd{std::chrono::milliseconds::max()};
    if (haveTimes)
      rawStreamEnd = std::chrono::milliseconds(DVD_TIME_TO_MSEC(times.ptsEnd - times.ptsStart));
    else if (pDisplayTime && pDisplayTime->GetTotalTime() > 0)
      rawStreamEnd = std::chrono::milliseconds(pDisplayTime->GetTotalTime());

    CDVDInputStream::IChapter* pChapter = m_pInputStream->GetIChapter();
    if (pChapter)
    {
      state.chapters.clear();
      state.rawChapters.clear();
      if (const int chapterCount = pChapter->GetChapterCount(); chapterCount > 0)
      {
        for (int i = 0, ie = chapterCount; i < ie; ++i)
        {
          const std::chrono::milliseconds rawStart{pChapter->GetChapterPos(i + 1)};
          const std::chrono::milliseconds rawEnd{i + 1 < ie ? pChapter->GetChapterPos(i + 2)
                                                            : rawStreamEnd};
          if (IsChapterFullyCut(m_Edl, rawStart, rawEnd))
            continue;

          auto& p = state.chapters.emplace_back(std::string{}, m_Edl.GetTimeWithoutCuts(rawStart));
          pChapter->GetChapterName(p.first, i + 1);
          state.rawChapters.emplace_back(i + 1);
        }
      }

      if (IsInMenuInternal() && pMenu && !pMenu->CanSeek())
      {
        state.chapter = 0;
      }
      else
      {
        state.chapter = ToVisibleChapter(state.rawChapters, pChapter->GetChapter());
        chapterNbEnabled = true;
      }
    }

    if (haveTimes)
    {
      state.startTime = times.startTime;
      state.time = (m_clock.GetClock() - times.ptsStart) * 1000 / DVD_TIME_BASE;
      state.timeMax = (times.ptsEnd - times.ptsStart) * 1000 / DVD_TIME_BASE;
      state.timeMin = (times.ptsBegin - times.ptsStart) * 1000 / DVD_TIME_BASE;
      state.time_offset = -times.ptsStart;
    }
    else if (pDisplayTime && pDisplayTime->GetTotalTime() > 0)
    {
      if (state.dts != DVD_NOPTS_VALUE)
      {
        int dispTime = 0;
        if (m_CurrentVideo.id >= 0 && m_CurrentVideo.dispTime)
          dispTime = m_CurrentVideo.dispTime;
        else if (m_CurrentAudio.dispTime)
          dispTime = m_CurrentAudio.dispTime;

        state.time_offset = DVD_MSEC_TO_TIME(dispTime) - state.dts;
      }
      state.time += state.time_offset * 1000 / DVD_TIME_BASE;
      state.timeMax = pDisplayTime->GetTotalTime();
    }
    else
    {
      state.time_offset = 0;
    }

    if (pMenu)
    {
      if (!pMenu->GetState(state.player_state))
        state.player_state = "";

      if (m_dvd.state == DVDSTATE_STILL)
      {
        const auto now = std::chrono::steady_clock::now();
        const auto duration =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - m_dvd.iDVDStillStartTime);
        state.time = duration.count();
        state.timeMax = m_dvd.iDVDStillTime.count();
        state.isInMenu = true;
      }
      else if (IsInMenuInternal())
      {
        state.time = pDisplayTime->GetTime();
        state.isInMenu = true;
        if (!pMenu->CanSeek())
          state.time_offset = 0;
      }
      state.menuType = pMenu->GetSupportedMenuType();
    }

    state.canpause = m_pInputStream->CanPause();

    bool realtime = m_pInputStream->IsRealtime();
    state.cantempo = CanTempo() && !realtime;

    m_processInfo->SetStateRealtime(realtime);
  }

  // Hades: the edition that plays, saved with resume points and bookmarks (EditionSavedPosition())
  if (!pMenu && !m_editionStateTag.empty())
    state.player_state = m_editionStateTag;

  if (m_Edl.HasCuts())
  {
    state.time = static_cast<double>(
        m_Edl.GetTimeWithoutCuts(std::chrono::milliseconds(std::lround(state.time))).count());
    state.timeMax = state.timeMax - static_cast<double>(m_Edl.GetTotalCutTime().count());
  }

  // Attempt to calculate the current chapter from the currently known playing position
  // The current chapter provided by the demuxer/inputstream is ahead by a cache duration most of the time.
  if (chapterNbEnabled)
  {
    const std::chrono::milliseconds currentTime{llrint(state.time)};
    const int playPosChapter = CalculateCurrentChapter(currentTime, state.chapters);

    // Successfully calculated a current chapter from the play position?
    // Overwrite the current chapter reported by the demuxer/inputstream
    if (playPosChapter > 0)
      state.chapter = playPosChapter;
  }

  // Convert to second resolution used outside of VideoPlayer for chapter positions
  std::vector<std::pair<std::string, int64_t>> chapters;
  chapters.reserve(state.chapters.size());
  for (const auto& chapter : state.chapters)
  {
    chapters.emplace_back(chapter.first,
                          std::chrono::round<std::chrono::seconds>(chapter.second).count());
  }

  CServiceBroker::GetDataCacheCore().SetChapters(chapters);

  if (m_caching > CACHESTATE_DONE && m_caching < CACHESTATE_PLAY)
    state.caching = true;
  else
    state.caching = false;

  double queueTime = GetQueueTime();
  CacheInfo cache = GetCachingTimes();

  if (cache.valid)
  {
    // Hades: while the player buffers, how far it got to playing on (FilledToPlay()); the read-ahead
    // level of the cache alone stays at 0 while a slow source sends, and the skin showed nothing
    state.cache_level =
        state.caching ? m_buffering.refill.Level() : std::max(0.0, std::min(1.0, cache.level));
    state.cache_offset = cache.offset;
    state.cache_time = cache.time;
  }
  else
  {
    state.cache_level = std::min(1.0, queueTime / (m_messageQueueTimeSize * 1000.0));
    state.cache_offset = queueTime / state.timeMax;
    state.cache_time = queueTime / 1000.0;
  }

  XFILE::SCacheStatus status;
  const bool cached = m_pInputStream && m_pInputStream->GetCacheStatus(&status);
  PublishSourceRead(cached ? &status : nullptr, queueTime); // (Hades)
  if (cached)
  {
    // Hades: how fast the cache reads while playing, for a search after a seek over the internet
    if (status.currate > 0 && m_caching == CACHESTATE_DONE)
      m_cacheReadRate = status.currate;
    state.cache_bytes = status.forward;
    if(state.timeMax)
      state.cache_bytes += m_pInputStream->GetLength() * (int64_t)(queueTime / state.timeMax);
  }
  else
    state.cache_bytes = 0;

  state.timestamp = m_clock.GetAbsoluteClock();

  if (state.timeMax <= 0)
  {
    state.timeMax = state.time;
    state.timeMin = state.time;
  }
  if (state.timeMin == state.timeMax)
  {
    state.canseek = false;
    state.cantempo = false;
  }
  else
  {
    // A seek that fails moves the time all the same
    state.canseek = !m_pDemuxer || m_pDemuxer->CanSeek();
    state.canpause = true;
  }

  m_processInfo->SetPlayTimes(state.startTime, state.time, state.timeMin, state.timeMax);

  std::unique_lock lock(m_StateSection);
  m_State = state;
  // (Hades: a step to a chapter is over when the state says that chapter plays)
  m_chapterTarget.Reached(state.chapter, std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
  m_stateClock = GetCaughtUpClock();
  lock.unlock();

  // Hades: a card of the test patterns of 3D came up: what must be seen in it, for a moment
  if (m_hadesPatterns && state.chapter != m_hadesCard)
  {
    m_hadesCard = state.chapter;
    const auto* card =
        KODI::PATTERNS3D::IsOne(m_item.GetDynPath()) ? KODI::PATTERNS3D::CardOf(state.chapter) : nullptr;
    if (card)
    {
      const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(card->name),
                                            strings.Get(card->what), 20000, false, TOAST_MESSAGE_TIME,
                                            "hades-patterns-3d");
    }
  }
}

void CVideoPlayer::PublishSourceRead(const XFILE::SCacheStatus* status, double queueMs)
{
  auto& read = m_sourceRead;
  read.counted = status && status->sourceCounted;
  read.bytes = read.counted ? status->sourceBytes : 0;
  read.waitMs = read.counted ? status->sourceWaitMs : 0;
  read.forward = read.left = -1;
  if (status)
  {
    read.forward = static_cast<int64_t>(status->forward);
    const int64_t length = m_pInputStream->GetLength();
    // (a file that has ended is not asked where it is: a seek takes that it has ended away)
    const int64_t position = m_pInputStream->IsEOF() ? length : m_pInputStream->Seek(0, SEEK_CUR);
    if (length > 0 && position >= 0)
      read.left = std::max<int64_t>(0, length - position - read.forward);
  }
  read.queueMs = static_cast<int>(queueMs);
  read.waiting = m_caching != CACHESTATE_DONE;
  read.looks++;
  CServiceBroker::GetDataCacheCore().SetSourceRead(read);
}

double CVideoPlayer::GetCaughtUpClock()
{
  // Let the clock catch up after seek
  const double clock{m_clock.GetClock()};
  if (m_CurrentVideo.startpts != DVD_NOPTS_VALUE && clock < m_CurrentVideo.startpts)
    return m_CurrentVideo.startpts;
  return clock;
}

bool CVideoPlayer::CanTempo()
{
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
}

int64_t CVideoPlayer::GetUpdatedTime()
{
  UpdatePlayState(0);
  return llrint(m_State.time);
}

void CVideoPlayer::SetDynamicRangeCompression(long drc)
{
  m_processInfo->GetVideoSettingsLocked().SetVolumeAmplification(static_cast<float>(drc) / 100);
  m_VideoPlayerAudio->SetDynamicRangeCompression(drc);
}

CVideoSettings CVideoPlayer::GetVideoSettings() const
{
  return m_processInfo->GetVideoSettings();
}

void CVideoPlayer::SetVideoSettings(CVideoSettings& settings)
{
  // The subtitle position is established by the overlay renderer and is not stored per file,
  // so settings loaded for a newly opened file must not overwrite it.
  CVideoSettings vs{settings};
  const CVideoSettings current{m_processInfo->GetVideoSettings()};
  vs.m_subtitleVerticalPosition = current.m_subtitleVerticalPosition;
  vs.m_subtitleVerticalPositionSave = current.m_subtitleVerticalPositionSave;

  m_processInfo->SetVideoSettings(vs);
  m_renderManager.SetVideoSettings(vs);
  m_renderManager.SetDelay(static_cast<int>(vs.m_AudioDelay * 1000.0f));
  m_VideoPlayerVideo->EnableSubtitle(vs.m_SubtitleOn);
  m_VideoPlayerVideo->SetSubtitleDelay(static_cast<int>(-vs.m_SubtitleDelay * DVD_TIME_BASE));
}

namespace
{
//! Hades: the tracks of a type as the settings kept for films see them (FilmMemory.h)
std::vector<KODI::FILMMEMORY::Track> FilmTracks(CSelectionStreams& streams, StreamType type)
{
  std::vector<KODI::FILMMEMORY::Track> tracks;
  for (const auto& stream : streams.Get(type))
    tracks.push_back(KODI::FILMMEMORY::TrackOf(stream));
  KODI::FILMMEMORY::AssignPlaces(tracks);
  return tracks;
}

std::optional<KODI::FILMMEMORY::Track> FilmTrack(const std::vector<KODI::FILMMEMORY::Track>& tracks,
                                                 int index)
{
  for (const auto& track : tracks)
  {
    if (index >= 0 && track.index == index)
      return track;
  }
  return std::nullopt;
}
} // unnamed namespace

void CVideoPlayer::RestoreFilmSettings()
{
  if (!m_film.identity || !m_pDemuxer || !m_pInputStream)
    return;
  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) ||
      m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
  {
    CLog::Log(LOGINFO, "VideoPlayer: a disc keeps its settings for its path, as in Kodi");
    m_film.identity.reset();
    return;
  }
  // the release that plays: its length and its video
  m_film.release = {};
  m_film.release.durationMs = m_pDemuxer->GetStreamLength();
  const auto videos = m_SelectionStreams.Get(StreamType::VIDEO);
  m_film.release.videoStreams = static_cast<int>(videos.size());
  if (!videos.empty())
    m_film.release.picture = KODI::FILMMEMORY::PictureOf(videos.front());
  // the settings kept for its path come first (the queue of the callbacks has them: it holds
  // nothing that waits for this thread); what is kept for the film goes over them
  if (m_film.settingsLoaded && !m_film.settingsLoaded->Wait(5000ms))
  {
    CLog::Log(LOGWARNING,
              "VideoPlayer: the settings kept for the path of this video were not read within "
              "5 s: those kept for the {} are not taken, nor kept again at its end",
              m_film.identity->Describe());
    m_film.identity.reset();
    return;
  }
  m_film.looked = true;
  const auto audio = FilmTracks(m_SelectionStreams, StreamType::AUDIO);
  const auto subtitles = FilmTracks(m_SelectionStreams, StreamType::SUBTITLE);
  const CVideoSettings current = m_processInfo->GetVideoSettings();
  const auto restored = m_callback.RestoreFilmSettings(*m_film.identity, m_film.release, current,
                                                       audio, subtitles);
  if (!restored)
    return;
  m_film.restored = true;
  m_film.subtitleChosen = restored->subtitleChosen;
  CVideoSettings settings = restored->settings;
  SetVideoSettings(settings);
}

void CVideoPlayer::StoreFilmSettings(const CVideoSettings& vs)
{
  if (!m_film.identity || !m_film.looked)
    return;
  // (once for a file)
  m_film.looked = false;
  KODI::FILMMEMORY::Record record;
  record.release = m_film.release;
  record.settings = vs;
  const bool visible = m_VideoPlayerVideo->IsSubtitleEnabled();
  record.settings.m_SubtitleOn = visible;
  // the audio track the user chose; the subtitle track chosen, or else the one open
  record.audio =
      FilmTrack(FilmTracks(m_SelectionStreams, StreamType::AUDIO), vs.m_AudioStream);
  int subtitle = vs.m_SubtitleStream;
  if (subtitle < 0 && m_CurrentSubtitle.id >= 0)
    subtitle = m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, m_CurrentSubtitle.source,
                                              m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id);
  record.subtitle = FilmTrack(FilmTracks(m_SelectionStreams, StreamType::SUBTITLE), subtitle);
  // the user chose the subtitles: a track, or turned them off (Kodi's default has them on, and
  // which track shows is left to the settings), or on or off from what the video started with, or
  // a choice was taken again
  record.subtitleChosen =
      m_film.subtitleChosen || vs.m_SubtitleStream >= 0 ||
      vs.m_SubtitleOn != CMediaSettings::GetInstance().GetDefaultVideoSettings().m_SubtitleOn ||
      visible != m_film.subtitleVisibleAtStart;
  IPlayerCallback* cb = &m_callback;
  const KODI::FILMMEMORY::Identity identity = *m_film.identity;
  const bool restored = m_film.restored;
  m_outboundEvents->Submit([=]() { cb->StoreFilmSettings(identity, record, vs, restored); });
}

void CVideoPlayer::FrameMove()
{
  m_renderManager.FrameMove();
}

void CVideoPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  m_renderManager.Render(clear, 0, alpha, gui);
}

bool CVideoPlayer::CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  return m_renderManager.CompositeVideoCapture(result);
}

void CVideoPlayer::FlushRenderer()
{
  m_renderManager.Flush(true, true);
}

void CVideoPlayer::SetRenderViewMode(int mode, float zoom, float par, float shift, bool stretch)
{
  m_processInfo->GetVideoSettingsLocked().SetViewMode(mode, zoom, par, shift, stretch);
  m_renderManager.SetVideoSettings(m_processInfo->GetVideoSettings());
  m_renderManager.SetViewMode(mode);
}

float CVideoPlayer::GetRenderAspectRatio() const
{
  return m_renderManager.GetAspectRatio();
}

void CVideoPlayer::GetRects(CRect& source, CRect& dest, CRect& view) const
{
  m_renderManager.GetVideoRect(source, dest, view);
}

unsigned int CVideoPlayer::GetOrientation() const
{
  return m_renderManager.GetOrientation();
}

void CVideoPlayer::TriggerUpdateResolution()
{
  std::string stereomode;
  m_renderManager.TriggerUpdateResolution(0, 0, 0, stereomode);
}

bool CVideoPlayer::LeaveDisplay()
{
  // Hades: only what opens again as it was: not the menu of a disc, whose picture comes once, nor
  // the pictures of the test patterns and of a photo, which stay on the screen after their end
  if (!m_HasVideo || m_bAbortRequest || IsInMenu() || m_discMenuOnly || m_hadesPatterns ||
      m_hadesStills)
    return false;
  DisplayLeave none = DisplayLeave::NO;
  if (!m_displayLeave.compare_exchange_strong(none, DisplayLeave::ASKED))
    return false;
  m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_LEAVE_DISPLAY), 1);
  return true;
}

bool CVideoPlayer::HasLeftDisplay()
{
  // Hades: the state of a file that has just been opened: a renderer that is not configured
  // (CloseFile(), OpenFile()). What the one before set up on the output goes with it.
  DisplayLeave closed = DisplayLeave::CLOSED;
  if (m_displayLeave.compare_exchange_strong(closed, DisplayLeave::LEFT))
  {
    m_renderManager.UnInit();
    m_renderManager.PreInit();
  }
  return m_displayLeave == DisplayLeave::LEFT;
}

void CVideoPlayer::TakeDisplay()
{
  DisplayLeave state = DisplayLeave::ASKED;
  if (m_displayLeave.compare_exchange_strong(state, DisplayLeave::NO))
    return; // (the player thread never got to it: it plays on)
  while (state == DisplayLeave::CLOSES || state == DisplayLeave::CLOSED ||
         state == DisplayLeave::LEFT)
  {
    if (m_displayLeave.compare_exchange_strong(state, DisplayLeave::OPENS))
      return;
  }
}

void CVideoPlayer::WaitForDisplay()
{
  DisplayLeave state = DisplayLeave::ASKED;
  if (!m_displayLeave.compare_exchange_strong(state, DisplayLeave::CLOSES))
    return; // (given up meanwhile)

  struct Stream
  {
    int64_t demuxerId;
    int id;
    int source;
  };
  const Stream video{m_CurrentVideo.demuxerId, m_CurrentVideo.id, m_CurrentVideo.source};
  const Stream audio{m_CurrentAudio.demuxerId, m_CurrentAudio.id, m_CurrentAudio.source};
  const int64_t time = GetUpdatedTime();
  CLog::Log(LOGINFO,
            "VideoPlayer: the picture goes to another display: the video and the sound close at {} "
            "ms, the file stays open",
            time);
  CloseStream(m_CurrentVideo, false);
  CloseStream(m_CurrentAudio, false);

  state = DisplayLeave::CLOSES;
  m_displayLeave.compare_exchange_strong(state, DisplayLeave::CLOSED);
  while (m_displayLeave != DisplayLeave::OPENS && !m_bAbortRequest)
    CThread::Sleep(20ms);
  m_displayLeave = DisplayLeave::NO;
  if (m_bAbortRequest)
    return;

  CLog::Log(LOGINFO, "VideoPlayer: the video and the sound open again, for the display that is "
                     "there now");
#ifdef HAVE_DVBRIDGE
  // (what the demuxer makes Dolby Vision for a display that takes it, or gives back)
  if (m_pDemuxer)
    m_pDemuxer->DVOutputChoiceChanged();
#endif
  // As a file that starts opens them: how the video goes out, its mode and its sound are chosen for
  // this display
  if (video.id >= 0)
    OpenStream(m_CurrentVideo, video.demuxerId, video.id, video.source);
  if (audio.id >= 0)
    OpenStream(m_CurrentAudio, audio.demuxerId, audio.id, audio.source);

  // (before what was asked of the player meanwhile; a seek among it takes the place of this one)
  CDVDMsgPlayerSeek::CMode mode;
  mode.time = static_cast<double>(time);
  mode.backward = true;
  mode.accurate = true;
  mode.trickplay = true;
  mode.sync = true;
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSeek>(mode), 1);
}

bool CVideoPlayer::IsRenderingVideo() const
{
  return m_renderManager.IsConfigured();
}

bool CVideoPlayer::HasVisibleOverlay() const
{
  return m_renderManager.HasVisibleOverlay();
}

bool CVideoPlayer::IsLiveStream() const
{
  if (!m_processInfo)
    return false;
  return m_processInfo->IsRealtimeStream();
}

bool CVideoPlayer::IsStreaming() const
{
  if (!m_processInfo)
    return false;
  return m_processInfo->IsStreaming();
}

bool CVideoPlayer::EvaluateIsStreaming() const
{
  if (m_pInputStream && m_pInputStream->IsStreaming())
    return true;

  if (m_pDemuxer && m_pDemuxer->IsStreaming())
    return true;

  if (!m_item.GetProperty(STREAM_PROPERTY_INPUTSTREAM).empty())
    return true;

  const std::string& mime = m_item.GetMimeType();
  if (StringUtils::EqualsNoCase(mime, "application/vnd.apple.mpegurl") ||
      StringUtils::EqualsNoCase(mime, "vnd.apple.mpegurl") ||
      StringUtils::EqualsNoCase(mime, "application/x-mpegURL") ||
      StringUtils::EqualsNoCase(mime, "application/dash+xml") ||
      StringUtils::EqualsNoCase(mime, "application/vnd.ms-sstr+xml"))
  {
    return true;
  }

  // Dyn path extensions
  if (m_item.IsType(".m3u8") || m_item.IsType(".mpd") || m_item.IsType(".ism") ||
      m_item.IsType(".isml"))
    return true;

  // Smoothstreaming urls may look like https://server/path/subpath.ism/manifest?foo=bar
  const std::string filename = m_item.GetDynURL().GetFileName();
  if (StringUtils::EndsWithNoCase(filename, ".ism/manifest") ||
      StringUtils::EndsWithNoCase(filename, ".isml/manifest"))
    return true;

  return false;
}

bool CVideoPlayer::Supports(EINTERLACEMETHOD method) const
{
  if (!m_processInfo)
    return false;
  return m_processInfo->Supports(method);
}

EINTERLACEMETHOD CVideoPlayer::GetDeinterlacingMethodDefault() const
{
  if (!m_processInfo)
    return EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
  return m_processInfo->GetDeinterlacingMethodDefault();
}

bool CVideoPlayer::Supports(ESCALINGMETHOD method) const
{
  return m_renderManager.Supports(method);
}

bool CVideoPlayer::Supports(ERENDERFEATURE feature) const
{
#ifndef HAVE_LIBPOSTPROC
  if (feature == ERENDERFEATURE::RENDERFEATURE_POSTPROCESS)
    return false;
#endif
  return m_renderManager.Supports(feature);
}

void CVideoPlayer::VideoParamsChange()
{
  m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
}

void CVideoPlayer::GetDebugInfo(std::string &audio, std::string &video, std::string &general)
{
  audio = m_VideoPlayerAudio->GetPlayerInfo();
  video = m_VideoPlayerVideo->GetPlayerInfo();
  GetGeneralInfo(general);
}

void CVideoPlayer::UpdateClockSync(bool enabled)
{
  m_processInfo->SetRenderClockSync(enabled);
}

void CVideoPlayer::UpdateRenderInfo(CRenderInfo &info)
{
  m_processInfo->UpdateRenderInfo(info);
}

void CVideoPlayer::UpdateRenderBuffers(int queued, int discard, int free)
{
  m_processInfo->UpdateRenderBuffers(queued, discard, free);
}

void CVideoPlayer::UpdateGuiRender(bool gui)
{
  m_processInfo->SetGuiRender(gui);
}

void CVideoPlayer::UpdateVideoRender(bool video)
{
  m_processInfo->SetVideoRender(video);
}

// IDispResource interface
void CVideoPlayer::OnLostDisplay()
{
  CLog::Log(LOGINFO, "VideoPlayer: OnLostDisplay received");
  {
    // Hades: under the lock that a stream player that opens takes to read the state of the
    // display (m_displayLostSection)
    std::unique_lock lock(m_displayLostSection);
    if (m_VideoPlayerAudio->IsInited())
      m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, true),
                                      1);
    if (m_VideoPlayerVideo->IsInited())
      m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, true),
                                      1);
    m_clock.Pause(true);
    m_displayLost = true;
  }
  FlushRenderer();
}

void CVideoPlayer::OnResetDisplay()
{
  // Hades: under the lock that a stream player that opens takes to read the state of the display
  // (m_displayLostSection): one that opened as the display came back could read it still lost
  // and send itself a pause after the one of the return, and stay paused until the next change
  std::unique_lock lock(m_displayLostSection);
  if (!m_displayLost)
    return;

  CLog::Log(LOGINFO, "VideoPlayer: OnResetDisplay received");
  // Hades: as OnLostDisplay(), only to the stream players that are open: one that is not has no
  // queue for a message ("CDVDMessageQueue(audio)::Put MSGQ_NOT_INITIALIZED" after a change of
  // mode that a closed video or one without sound had), and one opened meanwhile took the state of
  // the display as it opened (OpenAudioStream(), OpenVideoStream())
  if (m_VideoPlayerAudio->IsInited())
    m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, false),
                                    1);
  if (m_VideoPlayerVideo->IsInited())
    m_VideoPlayerVideo->SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_PAUSE, false),
                                    1);
  m_clock.Pause(false);
  m_displayLost = false;
  if (m_VideoPlayerAudio->IsInited())
    m_VideoPlayerAudio->SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_DISPLAY_RESET), 1);
}

void CVideoPlayer::AttachPlayedVideo(CFileItem& item) const
{
  VideoStreamInfo info;
  GetVideoStreamInfo(CURRENT_STREAM, info);
  if (!info.valid)
    return;
  KODI::UTILS::LIBRARYHDR::Played played;
  played.codec = info.codecName;
  played.width = info.width;
  played.height = info.height;
  played.hdr = KODI::UTILS::LIBRARYHDR::OfPlayback(
      CStreamDetails::HdrTypeToString(info.hdrType), info.hdrDetail,
      info.hdrTypeAlt == StreamHdrType::HDR_TYPE_HLG, m_processInfo->GetVideoHdr10Plus(),
      m_processInfo->GetVideoTransfer());
  KODI::VIDEO::PLAYEDHDR::Attach(item, played);
}

void CVideoPlayer::UpdateFileItemStreamDetails(CFileItem& item, UpdateStreamDetails update)
{
  if (update == UpdateStreamDetails::UPDATE_IF_FLAGGED)
  {
    if (!m_updateStreamDetails)
      return;

    // For blurays
    item.SetProperty("update_stream_details", true);

    m_updateStreamDetails = false;
  }

  CLog::Log(LOGDEBUG, "CVideoPlayer: updating file item stream details with available streams");

  VideoStreamInfo videoInfo;
  AudioStreamInfo audioInfo;
  SubtitleStreamInfo subtitleInfo;
  CVideoInfoTag* info = item.GetVideoInfoTag();
  GetVideoStreamInfo(CURRENT_STREAM, videoInfo);
  info->m_streamDetails.SetStreams(videoInfo, m_processInfo->GetMaxTime() / 1000, audioInfo,
                                   subtitleInfo, CStreamDetail::MEDIA);

  //grab all the audio and subtitle info and save it

  for (int i = 0; i < GetAudioStreamCount(); i++)
  {
    GetAudioStreamInfo(i, audioInfo);
    info->m_streamDetails.AddStream(new CStreamDetailAudio(audioInfo, CStreamDetail::MEDIA));
  }

  for (int i = 0; i < GetSubtitleCount(); i++)
  {
    GetSubtitleStreamInfo(i, subtitleInfo);
    info->m_streamDetails.AddStream(new CStreamDetailSubtitle(subtitleInfo, CStreamDetail::MEDIA));
  }
}

//------------------------------------------------------------------------------
// content related methods
//------------------------------------------------------------------------------

void CVideoPlayer::UpdateContent()
{
  std::unique_lock lock(m_content.m_section);
  const auto& previous = m_content.m_selectionStreams;
  if (previous.Playback() != m_SelectionStreams.Playback())
  {
    m_content.m_videoIndex = -1;
    m_content.m_audioIndex = -1;
    m_content.m_subtitleIndex = -1;
  }
  else if (previous.SubtitleRevision() != m_SelectionStreams.SubtitleRevision())
  {
    // The displayed selection may differ from the stream decoded in its
    // place. Move it with the track, before publishing the new list.
    m_content.m_subtitleIndex =
        m_SelectionStreams.SubtitlePosition(previous, m_content.m_subtitleIndex);

    // A saved position can exist before the corresponding track is opened.
    // Keep that preference across changes of program or demuxer.
    const int saved = m_processInfo->GetVideoSettings().m_SubtitleStream;
    if (saved >= 0)
    {
      const int moved = m_SelectionStreams.SubtitlePosition(previous, saved);
      if (moved != saved)
      {
        // A removed file has no successor at its old position. Embedded
        // streams can instead belong to a new program with fresh ids.
        const int source = STREAM_SOURCE_MASK(previous.Get(StreamType::SUBTITLE, saved).source);
        if (moved >= 0 || source == STREAM_SOURCE_TEXT || source == STREAM_SOURCE_DEMUX_SUB)
          m_processInfo->GetVideoSettingsLocked().MoveSubtitleStream(saved, moved);
      }
    }
  }

  m_content.m_selectionStreams = m_SelectionStreams;
  m_content.m_programs = m_programs;
}

void CVideoPlayer::UpdateContentState()
{
  std::unique_lock lock(m_content.m_section);

  m_content.m_videoIndex = m_SelectionStreams.TypeIndexOf(
      StreamType::VIDEO, m_CurrentVideo.source, m_CurrentVideo.demuxerId, m_CurrentVideo.id);
  m_content.m_audioIndex = m_SelectionStreams.TypeIndexOf(
      StreamType::AUDIO, m_CurrentAudio.source, m_CurrentAudio.demuxerId, m_CurrentAudio.id);
  m_content.m_subtitleIndex =
      m_SelectionStreams.TypeIndexOf(StreamType::SUBTITLE, m_CurrentSubtitle.source,
                                     m_CurrentSubtitle.demuxerId, m_CurrentSubtitle.id);
  // Hades: the stream chosen, where another one stands in for it while the subtitles are hidden
  // (ReadForcedInAudioLanguage()) or its own is closed (KeepHiddenChoice())
  if (m_subtitleStandInFor.source != STREAM_SOURCE_NONE)
  {
    const int chosen{m_SelectionStreams.TypeIndexOf(
        StreamType::SUBTITLE, m_subtitleStandInFor.source, m_subtitleStandInFor.demuxerId,
        m_subtitleStandInFor.id)};
    if (chosen >= 0)
      m_content.m_subtitleIndex = chosen;
  }

  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) && m_content.m_videoIndex == -1 &&
      m_content.m_audioIndex == -1)
  {
    std::shared_ptr<CDVDInputStreamNavigator> nav =
          std::static_pointer_cast<CDVDInputStreamNavigator>(m_pInputStream);

    m_content.m_videoIndex = m_SelectionStreams.TypeIndexOf(StreamType::VIDEO, STREAM_SOURCE_NAV,
                                                            -1, nav->GetActiveAngle());
    m_content.m_audioIndex = m_SelectionStreams.TypeIndexOf(StreamType::AUDIO, STREAM_SOURCE_NAV,
                                                            -1, nav->GetActiveAudioStream());

    // An external subtitle can precede the DVD tracks after a title change.
    // Let the navigator choose only when no external file is selected.
    const int source = STREAM_SOURCE_MASK(m_CurrentSubtitle.source);
    if (m_content.m_subtitleIndex < 0 ||
        (source != STREAM_SOURCE_DEMUX_SUB && source != STREAM_SOURCE_TEXT))
    {
      m_content.m_subtitleIndex = m_SelectionStreams.TypeIndexOf(
          StreamType::SUBTITLE, STREAM_SOURCE_NAV, -1, nav->GetActiveSubtitleStream());
    }
  }

  if (m_pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY) && m_State.menuType == MenuType::NATIVE)
  {
    // Update settings with changes made in bluray menu
    CVideoSettings settings{m_processInfo->GetVideoSettings()};
    settings.m_AudioStream = m_content.m_audioIndex;
    settings.m_SubtitleStream = m_content.m_subtitleIndex;
    m_processInfo->SetVideoSettings(settings);
  }
}

void CVideoPlayer::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  std::unique_lock lock(m_content.m_section);

  if (streamId == CURRENT_STREAM)
    streamId = m_content.m_videoIndex;

  if (streamId < 0 || streamId > GetVideoStreamCount() - 1)
  {
    info.valid = false;
    return;
  }

  const SelectionStream& s = m_content.m_selectionStreams.Get(StreamType::VIDEO, streamId);
  if (!s.language.IsEmpty())
    info.language = s.language;

  if (!s.name.empty())
    info.name = s.name;

  m_renderManager.GetVideoRect(info.SrcRect, info.DestRect, info.VideoRect);

  info.valid = true;
  info.bitrate = s.bitrate;
  info.width = s.width;
  info.height = s.height;
  info.codecName = s.codec;
  info.videoAspectRatio = s.aspect_ratio;
  info.stereoMode = s.stereo_mode;
  info.flags = s.flags;
  info.hdrType = s.hdrType;
  if (info.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    if (info.hdrDetail.length() == 0)
      info.hdrDetail =
          s.dovi.dv_profile == 0 ? "" : std::to_string(static_cast<int>(s.dovi.dv_profile));
    // Hades: a profile 7 stream says which layer it has once its pictures have been decoded
    // ("7FEL", "7MEL", as the library keeps it), so the details of a file that is filled in by
    // playing it (a disc, a stream) carry it
    if (s.dovi.dv_profile == 7 && info.hdrDetail == "7")
      info.hdrDetail += m_processInfo->GetVideoDVELType();
    // distinguish HDR10 from HLG base
    // (Hades: of profile 10, AV1, too: "10.1", "10.4"; and of 20, MV-HEVC: "20.0", "20.4")
    if (s.dovi.dv_profile == 8 || s.dovi.dv_profile == 10 || s.dovi.dv_profile == 20)
    {
      info.hdrDetail += ".";
      info.hdrDetail += std::to_string(static_cast<int>(s.dovi.dv_bl_signal_compatibility_id));
      if (s.dovi.dv_bl_signal_compatibility_id == 4)
        info.hdrTypeAlt = StreamHdrType::HDR_TYPE_HLG;
    }
  }
  else
  {
    info.hdrDetail = "";
    info.hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  }
  info.fpsRate = s.fpsRate;
  info.fpsScale = s.fpsScale;
}

int CVideoPlayer::GetVideoStreamCount() const
{
  std::unique_lock lock(m_content.m_section);
  return m_content.m_selectionStreams.CountType(StreamType::VIDEO);
}

int CVideoPlayer::GetVideoStream() const
{
  std::unique_lock lock(m_content.m_section);
  return m_content.m_videoIndex;
}

void CVideoPlayer::SetVideoStream(int iStream)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetVideoStream>(iStream));
  m_processInfo->GetVideoSettingsLocked().SetVideoStream(iStream);
  SynchronizeDemuxer();
  NotifyVideoUpdate();
}

void CVideoPlayer::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  std::unique_lock lock(m_content.m_section);

  if (index == CURRENT_STREAM)
    index = m_content.m_audioIndex;

  if (index < 0 || index > GetAudioStreamCount() - 1)
  {
    info = AudioStreamInfo{};
    return;
  }

  const SelectionStream& s = m_content.m_selectionStreams.Get(StreamType::AUDIO, index);
  info.language = s.language;
  info.name = s.name;

  if (s.type == StreamType::NONE)
    info.name += " (Invalid)";

  info.valid = true;
  info.bitrate = s.bitrate;
  info.channels = s.channels;
  info.codecName = s.codec;
  info.codecDesc = s.codecDesc;
  info.flags = s.flags;
}

int CVideoPlayer::GetAudioStreamCount() const
{
  std::unique_lock lock(m_content.m_section);
  return m_content.m_selectionStreams.CountType(StreamType::AUDIO);
}

int CVideoPlayer::GetAudioStream()
{
  std::unique_lock lock(m_content.m_section);
  return m_content.m_audioIndex;
}

void CVideoPlayer::SetAudioStream(int iStream)
{
  m_messenger.Put(std::make_shared<CDVDMsgPlayerSetAudioStream>(iStream));
  m_processInfo->GetVideoSettingsLocked().SetAudioStream(iStream);
  SynchronizeDemuxer();
  NotifyAudioUpdate();
}

void CVideoPlayer::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  std::unique_lock lock(m_content.m_section);

  if (index == CURRENT_STREAM)
    index = m_content.m_subtitleIndex;

  if (index < 0 || index > GetSubtitleCount() - 1)
  {
    info = SubtitleStreamInfo{};
    return;
  }

  const SelectionStream& s = m_content.m_selectionStreams.Get(StreamType::SUBTITLE, index);
  info.name = s.name;

  if (s.type == StreamType::NONE)
    info.name += "(Invalid)";

  info.valid = true;
  info.language = s.language;
  info.codecName = s.codec;
  info.codecDesc = s.codecDesc;
  info.flags = s.flags;
  info.hasForcedPgs = s.hasForcedPgs;
  info.isExternal = STREAM_SOURCE_MASK(s.source) == STREAM_SOURCE_DEMUX_SUB ||
                    STREAM_SOURCE_MASK(s.source) == STREAM_SOURCE_TEXT;
}

void CVideoPlayer::SetSubtitle(int iStream)
{
  std::shared_ptr<CDVDMsgPlayerSetSubtitleStream> request;
  {
    std::unique_lock lock(m_content.m_section);
    const auto& list = m_content.m_selectionStreams;
    const auto& stream = list.Get(StreamType::SUBTITLE, iStream);
    request = std::make_shared<CDVDMsgPlayerSetSubtitleStream>(
        list.Playback(), stream.source, stream.demuxerId,
        stream.source == STREAM_SOURCE_NONE ? iStream : stream.id);
    m_processInfo->GetVideoSettingsLocked().SetSubtitleStream(iStream);
  }
  m_messenger.Put(request);
  NotifySubtitleUpdate(SubtitleChange::FLAG_STREAMINFO_CHANGE);
}

int CVideoPlayer::GetSubtitleCount() const
{
  std::unique_lock lock(m_content.m_section);
  return m_content.m_selectionStreams.CountType(StreamType::SUBTITLE);
}

int CVideoPlayer::GetSubtitle()
{
  std::unique_lock lock(m_content.m_section);
  return m_content.m_subtitleIndex;
}

int CVideoPlayer::GetPrograms(std::vector<ProgramInfo>& programs)
{
  std::unique_lock lock(m_content.m_section);
  programs = m_programs;
  return programs.size();
}

void CVideoPlayer::SetProgram(int progId)
{
  m_messenger.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SET_PROGRAM, progId));
}

int CVideoPlayer::GetProgramsCount() const
{
  std::unique_lock lock(m_content.m_section);
  return m_programs.size();
}

void CVideoPlayer::SetUpdateStreamDetails()
{
  m_messenger.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_SET_UPDATE_STREAM_DETAILS));
}

int CVideoPlayer::PlaylistTypeHint() const
{
  // Hades: from any thread (a change of stream or of the subtitles asked for by the interface, a
  // script or JSON-RPC), while this thread may give m_item another file (m_itemSection)
  std::unique_lock itemLock(m_itemSection);
  return m_item.GetProperty("playlist_type_hint").asInteger32(-1);
}

void CVideoPlayer::NotifySubtitleUpdate(int flags)
{
  CVariant data;
  data["player"]["playerid"] = PlaylistTypeHint();
  if ((flags & SubtitleChange::FLAG_STATUS_CHANGE) != 0)
  {
    data["property"]["subtitleenabled"] = m_processInfo->GetVideoSettings().m_SubtitleOn;
  }
  if ((flags & SubtitleChange::FLAG_STREAMINFO_CHANGE) != 0)
  {
    const int stream = m_processInfo->GetVideoSettings().m_SubtitleStream;
    SubtitleStreamInfo info;
    GetSubtitleStreamInfo(stream, info);
    if (!info.valid)
    {
      // Only proceed if we're also sending status change
      if ((flags & SubtitleChange::FLAG_STATUS_CHANGE) == 0)
        return;
    }
    else
    {
      // Only add stream info if valid
      CVariant contentEntry(CVariant::VariantTypeObject);
      contentEntry["index"] = stream;
      contentEntry["codec"] = info.codecDesc;
      contentEntry["isdefault"] = (info.flags & StreamFlags::FLAG_DEFAULT) != 0;
      contentEntry["isforced"] = (info.flags & StreamFlags::FLAG_FORCED) != 0;
      contentEntry["isimpaired"] = (info.flags & StreamFlags::FLAG_VISUAL_IMPAIRED) != 0;
      contentEntry["language"] = info.language.AsBcp47();
      contentEntry["name"] = info.name;
      data["property"]["currentsubtitle"] = contentEntry;
    }
  }
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnPropertyChanged",
                                                     data);
}

void CVideoPlayer::NotifyAudioUpdate()
{
  AudioStreamInfo info;
  const int stream = m_processInfo->GetVideoSettings().m_AudioStream;
  GetAudioStreamInfo(stream, info);
  if (!info.valid)
    return;
  CVariant data;
  data["player"]["playerid"] = PlaylistTypeHint();
  CVariant contentEntry(CVariant::VariantTypeObject);
  contentEntry["index"] = stream;
  contentEntry["bitrate"] = info.bitrate;
  contentEntry["channels"] = info.channels;
  contentEntry["codec"] = info.codecDesc;
  contentEntry["isdefault"] = (info.flags & StreamFlags::FLAG_DEFAULT) != 0;
  contentEntry["isimpaired"] = (info.flags & StreamFlags::FLAG_HEARING_IMPAIRED) != 0;
  contentEntry["isoriginal"] = (info.flags & StreamFlags::FLAG_ORIGINAL) != 0;
  contentEntry["language"] = info.language.AsBcp47();
  contentEntry["name"] = info.name;
  data["property"]["currentaudiostream"] = contentEntry;
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnPropertyChanged",
                                                     data);
}

void CVideoPlayer::NotifyVideoUpdate()
{
  VideoStreamInfo info;
  const int stream = m_processInfo->GetVideoSettings().m_VideoStream;
  GetVideoStreamInfo(stream, info);
  if (!info.valid)
    return;
  CVariant data;
  data["player"]["playerid"] = PlaylistTypeHint();
  CVariant contentEntry(CVariant::VariantTypeObject);
  contentEntry["index"] = stream;
  contentEntry["codec"] = info.codecName;
  contentEntry["height"] = info.height;
  contentEntry["width"] = info.width;
  contentEntry["language"] = info.language.AsBcp47();
  contentEntry["name"] = info.name;
  data["property"]["currentvideostream"] = contentEntry;
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Player, "OnPropertyChanged",
                                                     data);
}
