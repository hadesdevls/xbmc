/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BlurayPgLanguage.h
 * \brief Hades: with the subtitles set to "None", libbluray is given the language of the audio it
 *        will play as its subtitle language, so that only the forced lines of a Blu-ray show.
 *
 * Where the disc's program does not choose its streams, libbluray chooses them when a playlist
 * starts (_update_stream_psr_by_lang()): the first audio stream in the player's audio language,
 * else the first one; then the first subtitle stream in the player's subtitle language, else the
 * first one, hidden; a subtitle stream in the language of that audio is hidden too. A hidden
 * stream shows only the objects of its pictures marked forced, as on a player whose subtitles are
 * off. Kodi gives libbluray the subtitle language of its own language for "None"
 * (CLangInfo::GetDVDSubtitleLanguage()), so a disc that has no audio in it but has subtitles in it
 * shows them whole, which "None" does not ask for. Given the language of the audio that libbluray
 * will play, the subtitle stream it picks is in that language and hidden. The audio is that of
 * the title that plays: of the main title with the disc's menus (the one a disc's menus start,
 * bd_get_main_title(), asked before they start), of the playlist itself without them. A disc whose
 * program chooses its streams goes on choosing them. "Forced only" keeps the language it had: with
 * the disc's menus it follows the player's rule, which shows the subtitles of the player's
 * language over audio in another one.
 */

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#if defined(HAVE_LIBBLURAY)
#include <libbluray/bluray.h>
#endif

namespace KODI::BLURAYSUBTITLES
{
//! The language code as libbluray compares it (str_to_uint32(): its first three bytes)
inline std::string Code(const std::string& language)
{
  return language.substr(0, std::min<std::size_t>(language.find('\0'), 3));
}

//! Whether a language code of a stream says no language (empty, blank or "und")
inline bool Undetermined(const std::string& language)
{
  const std::string code{Code(language)};
  return code.find_first_not_of(' ') == std::string::npos || code == "und";
}

/*!
 * \brief The subtitle language to give libbluray with the subtitles set to "None"
 * \param audioLanguage the audio language given to libbluray (BLURAY_PLAYER_SETTING_AUDIO_LANG)
 * \param titleAudio the languages of the audio streams of the first play item of the title that
 *        plays, in the order of its stream number table; empty where it is not known
 * \return the audio language where the title has audio in it (libbluray plays that); else the
 *         language of its first audio stream (libbluray plays that one); the audio language where
 *         the title is not known or its first audio stream says no language
 */
inline std::string LanguageForNone(const std::string& audioLanguage,
                                   const std::vector<std::string>& titleAudio)
{
  for (const std::string& language : titleAudio)
  {
    if (Code(language) == Code(audioLanguage))
      return audioLanguage;
  }
  if (!titleAudio.empty() && !Undetermined(titleAudio.front()))
    return Code(titleAudio.front());
  return audioLanguage;
}

#if defined(HAVE_LIBBLURAY)
//! The languages of the audio streams of the first play item of a title (its stream number table)
inline std::vector<std::string> TitleAudioLanguages(const BLURAY_TITLE_INFO* title)
{
  std::vector<std::string> languages;
  if (!title || title->clip_count == 0 || !title->clips)
    return languages;
  const BLURAY_CLIP_INFO& clip{title->clips[0]};
  for (unsigned int i = 0; i < clip.audio_stream_count; ++i)
  {
    const char* language{reinterpret_cast<const char*>(clip.audio_streams[i].lang)};
    languages.emplace_back(language, strnlen(language, 3));
  }
  return languages;
}

//! The languages of the audio streams of the disc's main title, asked before its menus start
inline std::vector<std::string> MainTitleAudioLanguages(BLURAY* bd)
{
  if (!bd || bd_get_titles(bd, TITLES_RELEVANT, 0) == 0)
    return {};
  const int main{bd_get_main_title(bd)};
  if (main < 0)
    return {};
  BLURAY_TITLE_INFO* title{bd_get_title_info(bd, static_cast<uint32_t>(main), 0)};
  std::vector<std::string> languages{TitleAudioLanguages(title)};
  if (title)
    bd_free_title_info(title);
  return languages;
}
#endif
} // namespace KODI::BLURAYSUBTITLES
