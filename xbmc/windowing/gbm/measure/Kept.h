/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Calibration.h"

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: what a calibration leaves in the settings, and what was there before it.
 *
 * What was there is written down, whole, before the first of them changes, and the record says so until the last one has
 * changed. So whatever happens in the middle (the power goes, the player ends), the next start finds a record that is not
 * finished and puts it all back: a display is as it was or as it was measured, and never in between. And one that is
 * finished is what "as it was before" goes back to.
 *
 * Pure logic: a host test runs it (tools/regress of LibreELEC, hades-meter).
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

//! A setting and its value, as the file of the settings has it
struct Value
{
  std::string id;
  std::string value;
  bool operator==(const Value&) const = default;
};
using Values = std::vector<Value>;

//! What is to be kept of a measurement
struct Keeping
{
  bool hdr = false;
  Facts facts;
  double white = 0.0; //!< with what is kept, cd/m2
  Transfer transfer = Transfer::BT1886;
  std::string greys; //!< the paths of the corrections; empty: none
  std::string cube;
  //! nothing was corrected: the settings of the user's own corrections stay as they are
  bool corrected = false;
  //! the 3D LUTs are turned off, and there is one for the other kind of picture (Keep() sees to it)
  bool asleep = false;
  //! HDR: Hades adapts it to the display (a correction is only drawn then)
  bool adapts = false;
  //! the colours of the display are written down: those of HDR, or those of SDR where the display has no HDR
  bool colours = false;
};

//! ... of a result, but for the paths of its corrections. \param hasHdr the display takes HDR: its colours are those of HDR
Keeping KeepingOf(const Result& result, const Wanted& wanted, bool adapts, bool hasHdr);

//! The settings of it: those that are written, and nothing else is
Values SettingsOf(const Keeping& keeping);
//! ... all those that it may write, for a kind of picture
const std::vector<std::string_view>& SettingsFor(bool hdr);

//! What there was before a calibration, and what it wrote
struct Record
{
  std::string display; //!< which one (CWinSystemGbm::DisplayLutKey())
  bool hdr = false;
  bool done = false; //!< all of it was written
  std::string when; //!< for people: a date
  std::string meter; //!< ... the name of the meter
  std::string kind; //!< the kind of display that was chosen (a word of CMeterLink::KINDS, or a file)
  Values before;
  Values after;
};

class CRecords
{
public:
  static constexpr size_t MOST = 24; //!< the oldest ones go first
  static constexpr size_t MOST_BYTES = 256 * 1024; //!< of the file

  //! What cannot be read whole is left out, record by record: a file gone wrong never writes a setting
  void Parse(std::string_view text);
  std::string Text() const;

  void Add(Record record);
  //! The last one of a display and a kind of picture; null: none
  const Record* Last(std::string_view display, bool hdr) const;
  //! ... that is not finished, of a display
  const Record* Unfinished(std::string_view display) const;
  void Finish(std::string_view display, bool hdr);
  /*!
   * \brief What to write to go back to before the last one of a display and a kind of picture, which is not finished from
   *        here on
   *
   * now: the value of a setting. What a later calibration, or the user, wrote over it stays; and that later one goes back
   * to before this one too when its turn comes, so the two kinds of picture may be taken back in any order.
   */
  Values Back(std::string_view display, bool hdr, const std::function<std::string(std::string_view)>& now);
  void Drop(std::string_view display, bool hdr); //!< the last one
  const std::vector<Record>& All() const { return m_records; }

private:
  std::vector<Record> m_records;
};

//! Whether anything of what it changed is still there: there is something to go back from
bool IsInUse(const Record& record, const std::function<std::string(std::string_view)>& now);

//! Where the settings and the records are
class IShelf
{
public:
  virtual ~IShelf() = default;
  virtual std::string Get(std::string_view id) = 0;
  virtual bool Set(std::string_view id, const std::string& value) = 0;
  virtual bool Save() = 0; //!< the settings are on the disk when it returns
  virtual std::string Read() = 0; //!< the records
  virtual bool Write(const std::string& text) = 0; //!< ... whole or not at all, and on the disk
  virtual void Remove(const std::string& path) = 0; //!< a correction that nothing uses any more
};

//! Writes the settings of it, with what there was in its record. false: nothing of it is there
bool Keep(IShelf& shelf, Record record, Keeping keeping);
//! Back to before the last calibration of a display, and its corrections go. false: there is none, or it is still there
bool GoBack(IShelf& shelf, std::string_view display, bool hdr);
//! What was left in the middle, back to before it. true: there was something
bool Recover(IShelf& shelf, std::string_view display);

} // namespace KODI::WINDOWING::GBM::MEASURE
