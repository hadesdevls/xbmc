/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file ForcedSubtitleStandIn.h
 * \brief Hades: with the subtitles hidden, the forced objects shown are those of the picture
 *        subtitle stream in the language of the audio, as on a Blu-ray player.
 *
 * The objects of a picture subtitle stream (a Blu-ray's PGS, a DVD's VobSub, DVB) are each marked
 * forced or not. A Blu-ray marks forced the lines a viewer needs whatever the subtitles: a sign, a
 * line in another language than the film's. With the subtitles hidden, Kodi draws only the forced
 * objects (OverlaySelection.h), and it keeps the stream it chose open for them when that stream is
 * in the language of the audio; otherwise it closes it. It never looks for the stream that is in
 * the language of the audio, so no forced line shows where the stream chosen is in another
 * language: a subtitle language that the file does not have, subtitles in another language turned
 * off, the audio changed to another language. That stream is read here in place of the one chosen,
 * hidden, which draws its forced objects and nothing else; the one chosen is what shows when the
 * subtitles are turned on again. A stream with no forced objects draws nothing, as before.
 */

#include <cstddef>
#include <vector>

namespace KODI::VIDEOPLAYER::FORCEDSUBTITLES
{
/*!
 * \brief The subtitle stream to read with the subtitles hidden, for the forced objects of its
 *        pictures, in place of the one chosen (by the settings or the user)
 * \param streams the subtitle streams, in the order in which the player tries them
 * \param chosen the position in streams of the one chosen, -1 for none
 * \param marked whether the pictures of a stream can be marked forced
 *        (StreamUtils::IsCodecSupportForcedOverlay(), of a source the player reads itself)
 * \param inAudioLanguage whether a stream is in the language of the audio being played
 *        (CLanguageTag::Matches(), as Kodi's own rule)
 * \return the position of the stream: the one chosen where it is a picture stream in the language
 *         of the audio (Kodi's own rule, it stays); otherwise the first of the others that is; -1
 *         where none is (Kodi's own rule then: a picture stream in another language is closed, any
 *         other stays as it is)
 */
template<typename Stream, typename Marked, typename InAudioLanguage>
int StandIn(const std::vector<Stream>& streams,
            int chosen,
            Marked marked,
            InAudioLanguage inAudioLanguage)
{
  const auto fits = [&marked, &inAudioLanguage](const Stream& stream)
  { return marked(stream) && inAudioLanguage(stream); };

  if (chosen >= 0 && static_cast<std::size_t>(chosen) < streams.size() && fits(streams[chosen]))
    return chosen;
  for (std::size_t i = 0; i < streams.size(); ++i)
  {
    if (fits(streams[i]))
      return static_cast<int>(i);
  }
  return -1;
}
} // namespace KODI::VIDEOPLAYER::FORCEDSUBTITLES
