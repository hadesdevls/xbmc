/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DisplayLut.h"

extern "C"
{
#include "dvbridge_lut.h"
#include "dvbridge_placebo.h"
}
#include "PictureByHand.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CSettings;

/*!
 * \file
 * \brief Hades: the picture by hand (PictureByHand.h) as Kodi's settings and the picture profiles give it, and the steps
 *        that are made of it for the bridges and for Kodi's own renderer.
 *
 * The display's values are those of the display in use, whatever plays (DisplayValues.h keeps them for each); the
 * film's are those of the profile of the video that plays, where one gives them (KODI::SETTINGS::PROFILES::Override()).
 */
namespace KODI::WINDOWING::GBM::BY_HAND
{

//! The six colours, as the settings name them (dvbridge_colour.h)
constexpr std::array<const char*, DVBRIDGE_COLOURS> COLOUR_NAMES{"red", "yellow", "green", "cyan", "blue", "magenta"};

//! The settings of now; null before there are any
std::shared_ptr<CSettings> Settings();

//! The fine adjustment of the display for a kind of picture; bad: its text cannot be read (it counts as its centre)
dvbridge_fine Fine(DISPLAY_LUT::Kind kind, bool* bad = nullptr);

//! How much the midtones of a video are raised while it is shown in 3D (videoplayer.hades3dbrighter, or its profile's), in
//! percent: 0 for one that is not
int BrighterIn3D(unsigned int video);
//! The file of the greys of the display for a kind of picture; empty: none
std::string Greys(DISPLAY_LUT::Kind kind);
//! The colours that the user measured of the display; none where nothing is typed, or it cannot be read (bad)
std::optional<Colours> DisplayColours(bool* bad = nullptr);
//! Why those that are set cannot be used, in English; empty: they can, or none are set
std::string ColoursWhy();
//! ... of these
std::string ColoursWhy(const Colours& colours);
//! White and primaries of the films (BT.709): what is there to start from where nothing was typed
constexpr Colours COLOURS_709{0.64f, 0.33f, 0.30f, 0.60f, 0.15f, 0.06f, 0.3127f, 0.3290f};

//! The label and the help of each value of the fine adjustment, in the order of FineValues(), and how it is written
struct FineWord
{
  int label;
  int help;
  const char* format;
};
constexpr std::array<FineWord, 11> FINE_WORDS{{{66785, 66796, "{:+.1f} %"},
                                               {66786, 66797, "{:+.1f} %"},
                                               {66787, 66798, "{:+.2f}"},
                                               {66788, 66799, "{:+.1f} %"},
                                               {66789, 66799, "{:+.1f} %"},
                                               {66790, 66799, "{:+.1f} %"},
                                               {66791, 66800, "{:+.1f} %"},
                                               {66792, 66800, "{:+.1f} %"},
                                               {66793, 66800, "{:+.1f} %"},
                                               {66794, 66801, "{:.0f} K"},
                                               {66795, 66802, "{:+.1f}"}}};

//! The saturation and the hue of the film (video: as VideoPicture::doviVideo; profiled: a profile gave any of it)
dvbridge_colour Colour(unsigned int video, bool* profiled = nullptr);
//! The shape of the curve, with the curve drawn by hand that is chosen; missing: one is chosen that is not there
dvbridge_shape Shape(unsigned int video, bool* profiled = nullptr, bool* missing = nullptr);
//! The curves that the user drew
std::vector<Curve> Curves(bool* bad = nullptr);
//! One that is being drawn (CDrafts), kept for the video that it is tried in; its number, or 0. Any thread
int KeepDraft(Curve curve, const std::function<bool(int)>& named);
//! ... and the one with that number, where none that is saved has it
std::optional<Curve> Draft(int id);

//! How long the mapping takes to rise and to fall within a scene, in seconds (0: at once, and never)
struct Speeds
{
  float rise = 0.0f;
  float fall = 0.0f;
};
Speeds SceneSpeeds(unsigned int video);
//! Whether the user asked for the black of a film whose black is grey to be learned and taken out (dvbridge_film_black.h)
bool RaisedBlack(unsigned int video);
//! Whether what is laid over a film is left out of what is measured of its scenes (dvbridge_measured_params.leave_burnt)
bool LeaveBurnt(unsigned int video);
//! The peak of the film that the user typed, cd/m2; 0: none
float FilmPeak(unsigned int video);

/*!
 * \brief What the user set, in a mapping made already: the shape of its curve and, where the display's own colours are
 *        typed, no colour outside of them. why: where those colours cannot be used, why, in English
 */
void Into(dvbridge_hdr10_mapping& mapping, unsigned int video, bool* profiled = nullptr, std::string* why = nullptr);

//! The gamut that a mapping maps to, in words for kodi.log
std::string GamutText(const dvbridge_hdr10_mapping& mapping);
//! What of a mapping the user set by hand, in words for kodi.log; empty: nothing
std::string Told(const dvbridge_hdr10_mapping& mapping);

//! The signal that a picture goes out in, for the steps that work on its light
struct Signal
{
  bool pq = false;
  double peak = 100.0; //!< the most that the display gives, cd/m2 (its white, in SDR)
  double gamma = 2.4;
  std::array<double, 8> container{}; //!< the primaries of the signal, and its white
  std::array<double, 8> gamut{}; //!< ... and those of what the display shows of it
  bool operator==(const Signal&) const = default;
};
//! ... of a picture that a mapping makes
Signal SignalOf(const dvbridge_hdr10_mapping& mapping);
//! ... of an SDR picture drawn as it is, in the container that it goes out in, on the display that the settings say
Signal SignalOfSdr(DISPLAY_LUT::Gamut container);

//! The display that videoscreen.hadesdvsdrtarget says, or the white and the gamma set for a custom one; source: the
//! primaries of the video, or null
dvbridge_hdr10_mapping SdrTarget(const std::shared_ptr<CSettings>& settings, const float* source);

/*!
 * \brief The steps that are worked out, kept until what they are of changes (the render thread)
 */
class CSteps
{
public:
  //! Whether the steps kept are those of these values and this signal
  bool Are(const dvbridge_fine& fine, const dvbridge_colour& colour, const Signal& signal) const;
  //! ... and makes them: whoever was given the ones of before has let go of them
  void Make(const dvbridge_fine& fine, const dvbridge_colour& colour, const Signal& signal);
  const dvbridge_lut* Fine() const { return m_fineStep.get(); }
  const dvbridge_lut* Colour() const { return m_colourStep.get(); }

private:
  struct Free
  {
    void operator()(dvbridge_lut* lut) const { dvbridge_lut_free(&lut); }
  };
  bool m_made = false;
  dvbridge_fine m_fine{};
  dvbridge_colour m_colour{};
  Signal m_signal;
  std::unique_ptr<dvbridge_lut, Free> m_fineStep;
  std::unique_ptr<dvbridge_lut, Free> m_colourStep;
};

} // namespace KODI::WINDOWING::GBM::BY_HAND
