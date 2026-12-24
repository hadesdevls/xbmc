/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

//! Hades: the playback summary. What a skin or an add-on needs to say what a video is and what is
//! done with it (what goes out to the display, how the sound goes), published as properties of the
//! Home window with the player information closed too: worked out when the playback has settled and
//! again when that changes, never at every frame. Its keys are the player information's own, with
//! the same values (the same code works them out). hades.play.state and hades.play.id say whose they
//! are: the summary of video hades.play.id, settled ("ready") or not yet ("starting", "changing");
//! with no video, both are empty and so are the keys.
namespace KODI::UTILS::PLAYBACK_SUMMARY
{

//! The keys of the summary (hades.src.*, hades.dv.*, hades.out.hdrtype and hades.out.eotf are
//! published all the time already)
inline constexpr std::array<std::string_view, 23> KEYS{
    // the video
    "hades.sum.vbadge",
    "hades.video.size",
    "hades.video.hdr10plus",
    // what the display is sent
    "hades.out.mode",
    "hades.out.vrr",
    "hades.out.stereo",
    "hades.out.stereo3d",
    "hades.out.signal",
    "hades.out.depth",
    "hades.out.depthkind",
    "hades.out.linkformat",
    "hades.out.adapt",
    "hades.out.adaptpeaks",
    // the sound
    "hades.sum.abadge",
    "hades.audio.path",
    "hades.audio.format",
    "hades.audio.channels",
    "hades.audio.rate",
    "hades.audio.bits",
    "hades.audio.why",
    "hades.audio.objects",
    "hades.audio.spk",
    "hades.audio.spkobj",
};

//! whose the values are: "ready", "starting", "changing", or empty
constexpr const char* STATE_PROPERTY = "hades.play.state";
//! ... and of which video: a number that changes with each video (the next one of a playlist too)
constexpr const char* ID_PROPERTY = "hades.play.id";

inline bool IsKey(std::string_view key)
{
  for (const std::string_view k : KEYS)
    if (k == key)
      return true;
  return false;
}

enum class State
{
  NONE, //!< no video plays: the keys are empty
  STARTING, //!< a video began: the keys are empty until its summary is published
  CHANGING, //!< what the summary said changed: the keys still say it, until it settles again
  READY, //!< the keys are the summary of this video, settled
};

inline const char* StateName(State state)
{
  switch (state)
  {
    case State::STARTING:
      return "starting";
    case State::CHANGING:
      return "changing";
    case State::READY:
      return "ready";
    case State::NONE:
      break;
  }
  return "";
}

//! What the summary is decided on, read at most twice a second (with what is published of Dolby
//! Vision all the time) from what is held in memory: nothing is asked of the kernel or the card
struct Facts
{
  bool playing{false}; //!< a video plays (paused too)
  unsigned int video{0}; //!< its number (DVBRIDGE::VideoNumber())
  std::string picture; //!< what the video is and what the display is sent, in one string
  std::string sound; //!< how its sound goes (the sink of the audio engine, the stream), in one
};

//! What to do now
struct Step
{
  State state{State::NONE}; //!< what hades.play.state says once the step is done
  bool publish{false}; //!< work the values out and publish them, then the state
  bool clear{false}; //!< empty the keys (no video any more, or another one began)
};

/*!
 * \brief When the summary is published: once the facts of a video have stayed the same for
 *        SETTLE_MS (as the notice of the playback mode waits, CPlaybackModeAnnouncer), or GIVE_UP_MS
 *        after it began or they changed, as they are then; again each time they change and settle.
 *        The keys are emptied when the video ends and when another one begins, before its own.
 */
class CSummary
{
public:
  static constexpr uint32_t SETTLE_MS = 1500;
  static constexpr uint32_t GIVE_UP_MS = 8000;

  //! \param nowMs a clock in ms that goes forward (may wrap)
  Step Update(uint32_t nowMs, const Facts& facts)
  {
    Step step;
    if (!facts.playing)
    {
      step.clear = m_state != State::NONE;
      m_state = State::NONE;
      return step;
    }
    if (m_state == State::NONE || facts.video != m_video)
    {
      // a video began: the values of the one before, if any, go
      step.clear = m_state != State::NONE;
      m_state = State::STARTING;
      m_video = facts.video;
      m_picture = facts.picture;
      m_sound = facts.sound;
      m_begin = m_since = nowMs;
      step.state = m_state;
      return step;
    }
    if (facts.picture != m_picture || facts.sound != m_sound)
    {
      // what it says changed: the wait starts again from the last change
      m_picture = facts.picture;
      m_sound = facts.sound;
      m_since = nowMs;
      if (m_state == State::READY)
      {
        m_state = State::CHANGING;
        m_begin = nowMs;
      }
    }
    if (m_state != State::READY && (static_cast<uint32_t>(nowMs - m_since) >= SETTLE_MS ||
                                    static_cast<uint32_t>(nowMs - m_begin) >= GIVE_UP_MS))
    {
      m_state = State::READY;
      step.publish = true;
    }
    step.state = m_state;
    return step;
  }

  State GetState() const { return m_state; }
  bool CanSample(unsigned int video) const { return m_state == State::NONE || video == m_video; }

private:
  State m_state{State::NONE};
  unsigned int m_video{0};
  std::string m_picture;
  std::string m_sound;
  uint32_t m_begin{0}; //!< when the video began, or its facts first changed after it was ready
  uint32_t m_since{0}; //!< when its facts last changed
};

//! The facts joined in one string: each part, then a separator that no value has
template<typename... Parts>
std::string Join(const Parts&... parts)
{
  std::string joined;
  ((joined += parts, joined += '\x1f'), ...);
  return joined;
}

} // namespace KODI::UTILS::PLAYBACK_SUMMARY
