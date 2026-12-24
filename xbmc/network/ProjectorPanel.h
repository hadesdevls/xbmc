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
 * \brief Hades: the projector's own controls: what somebody who looks at them (at the TV, or in the browser of a
 *        phone) sees of it and asks of it. No Kodi in it: the tests run it against a projector made from the manuals.
 *
 *  - Only the thread of the control talks to the projector (CProjectorControl), a few moments at a time (Turn()), so
 *    that a lens memory or a picture mode of the film that plays never waits for it.
 *  - Nothing is asked while nobody looks: whoever does says so every few seconds (Watch()).
 *  - What the projector does not answer is not shown. It is asked what it has once, and what it kept silent about is
 *    not asked again until somebody comes back later.
 *  - While it warms up or cools down it is only asked how it is.
 *  - The lens by hand is locked until it is unlocked, for LENS_SECONDS after the last step.
 *  - The log has what was done and what is not as it was, in a few lines (Diary()): a page that is open for an evening
 *    asks some thousands of questions, whose answers are the same.
 */

#include "ProjectorCommands.h"
#include "ProjectorLink.h"
#include "ProjectorPolicy.h"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace PROJECTOR
{

struct Ask
{
  enum class What : uint8_t
  {
    SET, //!< `item` to `value` (a picture mode: CPanel::ModeText())
    MEMORY, //!< the lens memory `number`
    LENS, //!< a step of the lens (LensMove)
    POWER, //!< 1 on, 0 off
  };
  What what{What::SET};
  Item item{Item::MODE};
  std::string value;
  int number{0};
};

//! What became of something asked, or why it was not taken
enum class Outcome : uint8_t
{
  DONE,
  WAITS, //!< taken: it is done in a moment
  NOT_THAT, //!< the model has no such thing, or no such value
  LOCKED, //!< the lens is locked
  OFF, //!< the projector is off
  CHANGING, //!< it warms up or cools down
  BUSY, //!< too much was asked at once
  REFUSED, //!< it did not take it
  SILENT, //!< it does not answer
};

class CPanel
{
public:
  static constexpr double WATCH_SECONDS = 12.0; //!< for this long after somebody looked
  static constexpr double LENS_SECONDS = 120.0;
  static constexpr double POWER_SECONDS = 5.0; //!< how often it is asked how it is
  static constexpr double SIGNAL_SECONDS = 15.0; //!< ... what it receives
  static constexpr double ALL_SECONDS = 90.0; //!< ... and the rest, which its own remote control changes too
  static constexpr double AGAIN_SECONDS = 4.0; //!< what it kept silent about is asked once more after this
  static constexpr double SILENCE_SECONDS = 600.0; //!< ... and then left alone for this long
  static constexpr int ANSWER_MS = 2000;
  static constexpr double RUN_SECONDS = 2.0; //!< the same thing changed again within this is one line of the diary
  static constexpr size_t MOST_ASKED = 12;
  static constexpr size_t MOST_LATELY = 8;
  static constexpr int MOST_STEPS = 2; //!< of the lens to one side that wait: it stops when the button is released

  //! Something that was asked, and what became of it
  struct Done
  {
    unsigned int number{0};
    Ask ask;
    Outcome outcome{Outcome::DONE};
  };

  struct Reading
  {
    std::string value;
    bool known{false};
  };

  //! What is told of it
  struct Told
  {
    Brand brand{Brand::NONE};
    std::string model; //!< as the projector says it
    uint16_t is{0}; //!< ... and which of MODEL
    Power power{Power::UNKNOWN};
    Failure problem{Failure::NONE}; //!< it does not answer
    std::array<Reading, ITEMS> items;
    std::set<std::pair<Item, std::string>> refused; //!< values that it did not take, with the picture mode that it has
    std::map<Item, std::string> wanted; //!< values asked for that wait, or are being done
    double lensSeconds{0.0}; //!< the lens by hand is unlocked for this long
    bool reading{false}; //!< there is more to ask it
    unsigned int number{0}; //!< of what was asked last and is done, or is not
    Ask last;
    Outcome outcome{Outcome::DONE};
    std::deque<Done> lately; //!< ... with the ones before it, the last one at the end
    unsigned int revision{0}; //!< another one: something above changed

    //! What an item has, or will have in a moment; "": it is not known
    std::string ValueOf(Item item) const;
  };

  // ---- any thread

  //! Somebody looks at it
  void Watch(double now);
  Outcome Put(Ask ask, double now);
  void Unlock(bool unlocked, double now);
  Told Now(double now) const;

  // ---- the thread of the control

  //! Another projector, or none
  void Reset(Brand brand);
  //! What the control learnt of it in a talk of its own
  void Learn(Power power, const std::string& model);
  //! The signal that Hades sends is another, or the control changed the picture mode: what the projector has may be
  //! another
  void Changed();
  //! Whether there is something to talk about now
  bool Wants(double now) const;
  //! How often the thread looks here while somebody watches, in ms; -1: nobody does
  int WaitMs(double now) const;
  //! It could not be reached: what was asked is lost
  void Unreachable(const Result& result, double now);
  /*!
   * \brief What there is to write in the log since the last time: what was changed by hand, how the projector is, and
   *        what it says that is not what it said before (once all of it was asked, in one line)
   * \param all it is the last time: what still waits for something is written too
   */
  std::vector<std::string> Diary(double now, bool all = false);

  struct Turned
  {
    Result result; //!< not Ok(): the talk is over, and it could not be reached
    int power{-1}; //!< 1 it was turned on, 0 off, -1 neither
  };
  /*!
   * \brief A few moments of a talk that is open: what was asked first, then what is not known, until `enough` says so.
   *        The session is closed (CSession::IsOpen()) where it is of no more use.
   * \param first of a talk just opened: it is asked how it is before anything else
   */
  Turned Turn(CSession& session, bool first, const std::function<double()>& clock, const std::function<bool()>& enough);

  // ---- what is in it, that a page and the TV show

  //! The picture modes of the model: those of its manual, or those of its protocol
  static std::vector<ModeName> Modes(Brand brand, uint16_t model);
  //! ... and one of them as the projector says it
  static std::string ModeText(Brand brand, int code);
  static bool CanRead(Brand brand, uint16_t model, Item item);

private:
  bool Watched(double now) const { return now < m_watchedUntil; }
  bool AsksFor(Item item) const; //!< it waits
  void Say(const Ask& ask, Outcome outcome, double now);
  void Stale(Item first, Item last);
  void ForgetRefused();
  bool NextToRead(double now, Item& item) const;
  Outcome Do(CSession& session, const Ask& ask, double now, Turned& turned);
  Result Read(CSession& session, Item item, double now);
  void WriteRun();
  std::string WriteHow();
  std::string WriteItems();

  mutable std::mutex m_lock;
  Told m_told;
  std::deque<Ask> m_asked;
  double m_watchedUntil{0.0};
  double m_lensUntil{0.0};
  double m_powerAt{-1e9}; //!< when it was asked how it is
  double m_signalAt{-1e9};
  double m_allAt{-1e9};
  std::array<bool, ITEMS> m_stale{}; //!< to be asked
  std::array<double, ITEMS> m_silentUntil{}; //!< it kept silent about it
  std::array<uint8_t, ITEMS> m_silences{};
  int m_suspect{-1}; //!< the item after which nothing came: silent about it, or gone

  // (what the diary has already)
  struct Run
  {
    Ask ask;
    Outcome outcome{Outcome::DONE};
    int times{1};
    double at{0.0};
  };
  std::optional<Run> m_run; //!< the last thing that was changed by hand: more of the same may come
  std::vector<std::string> m_lines;
  std::array<std::string, ITEMS> m_written;
  std::array<bool, ITEMS> m_writtenSilent{};
  std::string m_writtenHow;
  unsigned int m_writtenRevision{0}; //!< ... and all of it is written up to this one
  std::string m_why; //!< why it does not answer, as the connection says it
};

// ---- what goes with each kind of film

//! The names of the kinds of signal where they are kept and in a page; the order is that of a list of them
inline constexpr std::array<std::pair<Signal, const char*>, 8> KIND_IDS{{{Signal::SDR, "sdr"},
                                                                         {Signal::HDR10, "hdr10"},
                                                                         {Signal::HLG, "hlg"},
                                                                         {Signal::DOLBY_VISION, "dv"},
                                                                         {Signal::THREE_D, "3d"},
                                                                         {Signal::MENUS, "menus"},
                                                                         {Signal::SDR_BT2020, "sdr2020"},
                                                                         {Signal::SDR_P3, "sdrp3"}}};
Signal KindNamed(std::string_view id);
const char* IdOfKind(Signal kind);

using Extras = std::vector<std::pair<Item, std::string>>;
using KindExtras = std::array<Extras, SIGNAL_KINDS>;
constexpr size_t MOST_KINDS_TEXT = 4096;

/*!
 * \brief What the setting videoscreen.hadesprojectorkinds holds: "hdr10.light=1 hdr10.dynamic=3 sdr.light=0". What it
 *        does not know, or is not whole, is left out: the rest is still read.
 */
KindExtras ReadKinds(std::string_view text);
std::string KindsText(const KindExtras& kinds);
//! ... with that item of that kind set, or not any longer (empty value)
std::string KindsWith(std::string_view text, Signal kind, Item item, const std::string& value);

// ---- the hours of its light

struct HoursSaid
{
  int hundreds{-1}; //!< the last step of 500 h said, in hundreds; -1: none was counted yet
  int limit{0}; //!< the limit that it was said of, in hours, and how much of it: 1 near, 2 reached
  int stage{0};
};
enum class HoursNotice : uint8_t
{
  NONE,
  EVERY, //!< another 500 h
  NEAR, //!< less than HOURS_NEAR to the limit that the person wrote
  REACHED,
};
constexpr int HOURS_EVERY = 500;
constexpr int HOURS_NEAR = 100;
/*!
 * \brief Whether to say something of the hours, and what was said, for the next time. The first count says nothing of
 *        those before it, and one that is less than the one before is a new lamp.
 * \param limit the hours that the person wrote; 0: none
 */
HoursNotice HoursToSay(int hours, int limit, HoursSaid& said);

} // namespace PROJECTOR
