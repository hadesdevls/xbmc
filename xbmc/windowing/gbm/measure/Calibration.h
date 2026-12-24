/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Colour.h"
#include "Correction.h"
#include "DisplayModel.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

/*!
 * \file
 * \brief Hades: a calibration with a meter, from the first reading to the proof that it is better.
 *
 *   Check()      that the meter reads this screen, how much its readings dance, how long the
 *                display takes to change and how much light there is in the room. It changes
 *                nothing.
 *   Look()       the light, the black and the colours that the display has, and how far some colours
 *                of films are from what they should be. It changes nothing either.
 *   Calibrate()  the light, the black and the colours that the display has; the table of greys,
 *                measured again and again until it gets no better; the colours, by a model of the
 *                display (DisplayModel.h) that some readings of its own result put right; and
 *                colours that nothing was made with, with and without the correction. What did not
 *                make them better is not in the result.
 *
 * A meter that cannot say which colour a light is (Wanted::ownWhite) still sees the same light in
 * the same way every time: it can say whether all of the greys are of one colour, and how bright
 * each one is. With it the greys are put right to the white of the display itself, and nothing
 * else is.
 *
 * It draws nothing and opens nothing: it asks for all of it from a bench (IBench), which is the
 * player's screen and a meter, or a display that is not there (tools/regress of LibreELEC,
 * hades-meter). On a thread of its own: it waits.
 *
 * What it takes care of:
 *   - the light of a display changes as it warms up, and that of an OLED with how much of it is lit
 *     and for how long: every colour is a window of the same size on the same background, a
 *     reference is read every few of them and what is between two is corrected by both, and what is
 *     very bright is followed by a rest;
 *   - nothing bright stays on the screen without being read (MOST_ON): while it works out something
 *     there is black;
 *   - the readings of a meter are not exact: a correction is not made out of what is noise;
 *   - what cannot be stops it, and it says why: a reading that is not a number, light that does not
 *     change with the screen, a reference that is another from one reading to the next (the meter
 *     fell, or somebody changed the brightness).
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

//! Which corrections go over a colour on its way to the display
enum class With
{
  NOTHING, //!< not even those that the display had
  GREYS, //!< the table of greys of the last Take()
  ALL, //!< ... and its 3D LUT
};

//! What is shown: a window of this colour in the middle of the screen, on black
struct Patch
{
  Vec signal{}; //!< 0 to 1, as a video would have it
  With with = With::NOTHING;
  double window = 0.1; //!< the share of the screen that it takes
};

//! A reading of the meter
struct Reading
{
  std::string error; //!< a word of hades-meter's ("gone", "silent"...); empty: xyz is good
  Vec xyz{};
};

enum class Stage
{
  CHECK,
  DISPLAY, //!< what it has
  GREYS,
  COLOURS,
  WORKING, //!< nothing is read
  PROOF,
};

//! What it needs of the world. Any of them may take its time
class IBench
{
public:
  virtual ~IBench() = default;
  //! Returns once it is on its way to the display. false: it cannot be shown (the window went away)
  virtual bool Show(const Patch& patch) = 0;
  virtual Reading Read() = 0;
  //! The corrections that Show() is to use from here on
  virtual void Take(const Correction& correction) = 0;
  virtual void Wait(double seconds) = 0;
  virtual double Clock() = 0; //!< seconds
  virtual bool Stopped() = 0; //!< somebody wants it to end
  //! The meter was unplugged: true once it is there again, as it was
  virtual bool Recover() = 0;
  virtual void Progress(Stage stage, int done, int of) = 0;
};

enum class Why
{
  DONE,
  STOPPED, //!< somebody ended it
  SCREEN, //!< a colour could not be shown
  METER, //!< its error is in Result::error
  SAME, //!< the readings do not change with the screen: it is not looking at it
  DANCES, //!< the readings of one colour are too far from each other
  ROOM, //!< there is too much light where there should be black
  MOVED, //!< the reference is another: the meter moved, or the display's settings were changed
  ODD, //!< the display does not get brighter with the signal, or its colours are not three
};
const char* WhyId(Why why);

struct Wanted
{
  Transfer transfer = Transfer::BT1886;
  Gamut gamut = BT709;
  int colours = 120; //!< readings for the 3D LUT; 0: the greys alone
  int side = 33; //!< of the 3D LUT
  double window = 0.1;
  //! the greys alone, to the white that the display has; its colours stay as they are
  bool ownWhite = false;
};

//! What the display has, as it is
struct Facts
{
  double white = 0.0; //!< cd/m2, in the window
  Vec black{};
  Xy red, green, blue, whiteAt;
  double rise = 0.3; //!< seconds until it shows what it was asked for, when that is brighter,
  double fade = 1.0; //!< and when it is darker
  Noise noise; //!< of the meter, on it
  double seconds = 0.0; //!< that a reading of its black takes
  //! of its greys, as it is (the power that takes a signal to its light); 0: not known, or PQ
  double gamma = 0.0;
  bool turns = false; //!< it turns the colours of the signal into its own ones
  double drift = 0.0; //!< the most that the light of any of the three changed while it was read
};

//! How far colours are from what they should be (BT.2124: 1 is about what is seen, side by side)
struct Error
{
  double mean = 0.0;
  double most = 0.0; //!< of nine in ten
  double worst = 0.0;
};

struct Line //!< of what was read, for the report
{
  double at = 0.0;
  Patch patch;
  Vec xyz{};
  std::string error;
};

struct Result
{
  Why why = Why::DONE;
  std::string error;
  Facts facts;
  //! with the correction, cd/m2: less, where its white had too much of a colour
  double white = 0.0;
  Xy aim; //!< Wanted::ownWhite: the white that was sought, as the meter sees it
  bool greys = false; //!< the table is better than nothing, and is in correction
  bool cube = false; //!< ... and the 3D LUT better than the table alone
  Correction correction;
  Error before, afterGreys, afterAll; //!< of the colours of the proof
  Error after; //!< ... with what is in correction
  //! the same two in CIEDE2000, which is the one that people know for SDR
  Error before2000, after2000;
  Error greysBefore, greysAfter; //!< of the greys alone
  double guess = 0.0; //!< how well the model knew the display
  std::vector<Line> lines;
  double seconds = 0.0;
  bool Better() const { return greys || cube; }
};

class CCalibration
{
public:
  explicit CCalibration(IBench& bench) : m_bench(bench) {}

  Result Check(const Wanted& wanted);
  Result Look(const Wanted& wanted);
  Result Calibrate(const Wanted& wanted);

  //! What a result says to who reads it: words and numbers, and nothing of who has it
  static std::string Report(const Result& result, const Wanted& wanted, const std::string& meter,
                            const std::string& display);

  //! seconds that a bright colour is on the screen at the most
  static constexpr double MOST_ON = 20.0;

private:
  struct Stop
  {
    Why why;
    std::string error;
  };
  struct Reference
  {
    double at = 0.0;
    Vec light{}; //!< of each primary, as shares of what the first one had
  };
  struct Raw
  {
    double at = 0.0;
    Vec xyz{};
  };

  struct GreyLevel
  {
    double share = 0.0; //!< of the signal of white
    Vec device{}; //!< the signal of the display that is in the table for it
    std::vector<std::pair<Vec, Raw>> tries; //!< those that it has had, and what each one gave
    Vec best{}; //!< the one that was the nearest,
    Raw read; //!< and what it gave
    double step = 1.0; //!< how much of what it lacks the next one tries
  };

  void Prepare(bool all);
  void MakeGreys();
  void FindOwn(const std::vector<Patch>& patches, const std::vector<Raw>& read);
  void MakeColours();
  void Prove(bool look);
  Result Run(const Wanted& wanted, const std::function<void()>& steps);

  void Show(const Patch& patch);
  void Dark();
  Raw Read();
  Raw ReadWell(); //!< more than once where one is not enough
  Raw ReadSure(); //!< until two in a row say the same: what a lot hangs from
  void ReadReference(bool first);
  Vec At(double when) const; //!< the light of each primary then
  Vec Straight(const Raw& raw, double to) const; //!< as it would have been then
  std::vector<Raw> Measure(const std::vector<Patch>& patches, const std::function<void(int)>& done);
  //! \brief Read again what is far from what was to be expected, and keep what is said then if it is another thing
  //! \param away how far each one is; below 0, one that is not to be looked at
  //! \param least what is never far
  //! \return the ones that were read again
  std::vector<size_t> ReadDoubtful(const std::vector<Patch>& patches,
                                   std::vector<Raw>& read,
                                   const std::vector<double>& away,
                                   double least);
  //! \brief How far each grey is from what the ones beside it say
  std::vector<double> FromBeside(const std::vector<Patch>& patches, const std::vector<Raw>& read) const;
  double Settle(const Vec& from, const Vec& to);
  void Settled();

  void Say(Stage stage, int done, int of) { m_bench.Progress(stage, done, of); }
  Patch Of(const Vec& signal, With with) const { return {signal, with, m_wanted.window}; }
  CTarget Target(double white) const
  {
    return {m_wanted.transfer, m_aim, white, m_result.facts.black, m_light};
  }
  Vec Even(const Vec& xyz) const;
  void LearnResponse(const std::vector<Patch>& patches, const std::vector<Raw>& read);
  double MostWhite(const Vec& device, const Vec& xyz) const;
  double Judge();
  void Improve();
  void Refresh();
  void TakeTable();
  void SetNative();
  Vec Device(const Vec& native) const;
  Cube MakeCube(const CDisplayModel& model, const CTarget& target) const;

  IBench& m_bench;
  Wanted m_wanted;
  Gamut m_aim = BT709; //!< what it is to have: that of the signal, or its own, as the meter sees it
  double m_light = 1.0; //!< and how much of the light that PQ says
  Result m_result;
  double m_start = 0.0;
  double m_deviceTop = 1.0; //!< the signal from which the display is no brighter
  std::vector<Reference> m_references;
  Mat m_mix{}; //!< the light of the three primaries to XYZ, over black
  Mat m_unmix{};
  Vec m_base{}; //!< the light of each in the first reference
  Patch m_shown;
  double m_shownAt = 0.0;
  double m_fellAt = 0.0; //!< when something on it last got darker
  double m_brightest = 0.0; //!< of the readings of what is on the screen
  std::vector<GreyLevel> m_levels;
  std::array<CCurve, 3> m_response; //!< Even() of each of the three, for its signal in a grey
  //! linear light of the display's own primaries to that of the signal's
  std::optional<Mat> m_native;
};

} // namespace KODI::WINDOWING::GBM::MEASURE
