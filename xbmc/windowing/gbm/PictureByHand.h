/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include "dvbridge_colour.h"
#include "dvbridge_fine.h"
#include "dvbridge_shape.h"
}

#include "windowing/ScreenShape.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: the picture by hand: the values that the user gives the display and the film, as the settings keep them.
 *
 * Two places, and each thing in one of them alone:
 *   - the display's, kept for each display and the same for every film: its fine adjustment
 *     (videoscreen.hadesfinesdr, videoscreen.hadesfinehdr) and its own colours (videoscreen.hadesdisplaycolours), as text;
 *   - the film's, which a picture profile can hold: the shape of the curve, the colour and the curve drawn by hand, as
 *     integers, and the curves that were drawn (videoscreen.hadescurves), as text.
 * The centre of all of it is the empty text and the 0: nothing is then drawn, nor made for the GPU. A text that cannot be
 * read is not half used: it counts as the centre, and the caller says so. Pure logic: a host test runs it (tools/regress
 * of LibreELEC, kodi-host: by_hand_test.cpp).
 */
namespace KODI::WINDOWING::GBM::BY_HAND
{

//! One value of the fine adjustment: its name in the text, its limits, its step and its centre
struct FineValue
{
  const char* name;
  float low;
  float high;
  float step;
  float centre;
  int decimals;
  float& (*of)(dvbridge_fine&);
};

inline const std::array<FineValue, 11>& FineValues()
{
  using F = dvbridge_fine;
  static const std::array<FineValue, 11> values{{
      {"black", -5.0f, 5.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.black; }},
      {"white", -50.0f, 0.0f, 0.5f, 0.0f, 1, [](F& f) -> float& { return f.white; }},
      {"gamma", -0.5f, 0.5f, 0.01f, 0.0f, 2, [](F& f) -> float& { return f.gamma; }},
      {"red", -20.0f, 20.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.gain[0]; }},
      {"green", -20.0f, 20.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.gain[1]; }},
      {"blue", -20.0f, 20.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.gain[2]; }},
      {"redlow", -5.0f, 5.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.offset[0]; }},
      {"greenlow", -5.0f, 5.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.offset[1]; }},
      {"bluelow", -5.0f, 5.0f, 0.1f, 0.0f, 1, [](F& f) -> float& { return f.offset[2]; }},
      {"temperature", 4000.0f, 10000.0f, 50.0f, DVBRIDGE_FINE_TEMPERATURE, 0,
       [](F& f) -> float& { return f.temperature; }},
      {"tint", -20.0f, 20.0f, 0.5f, 0.0f, 1, [](F& f) -> float& { return f.tint; }},
  }};
  return values;
}

//! A number as the texts write it: with a point, whatever the language of the system
inline std::string Number(double value, int decimals)
{
  char text[48];
  const auto end = std::to_chars(text, text + sizeof(text), value, std::chars_format::fixed, decimals);
  std::string out(text, end.ptr);
  // (no "-0.0", and no zeros at the end: "0.4", not "0.40")
  if (out.find('.') != std::string::npos)
  {
    out.erase(out.find_last_not_of('0') + 1);
    if (out.back() == '.')
      out.pop_back();
  }
  return out == "-0" ? "0" : out;
}

//! The number that a text is, all of it; none where it is not one
inline std::optional<double> NumberOf(std::string_view text)
{
  while (!text.empty() && text.front() == ' ')
    text.remove_prefix(1);
  while (!text.empty() && text.back() == ' ')
    text.remove_suffix(1);
  double value = 0;
  const auto end = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || end.ec != std::errc() || end.ptr != text.data() + text.size() || !std::isfinite(value))
    return {};
  return value;
}

//! The parts of a text between one sign and the next
inline std::vector<std::string_view> Split(std::string_view text, char sign)
{
  std::vector<std::string_view> parts;
  for (size_t at = 0; at <= text.size();)
  {
    const size_t next = std::min(text.find(sign, at), text.size());
    parts.push_back(text.substr(at, next - at));
    at = next + 1;
  }
  return parts;
}

/*!
 * \brief The fine adjustment that a text says ("black=0.4;red=-1.5;temperature=6200"): what it does not name is in its
 *        centre, and a value past its limits is held at them. None where it names what there is not, or twice the same.
 */
inline std::optional<dvbridge_fine> FineOf(std::string_view text)
{
  dvbridge_fine fine;
  dvbridge_fine_centre(&fine);
  std::array<bool, 11> seen{};
  for (const std::string_view part : Split(text, ';'))
  {
    if (part.find_first_not_of(' ') == std::string_view::npos)
      continue;
    const size_t equals = part.find('=');
    if (equals == std::string_view::npos)
      return {};
    std::string_view name = part.substr(0, equals);
    name.remove_prefix(std::min(name.find_first_not_of(' '), name.size()));
    const auto value = NumberOf(part.substr(equals + 1));
    bool found = false;
    for (size_t i = 0; value && i < FineValues().size(); ++i)
      if (const FineValue& v = FineValues()[i]; name == v.name && !seen[i])
      {
        v.of(fine) = std::clamp(static_cast<float>(*value), v.low, v.high);
        seen[i] = found = true;
      }
    if (!found)
      return {};
  }
  return fine;
}

//! ... and the text of one: only what is out of its centre
inline std::string FineText(dvbridge_fine fine)
{
  std::string text;
  for (const FineValue& v : FineValues())
  {
    const std::string value = Number(std::clamp(v.of(fine), v.low, v.high), v.decimals);
    if (value != Number(v.centre, v.decimals))
      text += (text.empty() ? "" : ";") + std::string(v.name) + '=' + value;
  }
  return text;
}

//! The gamma that all of "Brighter in 3D" takes away from that of the display: the light of a grey in the middle of the
//! signal grows by some 40 %
constexpr float RAISE_3D = 0.5f;

/*!
 * \brief The midtones of a picture shown in 3D raised for the glasses, by a share of RAISE_3D (percent), over the fine
 *        adjustment of the display: the black and the peak stay where they are, and each eye has the same. Both together
 *        keep the limits of the fine adjustment
 */
inline void RaiseFor3D(dvbridge_fine& fine, int percent)
{
  if (percent <= 0)
    return;
  fine.gamma -= RAISE_3D * static_cast<float>(std::min(percent, 100)) / 100.0f;
  dvbridge_fine_hold(&fine);
}

//! What a colour changes, for kodi.log
inline std::string ColourText(const dvbridge_colour& colour)
{
  static constexpr std::array<const char*, DVBRIDGE_COLOURS> names{"red", "yellow", "green", "cyan", "blue", "magenta"};
  std::string text;
  const auto add = [&text](const std::string& what, float saturation, float hue)
  {
    if (saturation != 0.0f || hue != 0.0f)
      text += (text.empty() ? "" : ", ") + what + " saturation " + Number(saturation, 0) + " hue " + Number(hue, 0);
  };
  add("all", colour.saturation, colour.hue);
  for (int i = 0; i < DVBRIDGE_COLOURS; ++i)
    add(names[static_cast<size_t>(i)], colour.saturation_of[i], colour.hue_of[i]);
  return text;
}

//! The colours of a display: red, green, blue and white, x and y of each (CIE 1931)
using Colours = std::array<float, 8>;

inline std::optional<Colours> ColoursOf(std::string_view text)
{
  Colours xy{};
  size_t n = 0;
  for (const std::string_view part : Split(text, ' '))
  {
    if (part.empty())
      continue;
    const auto value = NumberOf(part);
    if (!value || n == xy.size() || *value <= 0.0 || *value >= 1.0)
      return {};
    xy[n++] = static_cast<float>(*value);
  }
  return n == xy.size() ? std::optional<Colours>(xy) : std::nullopt;
}

inline std::string ColoursText(const Colours& xy)
{
  std::string text;
  for (const float value : xy)
    text += (text.empty() ? "" : " ") + Number(value, 4);
  return text;
}

//! At most this many curves, bytes of the name of one, and bytes of all of the text
constexpr size_t MAX_CURVES = 32;
constexpr size_t MAX_CURVE_NAME = 40;
constexpr size_t MAX_CURVES_TEXT = 16384;
constexpr int MAX_CURVE_ID = 999;
//! The most light that a point has, in cd/m2
constexpr float MAX_POINT = 10000.0f;

//! A curve that the user drew
struct Curve
{
  int id = 0; //!< 1 to MAX_CURVE_ID: what a profile keeps of it
  std::string name;
  bool fixed = false; //!< it is the curve, whatever the scene; else it goes over the automatic one
  float peak = 0; //!< of the display that it was drawn for, cd/m2
  std::vector<std::array<float, 2>> points; //!< the light of the film and that of the display, cd/m2
};

/*!
 * \brief Whether a curve leaves the film in the dark: what it has at 100 cd/m2, the light of a white wall in a room, comes
 *        out under 5, or under a twentieth of the display that has less than 100. One like that is no taste: it is a
 *        screen on which nothing is seen, menus aside
 */
inline bool CurveLeavesDark(const Curve& curve)
{
  float film = 0.0f, display = 0.0f, out = curve.points.empty() ? 0.0f : curve.points.back()[1];
  for (const auto& point : curve.points)
  {
    if (point[0] >= 100.0f)
    {
      out = point[0] > film ? display + (point[1] - display) * (100.0f - film) / (point[0] - film) : point[1];
      break;
    }
    film = point[0];
    display = point[1];
  }
  return out < std::min(5.0f, curve.peak / 20.0f);
}

//! Whether a curve can be drawn: it rises, it leaves something to be seen, and it has a name that the text can keep
inline bool CurveValid(const Curve& curve)
{
  if (curve.id < 1 || curve.id > MAX_CURVE_ID || curve.name.empty() || curve.name.size() > MAX_CURVE_NAME ||
      curve.points.empty() || curve.points.size() > DVBRIDGE_SHAPE_POINTS || !(curve.peak >= 1.0f) ||
      !(curve.peak <= MAX_POINT) || curve.name.front() == ' ' || curve.name.back() == ' ' ||
      std::any_of(curve.name.begin(), curve.name.end(),
                  [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == ';' || c == '|'; }))
    return false;
  dvbridge_shape shape{};
  shape.curve = curve.fixed ? DVBRIDGE_SHAPE_FIXED : DVBRIDGE_SHAPE_OVER;
  shape.points = static_cast<int>(curve.points.size());
  shape.made_for = curve.peak;
  for (size_t i = 0; i < curve.points.size(); ++i)
    std::copy(curve.points[i].begin(), curve.points[i].end(), shape.point[i]);
  return dvbridge_shape_valid(&shape) && !CurveLeavesDark(curve);
}

//! What a text says of one, "over or fixed|peak|film:display,film:display...|name", for a number; none where it cannot be
//! read, or is no curve
inline std::optional<Curve> CurveOf(std::string_view text, int id)
{
  const auto fields = Split(text, '|');
  if (fields.size() != 4 || (fields[0] != "over" && fields[0] != "fixed"))
    return {};
  const auto peak = NumberOf(fields[1]);
  if (!peak)
    return {};
  Curve curve{id, std::string(fields[3]), fields[0] == "fixed", static_cast<float>(*peak), {}};
  for (const std::string_view point : Split(fields[2], ','))
  {
    const auto pair = Split(point, ':');
    const auto film = NumberOf(pair[0]), display = pair.size() == 2 ? NumberOf(pair[1]) : std::nullopt;
    if (!film || !display)
      return {};
    curve.points.push_back({static_cast<float>(*film), static_cast<float>(*display)});
  }
  return CurveValid(curve) ? std::optional<Curve>(std::move(curve)) : std::nullopt;
}

/*!
 * \brief The curves that a text keeps, "number|" and what CurveOf() reads of each, and a ";" between one and the next.
 *        Whole or not at all: none where any of it cannot be read
 */
inline std::optional<std::vector<Curve>> CurvesOf(std::string_view text)
{
  std::vector<Curve> curves;
  if (text.size() > MAX_CURVES_TEXT)
    return {};
  if (text.empty())
    return curves;
  for (const std::string_view one : Split(text, ';'))
  {
    const size_t bar = one.find('|');
    const auto id = NumberOf(one.substr(0, bar));
    if (bar == std::string_view::npos || curves.size() == MAX_CURVES || !id || *id < 1 || *id > MAX_CURVE_ID ||
        *id != std::floor(*id))
      return {};
    auto curve = CurveOf(one.substr(bar + 1), static_cast<int>(*id));
    if (!curve || std::any_of(curves.begin(), curves.end(), [&](const Curve& c) { return c.id == curve->id; }))
      return {};
    curves.push_back(std::move(*curve));
  }
  return curves;
}

//! ... and the text of them
inline std::string CurvesText(const std::vector<Curve>& curves)
{
  // (a light of 1000 cd/m2 has no thousandths)
  const auto light = [](float v) { return Number(static_cast<double>(v), v < 1.0f ? 4 : v < 100.0f ? 3 : v < 1000.0f ? 2 : 1); };
  std::string text;
  for (const Curve& curve : curves)
  {
    text += (text.empty() ? "" : ";") + std::to_string(curve.id) + (curve.fixed ? "|fixed|" : "|over|") + light(curve.peak);
    char sign = '|';
    for (const auto& [film, display] : curve.points)
    {
      text += sign + light(film) + ':' + light(display);
      sign = ',';
    }
    text += '|' + curve.name;
  }
  return text;
}

/*!
 * \brief The curves that somebody draws and nobody saved yet, each by a number that no saved one has: what is tried in a
 *        film names one as it names one that is saved, so that it can go back to it
 */
class CDrafts
{
public:
  static constexpr int FIRST = 800; //!< to MAX_CURVE_ID; those that are saved go up from 1

  /*!
   * \param named whether what can go back to a curve still names that number
   * \return its number (one that draws the same, with the same name, keeps the one that it has); 0: it is no curve, or
   *         there is no number left
   */
  int Keep(Curve curve, const std::vector<Curve>& saved, const std::function<bool(int)>& named)
  {
    curve.id = FIRST;
    if (!CurveValid(curve))
      return 0;
    std::erase_if(m_curves, [&named](const auto& one) { return !named(one.first); });
    for (const auto& [id, one] : m_curves)
      if (one.fixed == curve.fixed && one.peak == curve.peak && one.points == curve.points && one.name == curve.name)
        return id;
    for (int id = MAX_CURVE_ID; id >= FIRST; --id)
      if (!m_curves.contains(id) && !named(id) &&
          std::none_of(saved.begin(), saved.end(), [id](const Curve& one) { return one.id == id; }))
      {
        curve.id = id;
        m_curves.emplace(id, std::move(curve));
        return id;
      }
    return 0;
  }
  const Curve* Find(int id) const
  {
    const auto at = m_curves.find(id);
    return at == m_curves.end() ? nullptr : &at->second;
  }

private:
  std::map<int, Curve> m_curves;
};

//! The shape of the mapping's curve that the integers of the settings say (hundredths; dvbridge_shape), with a curve
//! drawn by hand or without one (null)
inline dvbridge_shape ShapeOf(int start, int shoulder, int midtones, int shadows, int colour, const Curve* curve)
{
  const auto share = [](int value) { return static_cast<float>(std::clamp(value, -100, 100)) / 100.0f; };
  dvbridge_shape shape{};
  shape.start = share(start);
  shape.shoulder = share(shoulder);
  shape.midtones = share(midtones);
  shape.shadows = share(shadows);
  shape.colour = share(colour);
  if (curve && CurveValid(*curve))
  {
    shape.curve = curve->fixed ? DVBRIDGE_SHAPE_FIXED : DVBRIDGE_SHAPE_OVER;
    shape.points = static_cast<int>(curve->points.size());
    shape.made_for = curve->peak;
    for (size_t i = 0; i < curve->points.size(); ++i)
      std::copy(curve->points[i].begin(), curve->points[i].end(), shape.point[i]);
  }
  return shape;
}

/*!
 * \brief What each part of it does in the video that plays, for the page and the player information: codes, not words
 */
enum class Part
{
  FINE, //!< the fine adjustment of the display
  FILE, //!< its 3D LUT
  GREYS, //!< its table of greys
  COLOURS, //!< its own colours
  CURVE, //!< the shape of the curve and the curve drawn by hand
  SPEED, //!< the times of the scenes
  PEAK, //!< the peak of the film, typed
  COLOUR, //!< the saturation and the hue
  SCREEN, //!< the shape of the screen (windowing/ScreenShape.h)
  BLACK, //!< the black of the film, learned and taken out (dvbridge_film_black.h)
};
constexpr int PARTS = 10;

enum class State
{
  CENTRE, //!< nothing is set: nothing to do
  APPLIED,
  NO_VIDEO, //!< no video plays
  TV_MAPS, //!< native Dolby Vision, or HDR that the display adapts: the player does not touch it
  NO_SHADERS, //!< a video of the DRM PRIME decoder
  NOTHING_TO_MAP, //!< a picture that goes out as it is, as an SDR video does: it has no curve
  DISPLAY_IN_HDR, //!< an SDR picture that goes out inside HDR: the display is not in the mode that it was adjusted for
  NOT_MEASURED, //!< its scenes are not measured: the measurement is off, or this GPU cannot keep up with it
  FROM_METADATA, //!< Dolby Vision or HDR10+, which say the peak of each scene, or HLG, which has none
  NOT_USABLE, //!< what is set cannot be used (its detail says why)
  LOADING,
  GPU_FAILED, //!< this GPU could not draw it
  TOO_SLOW, //!< it draws it, and does not keep up with the video
  STAYS, //!< native Dolby Vision stays where it is; the menus and the subtitles go into the shape of the screen
  LEARNING, //!< the black of the film is not known yet
  TRUE_BLACK, //!< ... and it is a true one
  NO_BARS, //!< where the film is in its picture is not known yet: native Dolby Vision stays where it is until it is
  SMALLER, //!< native Dolby Vision goes into the shape of the screen made smaller, as the user asked
  STAYS_SMOOTH, //!< ... it did not play smoothly there, and stays where it is in this video
};

//! The names that the page and kodi.log use
inline const char* StateId(State state)
{
  static constexpr const char* ids[] = {"centre", "applied", "novideo", "tv", "prime", "asitis", "inhdr",
                                        "notmeasured", "metadata", "bad", "loading", "gpu", "slow",
                                        "stays", "learning", "trueblack", "nobars",
                                        "smaller", "stayssmooth"};
  return ids[static_cast<int>(state)];
}

inline const char* PartId(Part part)
{
  static constexpr const char* ids[] = {"fine", "file", "greys", "colours", "curve", "speed", "peak", "colour",
                                        "screen", "black"};
  return ids[static_cast<int>(part)];
}

//! The words of a state (strings.po)
inline int StateWord(State state)
{
  static constexpr int words[] = {66820, 66821, 66830, 66822, 66823, 66824, 66730, 66825, 66826, 66827, 66828, 66829, 66849,
                                  66863, 66866, 66867, 66865, 66878, 66879};
  return words[static_cast<int>(state)];
}

//! How the picture that plays goes out, for what can be done with it
enum class Way
{
  NONE, //!< no picture yet
  TV, //!< the display makes it
  PRIME, //!< of the DRM PRIME decoder
  AS_IT_IS, //!< in its own light: an SDR video
  SDR_IN_HDR, //!< an SDR one inside HDR
  MAPPED, //!< mapped to the display by Hades
};

//! What is known of the black of the film
enum class FilmBlack
{
  NOT_MEASURED, //!< nothing says how dark its pictures are
  LEARNING,
  TAKEN_OUT,
  TRUE_BLACK,
};

//! What the state of each part comes from
struct Facts
{
  Way way = Way::NONE;
  struct One
  {
    bool set = false;
    bool bad = false;
    bool loading = false;
  };
  std::array<One, PARTS> parts{};
  bool steps = false; //!< the last picture had the steps that go on it (the fine adjustment, the files and the colour)
  bool failed = false; //!< ... or this GPU could not draw them
  bool colourOut = false; //!< ... or not keep up with the colour, which was taken back (KODI::PICTURE_EXTRAS::CMeter)
  bool hdr10 = false; //!< an HDR10 picture: its light is that of its static metadata, or is measured
  bool measured = false; //!< ... its scenes are measured
  bool native = false; //!< native Dolby Vision, whose picture goes out as it is
  SCREEN_SHAPE::NativeFit fit = SCREEN_SHAPE::NativeFit::NONE; //!< ... and where its film is in the shape of the screen
  FilmBlack black = FilmBlack::NOT_MEASURED;
};

inline State StateOf(Part part, const Facts& facts)
{
  const Facts::One& one = facts.parts[static_cast<size_t>(part)];
  if (!one.set)
    return State::CENTRE;
  // (where the picture goes, whoever makes its light)
  if (part == Part::SCREEN)
  {
    using SCREEN_SHAPE::NativeFit;
    if (facts.way == Way::NONE)
      return State::NO_VIDEO;
    if (!facts.native || facts.fit == NativeFit::THERE || facts.fit == NativeFit::MOVED || facts.fit == NativeFit::LARGER)
      return State::APPLIED;
    return facts.fit == NativeFit::UNKNOWN      ? State::NO_BARS
           : facts.fit == NativeFit::SMALLER    ? State::SMALLER
           : facts.fit == NativeFit::NOT_SMOOTH ? State::STAYS_SMOOTH
                                                : State::STAYS;
  }
  switch (facts.way)
  {
    case Way::NONE:
      return State::NO_VIDEO;
    case Way::TV:
      return State::TV_MAPS;
    case Way::PRIME:
      return State::NO_SHADERS;
    default:
      break;
  }
  const bool mapped = facts.way == Way::MAPPED;
  switch (part)
  {
    case Part::FINE:
    case Part::FILE:
    case Part::GREYS:
      if (facts.way == Way::SDR_IN_HDR)
        return State::DISPLAY_IN_HDR;
      [[fallthrough]];
    case Part::COLOUR:
      return one.bad          ? State::NOT_USABLE
             : part == Part::COLOUR && facts.colourOut ? State::TOO_SLOW
             : one.loading    ? State::LOADING
             : facts.failed   ? State::GPU_FAILED
             : !facts.steps   ? State::LOADING
                              : State::APPLIED;
    case Part::COLOURS:
    case Part::CURVE:
      return !mapped ? State::NOTHING_TO_MAP : one.bad ? State::NOT_USABLE : State::APPLIED;
    case Part::SPEED:
    case Part::PEAK:
      return !mapped                                  ? State::NOTHING_TO_MAP
             : !facts.hdr10                           ? State::FROM_METADATA
             : part == Part::SPEED && !facts.measured ? State::NOT_MEASURED
                                                      : State::APPLIED;
    case Part::BLACK:
      return !mapped                                      ? State::NOTHING_TO_MAP
             : facts.black == FilmBlack::NOT_MEASURED     ? State::NOT_MEASURED
             : facts.black == FilmBlack::LEARNING         ? State::LEARNING
             : facts.black == FilmBlack::TRUE_BLACK       ? State::TRUE_BLACK
                                                          : State::APPLIED;
    case Part::SCREEN:
      break;
  }
  return State::CENTRE;
}

} // namespace KODI::WINDOWING::GBM::BY_HAND
