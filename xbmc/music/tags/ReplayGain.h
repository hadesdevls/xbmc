/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

#define REPLAY_GAIN_NO_PEAK -1.0f
#define REPLAY_GAIN_NO_GAIN -1000.0f

class ReplayGain
{
public:
  enum Type {
    NONE = 0,
    ALBUM,
    TRACK
  };
public:
  class Info
  {
  public:
    void SetGain(float aGain);
    void SetGain(const std::string& aStrGain);
    float Gain() const;
    void SetPeak(const std::string& aStrPeak);
    void SetPeak(float aPeak);
    float Peak() const;
    bool HasGain() const;
    bool HasPeak() const;
    bool Valid() const;
  private:
    float m_gain = REPLAY_GAIN_NO_GAIN;   // measured in milliBels
    float m_peak = REPLAY_GAIN_NO_PEAK;   // 1.0 == full digital scale
  };
  const Info& Get(Type aType) const;
  //! the gain of the album or of the track, or the other one where there is only that
  const Info& GetOrOther(Type type) const;
  void Set(Type aType, const Info& aInfo);
  void ParseGain(Type aType, const std::string& aStrGain);
  void SetGain(Type aType, float aGain);
  void ParsePeak(Type aType, const std::string& aStrPeak);
  void SetPeak(Type aType, float aPeak);
  /*!
   * \brief The gain of an Opus file (RFC 7845, sections 5.1 and 5.2.1), unless its tags have a ReplayGain
   * \param track the value of R128_TRACK_GAIN, empty without one
   * \param album the value of R128_ALBUM_GAIN, empty without one
   * \param headerGain the gain in the header of the file, which its decoder applies and the tags count from
   */
  void SetOpusGain(const std::string& track, const std::string& album, int headerGain);
  std::string Get() const;
  void Set(const std::string& strReplayGain);
  /*!
   * \brief The gain of a song: what the tags of its file say, or else its own entry (a cue sheet)
   * \param part the song is one of several in the file, whose track gain is then of them all
   */
  static ReplayGain OfSong(const ReplayGain& file, const ReplayGain& song, bool part);
private:
  Info m_data[TRACK];
};
