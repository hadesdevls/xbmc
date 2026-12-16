/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: network control of a home-cinema projector (ProjectorControl.h): what to ask of it.
 *        Nothing here uses Kodi: a host test runs it (tools/regress, kodi-host, stage projector).
 *
 * The lens memory by the shape of the picture (constant image height, CLensFollow). The shape is
 * that of the active picture as Hades already knows it, with no detector of its own: the bar under
 * the picture that subtitles in the black bars use (SubtitleBars.h: the active area of a Dolby Vision
 * video, level 5, or else its pictures measured), taken as a bar of the same height above it, on the
 * shape of the frame as Kodi shows it (its pixel ratio included). A shape is "known" where it comes
 * from such a bar, or from a frame that is not 16:9 (a 2.39:1 encode without bars); a 16:9 frame
 * with no bar seen yet is not (a film may open dark, with no edge of its picture to measure).
 *  - Each shape falls in one of up to three classes, by the user's thresholds: narrower pictures,
 *    wide pictures from wideFrom, the widest from widestFrom (where a third memory is set). A shape
 *    must fall BAND under a threshold to leave the class above it: a picture measured at the edge of
 *    a threshold does not move the lens back and forth.
 *  - A class other than the current one is taken once every shape of it has lasted: a known shape
 *    START_SECONDS until the first known shape of a video has been taken (so that the lens is ready as
 *    the film starts), otherwise the user's holdSeconds (IMAX scenes and the bars of a dark scene do
 *    not move the lens for less; nor does the frame of a remux whose bars are not measured yet, so that
 *    the lens moves once at its start, not twice). A shape of the current class ends a wait.
 *  - The end of a video is taken after STOP_SECONDS without one (the next of a playlist comes in
 *    between); then, if the user wants it, the memory of narrower pictures (the interface is 16:9).
 *  - Each class has a lens memory (or none: the lens is not moved for it) and, on a JVC, an anamorphic
 *    mode (or none: it is left as it is), taken together; the memory first, as a JVC's installation
 *    mode holds an anamorphic mode of its own.
 *
 * The picture mode by the kind of signal (CSignalFollow): 3D where the output is 3D; Dolby Vision
 * where the output is native Dolby Vision, or a Dolby Vision video sent as HDR10 (a projector without
 * Dolby Vision: the user may want a mode without the projector's own tone mapping for the picture
 * that Hades mapped to it); HDR10 (and HDR10+) and HLG by the output; SDR otherwise. An SDR output
 * is, where the user gave them a mode of their own (KindOf()): the menus while no video plays, SDR
 * in BT.2020 or in DCI-P3 while the video is drawn into that gamut (an SDR video of BT.2020, or HDR
 * mapped to SDR in it); SDR otherwise, as before. A kind is taken once it has lasted SIGNAL_SECONDS
 * (the projector locks onto the new signal first, and its own choice of mode for it comes before
 * Hades' one), and each kind once: a mode the user then chooses on the projector stays until the
 * signal changes (a video paused with its controls shown is still the video). Hades: the wait counts
 * from the last change of the output itself too (its mode: the refresh rate of a video is set after
 * the video has begun), and for SETTLE_SECONDS after a change a projector that does not answer is
 * asked again quietly (QuietRetry()).
 *
 * The player controls inside the picture of a film wider than the screen (SafeBand()): where the
 * projector shows a scope picture (the lens memory or the anamorphic mode of a wide class taken),
 * the 16:9 frame reaches beyond a 2.35:1 to 2.40:1 screen above and below it (zoomed by the lens,
 * or stretched by the anamorphic mode). The controls, the notices and the subtitles are then kept in
 * a band of the shape of the picture (2.40:1 at least, the narrowest band of a scope screen).
 */

#include "ProjectorLink.h"

#include <string>

namespace PROJECTOR
{

//! an anamorphic mode left as it is (JVC: 0 off, 1 to 4 A to D)
constexpr int NO_ANAMORPHIC = -1;

//! The user's settings of the lens memory (Hades: and of the anamorphic mode)
struct LensSettings
{
  //! 0: none (the lens is not moved for these pictures)
  int narrowMemory = 1;
  double wideFrom = 2.10;
  int wideMemory = 2;
  //! 0: none
  int widestMemory = 0;
  double widestFrom = 2.50;
  double holdSeconds = 10.0;
  bool backAtStop = true;
  //! the anamorphic mode of each class (NO_ANAMORPHIC: left as it is)
  int narrowAnamorphic = NO_ANAMORPHIC;
  int wideAnamorphic = NO_ANAMORPHIC;
  int widestAnamorphic = NO_ANAMORPHIC;
};

constexpr double BAND = 0.03;
constexpr double START_SECONDS = 2.0;
constexpr double STOP_SECONDS = 3.0;
constexpr double SIGNAL_SECONDS = 3.0;
//! a frame within this of 16:9 says nothing of the shape of its picture
constexpr double SIXTEEN_NINE_TOLERANCE = 0.05;

//! The class of a shape (0 narrower, 1 wide, 2 widest), current the class now (-1: none); the
//! widest pictures are a class of their own where a memory or an anamorphic mode is set for them
inline int ClassOf(double ratio, const LensSettings& s, int current)
{
  const bool third =
      (s.widestMemory > 0 || s.widestAnamorphic != NO_ANAMORPHIC) && s.widestFrom > s.wideFrom;
  const auto raw = [&](double r)
  {
    return third && r >= s.widestFrom ? 2 : r >= s.wideFrom ? 1 : 0;
  };
  int c = raw(ratio);
  // (down from the current class only BAND under its threshold)
  if (current >= 0 && c < current && raw(ratio + BAND) >= current)
    c = current;
  return c;
}

inline int MemoryOfClass(int c, const LensSettings& s)
{
  return c == 2 ? s.widestMemory : c == 1 ? s.wideMemory : s.narrowMemory;
}

inline int AnamorphicOfClass(int c, const LensSettings& s)
{
  return c == 2 ? s.widestAnamorphic : c == 1 ? s.wideAnamorphic : s.narrowAnamorphic;
}

//! The shape of the picture presented (ProjectorFeed.h)
struct Shape
{
  bool valid = false;
  //! width to a height of 1
  double ratio = 0.0;
  //! from a bar, or from a frame that is not 16:9 (see the top of this file)
  bool known = false;
  //! the video it is of (another video: another count)
  unsigned int video = 0;
};

//! What the lens should be at
struct LensWanted
{
  //! 0: nothing yet, or no memory for the class
  int memory = 0;
  //! NO_ANAMORPHIC: nothing yet, or none for the class
  int anamorphic = NO_ANAMORPHIC;
  int shapeClass = -1;
  double ratio = 0.0;
  //! why it was taken (a fixed text, for the log)
  const char* why = nullptr;
  //! it changed with this call
  bool changed = false;
};

constexpr const char* WHY_START = "at the start of a video";
constexpr const char* WHY_SHAPE = "the shape of the picture changed and lasted";
constexpr const char* WHY_STOP = "the video ended";

class CLensFollow
{
public:
  LensWanted Update(double now, bool playing, const Shape& shape, const LensSettings& s)
  {
    m_now.changed = false;
    if (!playing)
    {
      if (m_playing)
      {
        m_playing = false;
        m_stopSince = now;
        m_stopTaken = false;
      }
      if (!m_stopTaken && now - m_stopSince >= STOP_SECONDS)
      {
        m_stopTaken = true;
        m_knownTaken = false;
        m_candidate = -1;
        if (s.backAtStop && (m_now.shapeClass != 0 || m_now.memory != s.narrowMemory ||
                             m_now.anamorphic != s.narrowAnamorphic))
          Take(0, s.narrowMemory, s.narrowAnamorphic, 0.0, WHY_STOP);
      }
      return m_now;
    }
    if (!m_playing)
    {
      m_playing = true;
      m_stopTaken = true;
    }
    if (!shape.valid || shape.ratio <= 0.0)
      return m_now;
    if (shape.video != m_video)
    {
      m_video = shape.video;
      m_knownTaken = false;
      m_candidate = -1;
    }
    const int c = ClassOf(shape.ratio, s, m_now.shapeClass);
    if (c == m_now.shapeClass && MemoryOfClass(c, s) == m_now.memory &&
        AnamorphicOfClass(c, s) == m_now.anamorphic)
    {
      m_candidate = -1;
      if (shape.known)
        m_knownTaken = true;
      return m_now;
    }
    if (c != m_candidate)
    {
      m_candidate = c;
      m_since = now;
    }
    // (a shape only of the frame waits the hold even at the start: the bars of a film that opens with
    // a bright scene are measured within seconds, and the lens then moves once, not twice)
    const double hold = shape.known && !m_knownTaken ? START_SECONDS : s.holdSeconds;
    if (now - m_since >= hold)
    {
      Take(c, MemoryOfClass(c, s), AnamorphicOfClass(c, s), shape.ratio,
           m_knownTaken ? WHY_SHAPE : WHY_START);
      m_candidate = -1;
      if (shape.known)
        m_knownTaken = true;
    }
    return m_now;
  }

  const LensWanted& Now() const { return m_now; }
  void Reset() { *this = CLensFollow(); }

private:
  void Take(int c, int memory, int anamorphic, double ratio, const char* why)
  {
    m_now.shapeClass = c;
    m_now.memory = memory;
    m_now.anamorphic = anamorphic;
    m_now.ratio = ratio;
    m_now.why = why;
    m_now.changed = true;
  }

  LensWanted m_now;
  bool m_playing = false;
  double m_stopSince = 0.0;
  bool m_stopTaken = true;
  bool m_knownTaken = false;
  unsigned int m_video = 0;
  int m_candidate = -1;
  double m_since = 0.0;
};

//! The kinds of signal that have a picture mode of their own (Hades: the menus and SDR in a wide
//! gamut where the user gave them one, KindOf())
enum class Signal
{
  NONE,
  SDR,
  HDR10,
  HLG,
  DOLBY_VISION,
  THREE_D,
  MENUS,
  SDR_BT2020,
  SDR_P3,
};
//! the size of a table of a value for each kind (Signal as its index)
constexpr int SIGNAL_KINDS = 9;

inline const char* SignalName(Signal s)
{
  switch (s)
  {
    case Signal::SDR:
      return "SDR";
    case Signal::MENUS:
      return "SDR of the menus";
    case Signal::SDR_BT2020:
      return "SDR in BT.2020";
    case Signal::SDR_P3:
      return "SDR in DCI-P3";
    case Signal::HDR10:
      return "HDR10";
    case Signal::HLG:
      return "HLG";
    case Signal::DOLBY_VISION:
      return "Dolby Vision";
    case Signal::THREE_D:
      return "3D";
    case Signal::NONE:
      break;
  }
  return "none";
}

/*!
 * \brief The kind of a signal: source and output as the player information names them
 *        (hades.src.hdrtype: dolbyvision, hdr10, hdr10plus, hlg, sdr; hades.out.hdrtype:
 *        dolbyvision, hdr10, hdr10plus, hlg, sdr, or "" where the driver does not say), stereo the
 *        output is 3D (not the 2D of a 3D video)
 */
inline Signal SignalOf(const std::string& source, const std::string& output, bool stereo)
{
  if (stereo)
    return Signal::THREE_D;
  if (output == "dolbyvision")
    return Signal::DOLBY_VISION;
  if (output == "hdr10" || output == "hdr10plus")
    return source == "dolbyvision" ? Signal::DOLBY_VISION : Signal::HDR10;
  if (output == "hlg")
    return Signal::HLG;
  if (output == "sdr")
    return Signal::SDR;
  return Signal::NONE;
}

//! Hades: the value of a picture mode of the menus or of SDR in a wide gamut that takes the mode of
//! SDR video (its default: those kinds are then SDR, as before)
constexpr int AS_SDR_VIDEO = -2;

/*!
 * \brief Hades: the kind whose picture mode is followed. An SDR signal is the menus where no video
 *        plays (a video paused with its controls shown plays), and SDR in BT.2020 or DCI-P3 where the
 *        video's SDR picture goes out in that gamut (gamut: 1 BT.2020, 2 DCI-P3, FeedGamut()), each
 *        where the user gave it a mode of its own (own*); SDR otherwise. Any other signal as it is.
 */
inline Signal KindOf(
    Signal signal, bool video, int gamut, bool ownMenus, bool ownBt2020, bool ownP3)
{
  if (signal != Signal::SDR)
    return signal;
  if (!video)
    return ownMenus ? Signal::MENUS : Signal::SDR;
  if (gamut == 1 && ownBt2020)
    return Signal::SDR_BT2020;
  if (gamut == 2 && ownP3)
    return Signal::SDR_P3;
  return Signal::SDR;
}

/*!
 * \brief Hades: how long the output is taken to be settling after it changed (its kind of signal, or
 *        its mode: size, refresh rate, 3D). A projector locks onto a new signal for many seconds (a
 *        JVC D-ILA behind an AV receiver was seen to take 10 to 13 s), and may answer late, or not at
 *        all, while it does: a talk that fails then is tried again every SETTLE_RETRY_SECONDS without
 *        a notice (QuietRetry()), and a command it did not answer is sent again (CommandRefused()).
 *        A failure that lasts beyond it is said as before.
 */
constexpr double SETTLE_SECONDS = 20.0;
constexpr double SETTLE_RETRY_SECONDS = 2.0;

class CSignalFollow
{
public:
  /*!
   * \brief the kind whose mode is to be sent now (once for each change), NONE otherwise. Hades: taken
   *        once the output has lasted SIGNAL_SECONDS, its kind and its mode (output: its size,
   *        refresh rate and layout as the window system says them): a mode change of the output,
   *        such as the refresh rate set for a video, starts the wait again, so that nothing is sent
   *        to a projector while the output changes under it
   */
  Signal Update(double now, Signal signal, const std::string& output = std::string())
  {
    if (signal == Signal::NONE)
      return Signal::NONE;
    if (signal != m_seen || output != m_output)
    {
      m_seen = signal;
      m_output = output;
      m_since = now;
    }
    if (m_seen != m_taken && now - m_since >= SIGNAL_SECONDS)
    {
      m_taken = m_seen;
      return m_taken;
    }
    return Signal::NONE;
  }
  Signal Taken() const { return m_taken; }
  //! Hades: the output changed less than SETTLE_SECONDS ago (its kind or its mode)
  bool Settling(double now) const
  {
    return m_seen != Signal::NONE && now - m_since < SETTLE_SECONDS;
  }
  //! Hades: seconds since the output last changed (a large value: never seen)
  double SinceChange(double now) const { return m_seen != Signal::NONE ? now - m_since : 1e9; }
  void Reset() { *this = CSignalFollow(); }

private:
  Signal m_seen = Signal::NONE;
  std::string m_output; //!< (Hades) its mode
  Signal m_taken = Signal::NONE;
  double m_since = 0.0;
};

/*!
 * \brief Hades: the player controls kept inside the picture of a film wider than the screen
 *        (videoscreen.hadesprojectorosd)
 */
enum class OsdSafe
{
  OFF = 0, //!< as Kodi places them
  SCOPE = 1, //!< while the projector shows a scope picture (the default)
  ALWAYS = 2, //!< while a video plays, for those who zoom or stretch for scope by hand
};
//! the narrowest band of a scope screen (2.35:1 to 2.40:1)
constexpr double SCOPE_SCREEN = 2.40;

//! the projector shows a scope picture: the class of wide or widest pictures taken, with a lens
//! memory or an anamorphic mode (A to D) of its own, which zoom or stretch the 16:9 frame beyond the
//! screen above and below it
inline bool ShowsScope(const LensWanted& w)
{
  return w.shapeClass >= 1 && (w.memory > 0 || w.anamorphic > 0);
}

/*!
 * \brief The shape of the band (width to a height of 1) that the player controls and the subtitles
 *        are kept in, 0 for none: while a video plays, with the projector showing a scope picture
 *        (scope, and the shape of that picture, ratio) or always, by the setting (mode, OsdSafe); a
 *        band of 2.40:1 at least, as the screen is
 */
inline double SafeBand(int mode, bool video, bool scope, double ratio)
{
  if (!video || mode == static_cast<int>(OsdSafe::OFF) ||
      (mode == static_cast<int>(OsdSafe::SCOPE) && !scope))
    return 0.0;
  return scope && ratio > SCOPE_SCREEN ? ratio : SCOPE_SCREEN;
}

//! the share of the height of a frame of shape frame (width to a height of 1) above, and below, a
//! band of shape band centred in it (0: the band is not narrower than the frame)
inline double InsetOf(double band, double frame)
{
  return band > frame && frame > 0.0 ? (1.0 - frame / band) / 2.0 : 0.0;
}

//! ... in the units of a skin 1080 high (Estuary), rounded up to the step of the skin's slides (4),
//! at most the sum of its steps (252)
constexpr int INSET_STEP = 4;
constexpr int INSET_MOST = 252;
inline int InsetSkinUnits(double inset)
{
  if (!(inset > 0.0))
    return 0;
  // (a hair under a step is that step: 2.40:1 in 16:9 is 140, not 144)
  int units = static_cast<int>(inset * 1080.0 / INSET_STEP - 1e-6) * INSET_STEP;
  if (units < inset * 1080.0 - 1e-6)
    units += INSET_STEP;
  return units > INSET_MOST ? INSET_MOST : units;
}

//! ... as the skin takes it: the steps of its slides in the units, "_4_8_128_" for 140 ("" for 0;
//! the skin looks for "_4_" and the like: no character of its conditions or of a builtin's commas)
inline std::string InsetSteps(int units)
{
  std::string steps;
  for (int step = INSET_STEP; step <= 128; step *= 2)
    if (units & step)
      steps += "_" + std::to_string(step);
  return steps.empty() ? steps : steps + "_";
}

/*!
 * \brief Hades: how long the thread of the control waits for something to do, in ms: while the control is on, POLL_MS
 *        (the shape of the picture and the signal are followed); while it is off, until a setting of the control or
 *        the test of the connection wakes it (-1), so that a control that is off (the default) costs no wake-ups
 */
constexpr int POLL_MS = 250;
inline int ControlWaitMs(bool on)
{
  return on ? POLL_MS : -1;
}

/*!
 * \brief How long to wait before the next try where the projector did not answer, or was off: 5 s,
 *        then twice as long each time, up to 5 minutes
 */
inline double RetryAfter(int failures)
{
  double wait = 5.0;
  for (int i = 1; i < failures && wait < 300.0; i++)
    wait *= 2.0;
  return wait > 300.0 ? 300.0 : wait;
}

/*!
 * \brief Hades: a talk that failed so, begun while the output was settling (CSignalFollow::Settling()),
 *        is tried again SETTLE_RETRY_SECONDS later, without a notice and without counting as a
 *        failure (RetryAfter()): a projector locking onto the new signal is busy (JVC: "PJ_NG", which
 *        its specification says is also "busy with other processing", to be met by connecting again),
 *        slow to answer, or refuses the connection for a while. A password or an address that is
 *        wrong is not met so, nor an answer that is not of its protocol.
 */
inline bool QuietRetry(Failure failure, bool settling)
{
  return settling && (failure == Failure::NO_ANSWER || failure == Failure::BUSY ||
                      failure == Failure::UNREACHABLE);
}

/*!
 * \brief A command that the projector refused, or did not answer, is not sent again (it may have been
 *        done: a lens that moved; a model ignores a value that it has not). Hades: one that it did
 *        not answer while the output was settling is (QuietRetry()): a projector locking onto the
 *        new signal may not have taken it.
 */
inline bool CommandRefused(Failure failure, bool settling)
{
  return failure == Failure::REJECTED || failure == Failure::NOT_AVAILABLE ||
         failure == Failure::PROTOCOL || (failure == Failure::NO_ANSWER && !settling);
}

/*!
 * \brief Hades: the least time between the end of a talk with the projector and the next one, in
 *        seconds: the least time between two commands of one talk (Timeouts::gapMs), as a projector
 *        takes the next command only after the last one, also on another connection
 */
inline double TalkGapSeconds()
{
  return Timeouts{}.gapMs / 1000.0;
}

} // namespace PROJECTOR
