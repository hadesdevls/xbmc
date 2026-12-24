/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Calibration.h"
#include "Kept.h"
#include "MeterLink.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

/*!
 * \file
 * \brief Hades: the guide that takes somebody who has never calibrated a display from the meter that they plug in to the
 *        picture that is kept, or to the one that there was.
 *
 * It is one conversation, on a thread of its own (Run()). Whoever shows it (the window of the TV, the page of a phone)
 * reads the same state (Now()) and says what was pressed (Press()), so it may be started on one and go on in the other.
 * What it needs of the player is behind IWorld, and of the meter behind IMeter.
 *
 * What it takes care of:
 *   - until KEEP nothing of the user's changes: the colours and the corrections that are tried are only drawn
 *     (IWorld::Show()), and whatever ends it, IWorld::End() leaves the picture as it was;
 *   - while the meter reads, nothing is over the colour (IWorld::Alone()); any key takes it to a pause, with the screen
 *     black, and so does a window of somebody else's that is waiting for an answer;
 *   - while it waits for a person, there is nothing bright on the screen, and its video does not wait for ever (IDLE):
 *     what was measured does, and whoever comes back finds it;
 *   - what was pressed on a screen that is no longer there does nothing.
 *
 * Pure logic: a host test runs it (tools/regress of LibreELEC, hades-meter).
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

enum class Step
{
  WELCOME, //!< what it is, which meter there is, what can be undone
  FILM, //!< something is playing, which would stop
  CODES, //!< the meter needs codes that Hades does not have
  FETCHING, //!< ... they are on their way
  BUSY, //!< the meter, or the screen, is being got ready
  COVER, //!< the meter reads its dark first
  AIM, //!< the meter is put on the square; what it reads is shown
  CHECKING, //!< (nothing is drawn over the screen)
  AIMED, //!< it reads well
  KIND, //!< of display
  SIGNAL, //!< SDR or HDR
  MODE, //!< the TV's own picture mode
  AMOUNT,
  READY, //!< what is about to happen
  MEASURING, //!< (nothing is drawn over the screen)
  PAUSED,
  UNPLUGGED, //!< in the middle
  RESULT,
  COMPARE, //!< half with it and half without
  KEPT,
  UNDONE,
  TROUBLE,
  CLOSED,
};

enum class Amount
{
  LOOK, //!< measure, and write down what the display has
  GREYS,
  ALL,
};

enum class Press
{
  NEXT, //!< the main button of the screen
  BACK,
  CLOSE,
  PICK, //!< one of a list, by its number
  FILE, //!< ... or by its name
  AGAIN,
  COMPARE,
  KEEP,
  REPORT,
  UNDO, //!< 0: SDR, 1: HDR
  COLOURS, //!< how many are measured for the 3D LUT
  WINDOW, //!< percent of the screen
  ADVANCED, //!< AMOUNT: these three are seen
  GAMMA, //!< what an SDR picture is for: 0: BT.1886, 1: 2.2, 2: 2.4
  ADAPT, //!< HDR: Hades adapts it to the display
  FORGET, //!< the codes of a meter
};

struct Pressed
{
  Press what = Press::NEXT;
  int number = 0;
  std::string text;
};

//! What the player says of the display in use
struct Screen
{
  std::string name;
  //! why it cannot be measured in each: empty (it can), "none" (the display or the player has no HDR), "as-hdr" (SDR goes
  //! out in HDR), "no-gpu" (this computer draws neither)
  std::string sdr;
  std::string hdr;
  bool adapts = false; //!< Hades adapts HDR to it already
};

//! What can be undone
struct Undo
{
  bool there = false;
  std::string when;
};

class IWorld
{
public:
  virtual ~IWorld() = default;
  //! The meters that are plugged in: their names, for people
  virtual std::vector<std::string> Plugged() = 0;
  virtual Screen Display() = 0;
  virtual bool Film() = 0; //!< something plays that is not of the guide
  //! The black video of a signal, and nothing over it but the guide; returns once colours can be shown on it. Empty, or
  //! what happened: "clip" (it does not play), "way" (it goes out in a way that Hades does not correct)
  virtual std::string Play(bool hdr) = 0;
  virtual void End() = 0; //!< the picture of before (it may be called at any time, and more than once)
  //! Nothing is over the video. It returns at once, and asks nothing of the guide: it is called with its state locked
  virtual void Alone(bool alone) = 0;
  virtual bool Covered() = 0; //!< a window that is not of the guide waits for an answer over it
  virtual bool Show(const Patch& patch) = 0; //!< as IBench::Show()
  virtual void Take(const Correction& correction) = 0;
  virtual void Half(bool half) = 0; //!< the left half goes without the corrections
  virtual void Sleep(double seconds) = 0;
  virtual double Clock() = 0;
  virtual Undo CanUndo(bool hdr) = 0;
  virtual bool GoBack(bool hdr) = 0;
  //! The corrections and what the display has, in the settings. Empty, or what happened ("write", "full")
  virtual std::string Keep(const Result& result, const Wanted& wanted, bool adapts, const std::string& kind) = 0;
  virtual std::vector<std::string> Files() = 0; //!< the corrections for meters that there are (.ccss, .ccmx)
  virtual bool File(const std::string& name, std::string& data) = 0;
  virtual std::string Report(const std::string& text) = 0; //!< the name of the file; empty: not written
  virtual bool HasCodes() = 0; //!< those that some meters ask for
  //! ... brings them: empty, or "net", "bad", "write"; "stopped" as soon as `stop` says so
  virtual std::string Fetch(const std::function<bool()>& stop) = 0;
  virtual bool ForgetCodes() = 0;
  virtual void Changed() = 0; //!< Now() is another
};

//! CMeterLink, or what takes its place in a test
class IMeter
{
public:
  virtual ~IMeter() = default;
  virtual std::string Open() = 0;
  virtual std::string Choose(const std::string& kind) = 0;
  virtual std::string Correct(const std::string& file) = 0;
  virtual std::string Black() = 0;
  virtual Reading Read() = 0;
  virtual std::string Again() = 0;
  virtual CMeterLink::Meter What() = 0;
  virtual void Cancel() = 0;
  virtual void Close() = 0;
};

struct State
{
  unsigned int screen = 0; //!< another number for each screen: what is pressed says which one it was on
  Step step = Step::CLOSED;
  std::string trouble; //!< TROUBLE: WhyId(), a word of hades-meter's or one of IWorld's
  Step from = Step::WELCOME; //!< ... what it was doing
  // the meter
  std::vector<std::string> plugged;
  bool codes = false; //!< there are codes kept, for the meters that ask for them
  std::string meter; //!< the name of the one that is open
  bool alike = false; //!< it reads every display in the same way (CMeterLink::Meter::alike)
  bool must = false; //!< it is covered first
  double light = -1.0; //!< AIM: what it reads, cd/m2
  bool steady = false;
  Facts facts; //!< AIMED and RESULT
  // what is chosen
  std::string kind; //!< a word of CMeterLink::KINDS, "any", or "file"
  std::string file;
  std::vector<std::string> files;
  Screen display;
  bool hdr = false;
  Amount amount = Amount::ALL;
  int colours = 120;
  int window = 10;
  int gamma = 0;
  std::array<double, 3> minutes{}; //!< that each amount takes, more or less
  // how it goes
  Stage stage = Stage::CHECK;
  int done = 0;
  int of = 0;
  double left = -1.0; //!< seconds, more or less; under 0: not known
  // what there is
  Result result; //!< (without its readings)
  bool adapt = false;
  bool undoAfter = false; //!< KEPT: that can be undone
  std::array<Undo, 2> undo; //!< of SDR and of HDR
  int shown = 0; //!< COMPARE: which colour
  bool advanced = false; //!< AMOUNT: what few people change is seen
  bool readings = false; //!< there is something to say in a report
  std::string report; //!< the name of the file that was written; "-": it could not be

  //! The greys alone are corrected, to the white that the display has (Wanted::ownWhite)
  bool Own() const { return alike && kind != "file"; }
};

class CGuide
{
public:
  CGuide(IWorld& world, IMeter& meter) : m_world(world), m_meter(meter) {}

  //! All of it, until it is closed (the thread's). \param first what was pressed on its first screen already: a page that
  //! shows it while the guide is closed (CSession::Offer())
  void Run(std::optional<Pressed> first = std::nullopt);
  //! Any thread: what was pressed, on which screen (State::screen; 0: whichever it is). False: it is not of it any more
  bool Do(const Pressed& pressed, unsigned int screen = 0);
  void Poke(); //!< any thread: a meter was plugged in or out
  void Quit(); //!< any thread: it ends as soon as it can
  State Now() const;

  static constexpr double IDLE = 600.0; //!< seconds that its video, or a meter that reads, waits for a person
  //! The colours that are compared, half and half
  static const std::vector<Vec>& Compared(bool hdr);
  //! Readings that a measurement takes, more or less: for the time that is left
  static int Readings(Amount amount, bool hdr, int colours, bool own = false);

private:
  friend class CGuideBench;

  Step Take(Step step);
  Step Welcome();
  Step Film();
  Step Codes();
  Step Connect();
  Step Cover();
  Step Start(bool hdr, Step then);
  Step Aim();
  Step Check();
  Step Aimed();
  Step Kind();
  Step Signal();
  Step Mode();
  Step HowMuch();
  Step Ready();
  Step Measure();
  Step Judge();
  Step Compare();
  Step Kept();
  Step GoBack(int which);
  Step Trouble(const std::string& word, Step again, Step back);
  void Report();

  void Enter(Step step); //!< another screen
  template<typename Change>
  void Set(Change&& change)
  {
    {
      std::lock_guard<std::mutex> lock(m_lock);
      change(m_state);
    }
    m_world.Changed();
  }
  //! Waits for one of these. CLOSE: it was closed. BACK: nobody came in that time (0: it waits for ever, and once IDLE
  //! went by, without its video). PICK of -1: Poke(), where that is wanted
  Pressed Wait(std::initializer_list<Press> any, double most = 0.0, bool pokes = false);
  bool Next(std::initializer_list<Press> any, Pressed& pressed); //!< ... if there is any
  Wanted WantedNow() const;
  bool Clean(); //!< black, and the guide over it
  //! The meter was unplugged: waits for it, and for its place on the screen. Empty: it is there; "stopped"
  std::string Again(bool place);

  IWorld& m_world;
  IMeter& m_meter;
  mutable std::mutex m_lock;
  std::condition_variable m_woken;
  State m_state;
  std::deque<Pressed> m_pressed;
  bool m_poked = false;
  std::atomic<bool> m_quit{false};
  std::atomic<bool> m_stop{false}; //!< the measurement ends
  std::atomic<bool> m_pause{false};
  // (the thread's)
  std::optional<Pressed> m_first;
  int m_playing = -1; //!< which video is on: 0 SDR, 1 HDR
  double m_bright = 0.6; //!< seconds that a reading of something bright takes
  Result m_result;
  Wanted m_wanted;
};

} // namespace KODI::WINDOWING::GBM::MEASURE
