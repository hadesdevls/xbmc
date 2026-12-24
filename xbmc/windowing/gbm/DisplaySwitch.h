/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI::WINDOWING::GBM::DISPLAY_SWITCH
{

/*!
 * \brief Hades: the picture goes to the next display with one press (ACTION_SWITCH_DISPLAY), for who
 *        has a TV and a projector on the same graphics card, also in the middle of a film.
 *
 * The output moves only while it carries the interface alone (CWinSystemGbm::OutputMoveBlocked()): a
 * plane of the video, its HDR signalling and native Dolby Vision are of the output they were set up
 * on. So a film closes its picture and its sound first, at the time it is at and with its file open,
 * the output goes back to the interface as after a stop, Kodi moves, and the film opens them again
 * at that time: what it is sent as, its mode and its sound are decided for the new display as at the
 * start of a film.
 *
 * Nobody may see the display that Kodi went to (a projector that is off is connected all the same):
 * the first time on a display Kodi asks there, and goes back by itself without an answer, or once
 * that display is gone. A film waits meanwhile.
 *
 * Pure: a test runs it on the host (display_switch_test.cpp). What it orders is done by
 * CWinSystemGbm::StepDisplaySwitch(), on the thread that draws.
 */

//! The film has this long to close its picture and its sound (its thread may wait for the network)
constexpr int64_t CLOSE_MS = 15000;
//! The output has this long to carry the interface alone (native Dolby Vision ends within 2 s)
constexpr int64_t END_MS = 15000;
//! The display that Kodi went to is waited for this long before the film opens again, so that its
//! sound is chosen among the outputs as they are then; a film opens under a longer wait too, as one
//! that starts does
constexpr int64_t SETTLE_MS = 5000;
//! Frames of the interface on the output before a move: what the film left on it is gone by then
constexpr int END_FRAMES = 3;
//! The answer is waited for this long: the lamp of a projector takes most of a minute to light
constexpr int ASK_SECONDS = 60;

struct Output
{
  bool connected{false}; //!< a display is connected to it
  bool nonDesktop{false}; //!< that display is a head-mounted one
};

/*!
 * \brief The output that the picture goes to: the next one with a display after the one in use, in
 *        the order of the graphics card, and around its end
 * \return its place in outputs; -1 where no other output has a display
 */
inline int NextOutput(const std::vector<Output>& outputs, int inUse)
{
  const int count = static_cast<int>(outputs.size());
  if (inUse < 0 || inUse >= count)
    return -1;
  for (int step = 1; step < count; ++step)
  {
    const int at = (inUse + step) % count;
    if (outputs[static_cast<std::size_t>(at)].connected &&
        !outputs[static_cast<std::size_t>(at)].nonDesktop)
      return at;
  }
  return -1;
}

//! How the move of the output ended (CWinSystemGbm::OutputMoved)
enum class Moved
{
  MOVED,
  STAYED, //!< not taken by the driver: Kodi is on the output it was on
  LOST, //!< neither the move nor the way back went out
};

//! What is to be done now
enum class Do
{
  WAIT,
  LEAVE, //!< the film closed its picture: its renderer goes, and the mode of the interface comes
  MOVE, //!< Kodi moves: to the new display, or back (GoesBack())
  ASK, //!< the question on the new display
  CLOSE_QUESTION, //!< the question goes: its answer is no
  OPEN, //!< the film opens its picture and its sound again; nothing more follows
  GIVE_UP, //!< Kodi stays where it is, and the user is told; a film opens again after it
  RESTART, //!< a start of Kodi is all that is left; nothing more follows
  DONE, //!< nothing more follows
};

struct Facts
{
  int64_t now{0}; //!< ms, of a clock that only goes forward
  bool playing{false}; //!< the film is still the one that plays (not stopped meanwhile)
  bool closed{false}; //!< it closed its picture and its sound
  bool outputBusy{false}; //!< the output carries more than the interface
  bool modeChange{false}; //!< a change of mode is on its way
  bool displayWait{false}; //!< the display is waited for after a change of mode
  bool displayGone{false}; //!< nothing is connected any more to the output Kodi went to
};

class CDisplaySwitch
{
public:
  bool Active() const { return m_step != Step::NOTHING; }
  //! The move that is due, or was made last, is the one back to the display before
  bool GoesBack() const { return m_back; }
  //! A film closed its picture for this, or was asked to
  bool WithVideo() const { return m_video; }
  //! Facts::displayGone is wanted now
  bool Asks() const { return m_step == Step::ASKS; }
  //! Facts::outputBusy is wanted now
  bool WaitsForOutput() const { return m_step == Step::ENDS; }

  /*!
   * \param video a film plays, and was asked to close its picture and its sound
   */
  void Start(int64_t now, bool video)
  {
    m_video = video;
    m_back = false;
    m_told = false;
    Go(video ? Step::CLOSES : Step::ENDS, now);
  }

  //! Once for each frame that Kodi draws
  Do Tick(const Facts& facts)
  {
    ++m_frames;
    // (a film that was stopped has nothing to open again; the display is changed all the same)
    if (m_video && !facts.playing && m_step != Step::NOTHING)
      m_video = false;
    const int64_t since = facts.now - m_since;
    switch (m_step)
    {
      case Step::NOTHING:
      case Step::MOVES:
        return Do::WAIT;
      case Step::CLOSES:
        if (facts.closed || !m_video)
        {
          Go(Step::ENDS, facts.now);
          return Do::LEAVE;
        }
        return since >= CLOSE_MS ? GiveUp(facts.now) : Do::WAIT;
      case Step::ENDS:
        if (!facts.outputBusy && !facts.modeChange && m_frames >= END_FRAMES)
        {
          Go(Step::MOVES, facts.now);
          return Do::MOVE;
        }
        return since >= END_MS ? GiveUp(facts.now) : Do::WAIT;
      case Step::ASKS:
        if (facts.displayGone && !m_told)
        {
          m_told = true;
          return Do::CLOSE_QUESTION;
        }
        return Do::WAIT;
      case Step::SETTLES:
        if (m_video && (facts.modeChange || facts.displayWait || m_frames < END_FRAMES) &&
            since < SETTLE_MS)
          return Do::WAIT;
        return End();
    }
    return Do::WAIT;
  }

  /*!
   * \brief After Do::MOVE
   * \param seen somebody said before that this display shows Kodi: nothing is asked
   */
  Do HasMoved(Moved how, bool seen, int64_t now)
  {
    if (m_step != Step::MOVES)
      return Do::WAIT;
    if (how == Moved::LOST || (how == Moved::STAYED && m_back))
    {
      // (nobody said that the display Kodi is on shows it: a start of Kodi takes the one before)
      m_step = Step::NOTHING;
      return Do::RESTART;
    }
    if (how == Moved::STAYED)
      return GiveUp(now);
    if (!seen && !m_back)
    {
      Go(Step::ASKS, now);
      return Do::ASK;
    }
    Go(Step::SETTLES, now);
    return Do::WAIT;
  }

  /*!
   * \brief After Do::ASK
   * \param stay only a yes keeps the picture there
   * \param started a film was started meanwhile (a remote control on a phone) and was asked to close
   *        its picture: it goes back too
   */
  void Answered(bool stay, bool started, int64_t now)
  {
    if (m_step != Step::ASKS)
      return;
    m_back = !stay;
    m_video = m_video || started;
    Go(stay ? Step::SETTLES : started ? Step::CLOSES : Step::ENDS, now);
  }

  //! The key again, or the menu, while a switch is not over: a question is answered with it (the
  //! picture goes back); nothing else is added to what goes on
  Do Again()
  {
    if (m_step != Step::ASKS || m_told)
      return Do::WAIT;
    m_told = true;
    return Do::CLOSE_QUESTION;
  }

private:
  enum class Step
  {
    NOTHING,
    CLOSES, //!< the film closes its picture and its sound
    ENDS, //!< what is left of it goes from the output
    MOVES,
    ASKS,
    SETTLES, //!< the new mode is on its way; the film opens after it
  };

  void Go(Step step, int64_t now)
  {
    m_step = step;
    m_since = now;
    m_frames = 0;
  }

  Do End()
  {
    m_step = Step::NOTHING;
    return m_video ? Do::OPEN : Do::DONE;
  }

  Do GiveUp(int64_t now)
  {
    if (m_back)
    {
      m_step = Step::NOTHING;
      return Do::RESTART;
    }
    Go(Step::SETTLES, now);
    return Do::GIVE_UP;
  }

  Step m_step{Step::NOTHING};
  int64_t m_since{0};
  int m_frames{0};
  bool m_video{false};
  bool m_back{false};
  bool m_told{false}; //!< the question was closed already
};

} // namespace KODI::WINDOWING::GBM::DISPLAY_SWITCH
