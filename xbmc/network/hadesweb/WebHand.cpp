/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Parts.h"
#include "utils/Variant.h"

#if defined(HAVE_GBM) && defined(HAS_GLES) && defined(HAVE_DVBRIDGE)
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/DisplaySettings.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/ScreenShape.h"
#include "windowing/gbm/PictureByHandKodi.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"

extern "C"
{
#include "dvbridge_colorimetry.h"
}

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/*!
 * \file
 * \brief Hades: the picture by hand from a phone (windowing/gbm/PictureByHand.h), and the shape of the screen
 *        (windowing/ScreenShape.h). What corrects the display is kept for it, as from the window of the TV; what changes
 *        the film is tried like any other value of the picture (Op::TRY), with one thing more: a curve that is being
 *        drawn is of the film as soon as it is moved, and is not among those that are kept until somebody saves it.
 */
namespace HADESWEB::PARTS
{
namespace
{
using namespace KODI::SETTINGS::PROFILES;
using namespace KODI::WINDOWING::GBM::BY_HAND;
namespace BY = KODI::WINDOWING::GBM::BY_HAND;
namespace SCREEN_SHAPE = KODI::WINDOWING::SCREEN_SHAPE;
using KODI::WINDOWING::GBM::CWinSystemGbmGLESContext;
using KODI::WINDOWING::GBM::DISPLAY_LUT::Kind;

constexpr const char* CURVE = CSettings::SETTING_VIDEOSCREEN_HADESCURVE;
constexpr const char* CURVES = CSettings::SETTING_VIDEOSCREEN_HADESCURVES;
constexpr int LIGHTS = 97; //!< greys of a line that the page draws, evenly spaced in PQ up to 10000 cd/m2
constexpr size_t MOST_BESIDE = 2; //!< profiles whose lines are drawn beside

//! What there is for each display, in the order in which History() keeps it after which display it is
constexpr std::array<const char*, 12> OF_DISPLAY{
    CSettings::SETTING_VIDEOSCREEN_HADESFINESDR,        CSettings::SETTING_VIDEOSCREEN_HADESFINEHDR,
    CSettings::SETTING_VIDEOSCREEN_HADESGREYSDR,        CSettings::SETTING_VIDEOSCREEN_HADESGREYHDR,
    CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS, CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE,
    CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT,       CSettings::SETTING_VIDEOSCREEN_HADESEDGETOP,
    CSettings::SETTING_VIDEOSCREEN_HADESEDGEBOTTOM,     CSettings::SETTING_VIDEOSCREEN_HADESEDGELEFT,
    CSettings::SETTING_VIDEOSCREEN_HADESEDGERIGHT,      CSettings::SETTING_VIDEOSCREEN_HADESSCREENDV};

//! The shape of the screen, in the words of the window of the TV: the name that a phone gives to each value, the most that
//! it can be, and what it says and helps with
struct OfScreen
{
  const char* name;
  const char* setting;
  double most;
  uint32_t label;
  uint32_t help;
};
constexpr double TOGGLE = 1; //!< (the most of the only one that is on or off)
constexpr std::array<OfScreen, 7> SCREEN_VALUES{{
    {"shape", CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE, SCREEN_SHAPE::MAX_SHAPE, 66832, 66833},
    {"at", CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT, 2, 66836, 66851},
    {"top", CSettings::SETTING_VIDEOSCREEN_HADESEDGETOP, SCREEN_SHAPE::MAX_EDGE / 10.0, 66852, 66856},
    {"bottom", CSettings::SETTING_VIDEOSCREEN_HADESEDGEBOTTOM, SCREEN_SHAPE::MAX_EDGE / 10.0, 66853, 66856},
    {"left", CSettings::SETTING_VIDEOSCREEN_HADESEDGELEFT, SCREEN_SHAPE::MAX_EDGE / 10.0, 66854, 66856},
    {"right", CSettings::SETTING_VIDEOSCREEN_HADESEDGERIGHT, SCREEN_SHAPE::MAX_EDGE / 10.0, 66855, 66856},
    {"smaller", CSettings::SETTING_VIDEOSCREEN_HADESSCREENDV, TOGGLE, 66876, 66877},
}};

CWinSystemGbmGLESContext* Window()
{
  return dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
}

std::shared_ptr<CSettings> Kodi()
{
  auto settings = BY::Settings();
  return settings && settings->GetSetting(CURVES) ? settings : nullptr;
}

const char* SettingOf(bool greys, bool sdr)
{
  return OF_DISPLAY[(greys ? 2 : 0) + (sdr ? 0 : 1)];
}

void Changed()
{
  SettingsChanged();
  // (a picture that is still is drawn again)
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

// ---------------------------------------------------------------------------------- the display

std::string State(const std::shared_ptr<CSettings>& settings)
{
  const auto* window = Window();
  std::string state = window ? window->DisplayLutKey() : "";
  for (const char* id : OF_DISPLAY)
  {
    const auto setting = settings->GetSetting(id);
    state += '\n' + (setting ? setting->ToString() : std::string());
  }
  return state;
}

//! \return false: it is not a value of that setting, and nothing changed
bool PutIn(const std::shared_ptr<CSettings>& settings, const char* id, const std::string& value)
{
  const auto setting = settings->GetSetting(id);
  return setting && setting->FromString(value) && setting->Equals(value);
}

/*!
 * \brief "sdr.black", "hdr.temperature" a value of the fine adjustment, none: its centre; "sdr", "hdr" all of it (as its
 *        text, or none); "greys.sdr", "greys.hdr" one of the files of the calibration, or none; "colours" x and y of
 *        red, green, blue and white, or none; "screen.shape", "screen.top" a value of the shape of the screen
 *        (SCREEN_VALUES), and "screen" none of it: the frame, whole
 */
void Put(const std::shared_ptr<CSettings>& settings, const Order& order, const CAnswer& answer)
{
  const std::string_view name = order.name;
  const char* id = nullptr;
  std::string value;
  std::vector<const char*> none;
  if (name == "screen")
  {
    if (!order.text.empty())
      return answer(Result::NOT_THAT);
    for (const OfScreen& one : SCREEN_VALUES)
      none.push_back(one.setting);
  }
  else if (name.starts_with("screen."))
  {
    const auto one = std::ranges::find(SCREEN_VALUES, name.substr(7), [](const OfScreen& v) { return std::string_view(v.name); });
    const auto number = order.text.empty() ? std::optional(0.0) : BY::NumberOf(order.text);
    if (one == SCREEN_VALUES.end() || !number || *number < 0.0 || *number > one->most)
      return answer(Result::NOT_THAT);
    id = one->setting;
    const bool edge = one->most == SCREEN_SHAPE::MAX_EDGE / 10.0;
    value = edge                  ? BY::Number(*number, 1)
            : one->most == TOGGLE ? (*number < 0.5 ? "false" : "true")
                                  : std::to_string(std::lround(*number));
  }
  else if (name == "colours")
  {
    id = CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS;
    if (!order.text.empty())
    {
      const auto colours = ColoursOf(order.text);
      if (!colours)
        return answer(Result::NOT_THAT);
      if (const std::string why = ColoursWhy(*colours); !why.empty())
      {
        CVariant no(CVariant::VariantTypeObject);
        no["ok"] = false;
        no["why"] = why;
        return answer(no);
      }
      value = ColoursText(*colours);
    }
  }
  else if (name == "greys.sdr" || name == "greys.hdr")
  {
    id = SettingOf(true, name == "greys.sdr");
    if (!order.text.empty() && (value = CalibrationPath(order.text)).empty())
      return answer(Result::NOT_THAT);
  }
  else if (const std::string_view kind = name.substr(0, 3); (kind == "sdr" || kind == "hdr") && (name.size() == 3 || name[3] == '.'))
  {
    id = SettingOf(false, kind == "sdr");
    if (name.size() == 3)
    {
      const auto fine = FineOf(order.text);
      if (!fine)
        return answer(Result::NOT_THAT);
      value = FineText(*fine);
    }
    else
    {
      const auto one = std::ranges::find(FineValues(), name.substr(4), &FineValue::name);
      const auto number = order.text.empty() ? std::nullopt : BY::NumberOf(order.text);
      if (one == FineValues().end() || (!order.text.empty() && !number))
        return answer(Result::NOT_THAT);
      dvbridge_fine fine = Fine(kind == "sdr" ? Kind::SDR : Kind::HDR);
      one->of(fine) = number ? std::clamp(static_cast<float>(*number), one->low, one->high) : one->centre;
      value = FineText(fine);
    }
  }
  else
    return answer(Result::NOT_THAT);
  // (another value of them can be undone by itself, also one that is moved next)
  static std::string last;
  if (std::exchange(last, order.name) != order.name)
    History().Apart();
  const std::string before = State(settings);
  // (a shape that no screen has is not taken)
  if (id && !PutIn(settings, id, value))
    return answer(Result::NOT_THAT);
  for (const char* one : none)
    if (!PutIn(settings, one, "0"))
      PutIn(settings, one, "false");
  History().Did({0, false, HAND_CHANGED, before, State(settings)}, Clock());
  Changed();
  answer(Result::DONE);
}

// ---------------------------------------------------------------------------------- the curves

//! A light with four figures: what a page draws of it, and what a person reads
double Light(double v)
{
  if (!(v > 0.0))
    return 0.0;
  const double by = std::pow(10.0, 3.0 - std::floor(std::log10(v)));
  return std::round(v * by) / by;
}

//! ... and a value of the display with as many decimals as its text has
double Rounded(double v, int decimals)
{
  return BY::NumberOf(BY::Number(v, decimals)).value_or(0.0);
}

CVariant Told(const Curve& curve)
{
  CVariant one(CVariant::VariantTypeObject), points(CVariant::VariantTypeArray);
  one["id"] = curve.id;
  one["n"] = curve.name;
  one["fixed"] = curve.fixed;
  one["peak"] = Light(static_cast<double>(curve.peak));
  for (const auto& [film, display] : curve.points)
  {
    CVariant point(CVariant::VariantTypeArray);
    for (const float light : {film, display})
      point.push_back(std::round(static_cast<double>(light) * 1e4) / 1e4);
    points.push_back(std::move(point));
  }
  one["p"] = std::move(points);
  return one;
}

//! The one that the film has now, or that the films have where none plays: 0, the automatic one
int CurveNow(const std::shared_ptr<CSettings>& settings)
{
  const auto tried = TRIAL::State().values;
  if (const auto it = std::ranges::find(tried, CURVE, &Set::setting); it != tried.end())
    return it->value;
  return TRIAL::Own(CURVE).value_or(settings->GetInt(CURVE));
}

bool IsSaved(int id)
{
  return std::ranges::any_of(Curves(), [id](const Curve& one) { return one.id == id; });
}

//! Whether something can still go back to the curve with that number
bool Named(int id)
{
  const auto tried = TRIAL::State().values;
  const auto it = std::ranges::find(tried, CURVE, &Set::setting);
  return (it != tried.end() && it->value == id) || OnASide(CURVE, id) || History().Names(CURVE, std::to_string(id));
}

//! Another curve in the film that plays, which can be undone together with those of the same batch
Result TryCurve(int id, int batch)
{
  const auto settings = Kodi();
  const int before = CurveNow(settings);
  const Result done = TryAgain(CURVE, std::to_string(id));
  if (done == Result::DONE)
    History().Did({batch, true, CURVE, std::to_string(before), std::to_string(id)}, Clock());
  return done;
}

//! Another list of those that are kept. \return false: it cannot be, and nothing changed
bool Keep(const std::shared_ptr<CSettings>& settings, const std::vector<Curve>& curves, int batch)
{
  const std::string before = settings->GetString(CURVES), after = CurvesText(curves);
  if (!CurvesOf(after) || (settings->SetString(CURVES, after), settings->GetString(CURVES) != after))
    return false;
  History().Did({batch, false, CURVES_CHANGED, before, after}, Clock());
  Changed();
  return true;
}

//! A name that none of the others has: the one that was asked for, with a number where it is taken; "Curve 3" with none
std::string NameFor(std::string wanted, int id, const std::vector<Curve>& curves)
{
  const auto taken = [&](const std::string& name)
  { return std::ranges::any_of(curves, [&](const Curve& one) { return one.id != id && one.name == name; }); };
  if (wanted.empty())
    for (int n = 1;; ++n)
      if (std::string name = StringUtils::Format(Text(66932), n); !taken(name))
        return name;
  std::string name = wanted;
  for (int n = 2; taken(name); ++n)
  {
    const std::string end = " " + std::to_string(n);
    // (never a letter in half)
    size_t room = std::min(wanted.size(), MAX_CURVE_NAME - end.size());
    while (room && room < wanted.size() && (static_cast<uint8_t>(wanted[room]) & 0xC0) == 0x80)
      --room;
    name = wanted.substr(0, room) + end;
  }
  return name;
}

//! \param which 0: a new one; else, in place of the one with that number. \return its number; 0: it cannot be
int SaveCurve(const std::shared_ptr<CSettings>& settings, int which, Curve curve, Result& why)
{
  auto curves = Curves();
  const auto old = std::ranges::find(curves, which, &Curve::id);
  why = Result::NOT_THAT;
  if (which && old == curves.end())
    return 0;
  if (!which && curves.size() >= MAX_CURVES)
  {
    why = Result::BUSY;
    return 0;
  }
  curve.id = which;
  for (int id = 1; !curve.id; ++id)
    if (std::ranges::find(curves, id, &Curve::id) == curves.end() && !Named(id))
      curve.id = id;
  curve.name = NameFor(curve.name, curve.id, curves);
  if (which)
    *old = curve;
  else
    curves.push_back(curve);
  if (!CurveValid(curve))
    return 0;
  const int id = curve.id, now = CurveNow(settings), batch = History().Batch();
  // (the film that plays goes from the one that was being drawn to the one that is kept: it draws the same)
  const bool drawn = TRIAL::State().can && now != id && !IsSaved(now) && Draft(now);
  if (!Keep(settings, curves, batch))
  {
    why = Result::BUSY;
    return 0;
  }
  if (drawn)
    TryCurve(id, batch);
  why = Result::DONE;
  CLog::Log(LOGINFO, "Hades in the browser: a curve was saved from a phone, with {} points", curve.points.size());
  return id;
}

//! It is not kept any longer, and what had it has the automatic one: all of it goes back together
Result DeleteCurve(const std::shared_ptr<CSettings>& settings, int id)
{
  auto curves = Curves();
  if (!std::erase_if(curves, [id](const Curve& one) { return one.id == id; }))
    return Result::NOTHING;
  const int batch = History().Batch();
  if (TRIAL::State().can && CurveNow(settings) == id)
  {
    const auto tried = TRIAL::State().values;
    if (std::ranges::find(tried, CURVE, &Set::setting) != tried.end())
      TryCurve(0, batch);
  }
  if (settings->GetInt(CURVE) == id && settings->SetInt(CURVE, 0))
    History().Did({batch, false, CURVE, std::to_string(id), "0"}, Clock());
  auto profiles = LIST::All();
  const std::string before = Serialize(profiles);
  for (Profile& profile : profiles)
    for (Set& set : profile.sets)
      if (set.setting == CURVE && set.value == id)
        set.value = 0;
  if (const std::string after = Serialize(profiles); after != before && ProfilesAgain(after) == Result::DONE)
    History().Did({batch, false, PROFILES_CHANGED, before, after}, Clock());
  return Keep(settings, curves, batch) ? Result::DONE : Result::NOTHING;
}

std::optional<int> NumberIn(std::string_view text, int most)
{
  const auto number = BY::NumberOf(text);
  return number && *number >= 0 && *number <= most && *number == std::floor(*number) ? std::optional(static_cast<int>(*number))
                                                                                    : std::nullopt;
}

/*!
 * \brief "draw" the curve of the text (CurveOf()) in the film, and "drag" the same, as one more place of the finger that is
 *        still down; "keep.0" keeps it as a new one, and "keep.3" in place of that one; "name.3" another name for it;
 *        "out.3" deletes it
 */
void DoCurve(const std::shared_ptr<CSettings>& settings, const Order& order, const CAnswer& answer)
{
  if (order.name == "draw" || order.name == "drag")
  {
    auto curve = CurveOf(order.text, 1);
    if (!curve)
      return answer(Result::NOT_THAT);
    if (!TRIAL::State().can)
      return answer(Result::NOTHING);
    // (a name that the TV can show, as that of a phone; "-": none)
    if ((curve->name = CleanName(curve->name, MAX_CURVE_NAME)).empty())
      curve->name = "-";
    const int id = KeepDraft(std::move(*curve), Named);
    if (!id)
      return answer(Result::BUSY);
    // (each time that the finger goes down can be undone by itself)
    if (order.name == "draw")
      History().Apart();
    const Result done = CurveNow(settings) == id ? Result::DONE : TryCurve(id, 0);
    if (done != Result::DONE)
      return answer(done);
    CVariant out(CVariant::VariantTypeObject);
    out["id"] = id;
    return answer(out);
  }
  const size_t dot = order.name.find('.');
  const auto which = dot == std::string::npos ? std::nullopt : NumberIn(std::string_view(order.name).substr(dot + 1), MAX_CURVE_ID);
  if (!which)
    return answer(Result::NOT_THAT);
  const std::string what = order.name.substr(0, dot);
  if (what == "keep")
  {
    // (with no name it takes one: any does to read the rest)
    std::string text = order.text;
    const bool named = !text.empty() && text.back() != '|';
    auto curve = CurveOf(named ? text : text + "-", 1);
    if (!curve)
      return answer(Result::NOT_THAT);
    curve->name = named ? CleanName(curve->name, MAX_CURVE_NAME) : "";
    Result why = Result::DONE;
    const int id = SaveCurve(settings, *which, std::move(*curve), why);
    if (!id)
      return answer(why);
    CVariant out(CVariant::VariantTypeObject);
    out["id"] = id;
    return answer(out);
  }
  if (what == "name")
  {
    auto curves = Curves();
    const auto it = std::ranges::find(curves, *which, &Curve::id);
    if (it == curves.end())
      return answer(Result::NOT_THAT);
    it->name = CleanName(order.text, MAX_CURVE_NAME);
    if (!CurveValid(*it))
      return answer(Result::NOT_THAT);
    it->name = NameFor(it->name, it->id, curves);
    return answer(Keep(settings, curves, 0) ? Result::DONE : Result::NOTHING);
  }
  answer(what == "out" ? DeleteCurve(settings, *which) : Result::NOT_THAT);
}

/*!
 * \brief The lines of the picture that plays: "0;" as it is, "4000;" also as in a film of that peak, "0;2;5" also with the
 *        profiles 2 and 5 of the list
 */
void Lines(const Order& order, const CAnswer& answer)
{
  const auto parts = Split(order.text, ';');
  const auto peak = NumberIn(parts.front(), 10000);
  if (!peak || (*peak && *peak < 100) || parts.size() > 1 + MOST_BESIDE)
    return answer(Result::NOT_THAT);
  std::vector<Profile> beside;
  const auto profiles = LIST::All();
  for (size_t i = 1; i < parts.size(); ++i)
  {
    if (parts[i].empty())
      continue;
    const auto one = NumberIn(parts[i], static_cast<int>(MAX_PROFILES));
    if (!one || static_cast<size_t>(*one) >= profiles.size())
      return answer(Result::NOT_THAT);
    beside.push_back(profiles[static_cast<size_t>(*one)]);
  }
  static const std::vector<float> film = []
  {
    std::vector<float> lights;
    for (int i = 0; i < LIGHTS; ++i)
      lights.push_back(static_cast<float>(dvbridge_pq_nits(static_cast<double>(i) / (LIGHTS - 1))));
    return lights;
  }();
  const auto* window = Window();
  const auto lines = window ? window->HandLines(film, static_cast<float>(*peak), beside) : std::nullopt;
  if (!lines)
    return answer(Result::NOTHING);
  const auto told = [](const std::vector<float>& line)
  {
    CVariant all(CVariant::VariantTypeArray);
    for (const float light : line)
      all.push_back(Light(static_cast<double>(light)));
    return all;
  };
  CVariant out(CVariant::VariantTypeObject), others(CVariant::VariantTypeArray);
  out["peak"] = Light(static_cast<double>(lines->of.peak));
  out["black"] = Light(static_cast<double>(lines->of.black));
  out["most"] = Light(static_cast<double>(lines->of.brightest));
  out["sdr"] = lines->of.sdr;
  if (lines->of.hlg)
    out["hlg"] = Light(static_cast<double>(lines->of.film_peak));
  out["scene"] = lines->of.scene;
  out["own"] = lines->of.own_curve;
  out["trims"] = lines->of.trims;
  // (the curve that is in "now": what a page draws while a finger moves goes from that one to the next)
  if (const dvbridge_shape& shape = lines->shape; shape.curve != DVBRIDGE_SHAPE_NO_CURVE)
  {
    Curve curve;
    curve.fixed = shape.curve == DVBRIDGE_SHAPE_FIXED;
    curve.peak = shape.made_for;
    for (int i = 0; i < shape.points; ++i)
      curve.points.push_back({shape.point[i][0], shape.point[i][1]});
    out["curve"] = Told(curve);
  }
  out["now"] = told(lines->now);
  out["auto"] = told(lines->automatic);
  if (!lines->other.empty())
    out["other"] = told(lines->other);
  for (const auto& line : lines->profiles)
    others.push_back(told(line));
  out["beside"] = std::move(others);
  answer(out);
}

//! The frame that goes to the display, as Kodi has it calibrated: its size, and the part of it that is seen, in thousandths
CVariant Frame()
{
  const auto info = CDisplaySettings::GetInstance().GetResolutionInfo(CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution());
  CVariant frame(CVariant::VariantTypeArray);
  const auto part = [](int at, int of) { return std::round(1e5 * at / std::max(of, 1)) / 100.0; };
  frame.push_back(std::round(static_cast<double>(info.iWidth) * (info.fPixelRatio > 0.0f ? static_cast<double>(info.fPixelRatio) : 1.0)));
  frame.push_back(info.iHeight);
  frame.push_back(part(info.Overscan.left, info.iWidth));
  frame.push_back(part(info.Overscan.top, info.iHeight));
  frame.push_back(part(info.Overscan.right, info.iWidth));
  frame.push_back(part(info.Overscan.bottom, info.iHeight));
  return frame;
}

CVariant Screen(const std::shared_ptr<CSettings>& settings)
{
  CVariant out(CVariant::VariantTypeObject), values(CVariant::VariantTypeArray), sold(CVariant::VariantTypeArray), at(CVariant::VariantTypeArray);
  for (const OfScreen& value : SCREEN_VALUES)
  {
    const auto setting = settings->GetSetting(value.setting);
    CVariant one(CVariant::VariantTypeObject);
    one["k"] = value.name;
    one["n"] = Text(value.label);
    one["h"] = Text(value.help);
    const std::string now = setting ? setting->ToString() : "";
    one["v"] = now == "true" ? 1.0 : BY::NumberOf(now).value_or(0.0);
    one["hi"] = value.most;
    values.push_back(std::move(one));
  }
  for (const int shape : SCREEN_SHAPE::SOLD_SHAPES)
    sold.push_back(shape);
  // (the frame's own; and the places, in the order of SCREEN_SHAPE::At)
  for (const uint32_t place : {66837, 66838, 66850})
    at.push_back(Text(place));
  out["values"] = std::move(values);
  out["sold"] = std::move(sold);
  out["whole"] = Text(66834);
  out["at"] = std::move(at);
  out["least"] = SCREEN_SHAPE::MIN_SHAPE;
  out["frame"] = Frame();
  return out;
}

void All(const std::shared_ptr<CSettings>& settings, const CAnswer& answer)
{
  CVariant out(CVariant::VariantTypeObject), words(CVariant::VariantTypeArray);
  const auto* window = Window();
  // (which of the two the film that plays goes out in; with none, the one of the menus)
  out["kind"] = window && window->OutputTakesSdrAdjustment() ? "sdr" : "hdr";
  if (window)
  {
    if (const auto display = window->DeclaredDisplay())
      out["display"] = display->GetModel();
    out["kept"] = !window->DisplayLutKey().empty();
  }
  for (size_t i = 0; i < FineValues().size(); ++i)
  {
    const FineValue& value = FineValues()[i];
    CVariant one(CVariant::VariantTypeObject);
    one["k"] = value.name;
    one["n"] = Text(static_cast<uint32_t>(FINE_WORDS[i].label));
    one["h"] = Text(static_cast<uint32_t>(FINE_WORDS[i].help));
    one["lo"] = Rounded(static_cast<double>(value.low), value.decimals);
    one["hi"] = Rounded(static_cast<double>(value.high), value.decimals);
    one["st"] = Rounded(static_cast<double>(value.step), value.decimals);
    one["c"] = static_cast<double>(value.centre);
    one["dec"] = value.decimals;
    words.push_back(std::move(one));
  }
  out["words"] = std::move(words);
  out["screen"] = Screen(settings);
  for (const bool sdr : {true, false})
  {
    CVariant one(CVariant::VariantTypeObject), values(CVariant::VariantTypeObject);
    bool bad = false;
    dvbridge_fine fine = Fine(sdr ? Kind::SDR : Kind::HDR, &bad);
    for (const FineValue& value : FineValues())
      values[value.name] = Rounded(static_cast<double>(value.of(fine)), value.decimals);
    one["v"] = std::move(values);
    one["bad"] = bad;
    if (const std::string path = settings->GetString(SettingOf(true, sdr)); !path.empty())
    {
      const std::string name = CalibrationName(path);
      one["greys"] = name.empty() ? path.substr(path.find_last_of('/') + 1) : name;
      one["else"] = name.empty();
    }
    out[sdr ? "sdr" : "hdr"] = std::move(one);
  }
  bool bad = false;
  if (const auto colours = DisplayColours(&bad))
  {
    CVariant xy(CVariant::VariantTypeArray);
    for (const float v : *colours)
      xy.push_back(Rounded(static_cast<double>(v), 4));
    out["colours"] = std::move(xy);
  }
  if (const std::string why = ColoursWhy(); !why.empty())
    out["why"] = why;
  // the curves, and who has each
  const int now = CurveNow(settings), all = settings->GetInt(CURVE);
  const auto profiles = LIST::All();
  CVariant curves(CVariant::VariantTypeArray);
  const auto saved = Curves(&bad);
  for (const Curve& curve : saved)
  {
    CVariant one = Told(curve), by(CVariant::VariantTypeArray);
    for (const Profile& profile : profiles)
      if (std::ranges::any_of(profile.sets, [&curve](const Set& set) { return set.setting == CURVE && set.value == curve.id; }))
        by.push_back(profile.name);
    one["by"] = std::move(by);
    one["all"] = all == curve.id;
    curves.push_back(std::move(one));
  }
  out["curves"] = std::move(curves);
  out["bad"] = bad;
  out["now"] = now;
  if (now && std::ranges::find(saved, now, &Curve::id) == saved.end())
    if (const auto draft = Draft(now))
      out["draft"] = Told(*draft);
  out["most"] = static_cast<int>(MAX_CURVES);
  out["points"] = DVBRIDGE_SHAPE_POINTS;
  answer(out);
}
} // namespace

void Hand(const Order& order, const CAnswer& answer)
{
  const auto settings = Kodi();
  if (!settings || !Window())
    return answer(Result::NOTHING);
  switch (order.op)
  {
    case Op::HAND:
      return All(settings, answer);
    case Op::HAND_PUT:
      return Put(settings, order, answer);
    case Op::HAND_CURVE:
      return DoCurve(settings, order, answer);
    case Op::HAND_LINES:
      return Lines(order, answer);
    default:
      return answer(Result::NOT_THAT);
  }
}

int HandIs()
{
  const auto settings = Kodi();
  if (!settings)
    return 0;
  std::string all = State(settings) + '\n' + settings->GetString(CURVES) + '\n' + std::to_string(CurveNow(settings)) + '\n' +
                    std::to_string(settings->GetInt(CURVE));
  if (const auto* window = Window())
    all += window->OutputTakesSdrAdjustment() ? "s" : "h";
  const CVariant frame = Frame();
  for (auto it = frame.begin_array(); it != frame.end_array(); ++it)
    all += it->asString() + ' ';
  return static_cast<int>(std::hash<std::string>{}(all) & 0x3FFFFFFF);
}

Result HandAgain(const std::string& text)
{
  const auto settings = Kodi();
  const auto* window = Window();
  const std::vector<std::string> was = StringUtils::Split(text, '\n');
  // (they are of the display that Kodi showed on then)
  if (!settings || !window || was.size() != OF_DISPLAY.size() + 1 || was[0] != window->DisplayLutKey())
    return Result::NOTHING;
  for (size_t i = 0; i < OF_DISPLAY.size(); ++i)
    PutIn(settings, OF_DISPLAY[i], was[i + 1]);
  Changed();
  return Result::DONE;
}

Result CurvesAgain(const std::string& text)
{
  const auto settings = Kodi();
  if (!settings || !CurvesOf(text))
    return Result::NOTHING;
  settings->SetString(CURVES, text);
  Changed();
  return Result::DONE;
}

Result KeepTriedCurve()
{
  const auto settings = Kodi();
  if (!settings || !TRIAL::State().can)
    return Result::DONE;
  const int now = CurveNow(settings);
  if (!now || IsSaved(now))
    return Result::DONE;
  auto draft = Draft(now);
  if (!draft)
    return Result::DONE;
  // (one that was drawn from another one has its name, and one that nobody named has none)
  Result why = Result::DONE;
  draft->name = draft->name == "-" ? "" : draft->name;
  return SaveCurve(settings, 0, std::move(*draft), why) ? Result::DONE : why;
}

} // namespace HADESWEB::PARTS

#else

namespace HADESWEB::PARTS
{
// (a Kodi that has no window system of its own, or was built without the bridge, maps no picture)
void Hand(const Order& order, const CAnswer& answer)
{
  answer(Result::NOTHING);
}
int HandIs()
{
  return 0;
}
Result HandAgain(const std::string& text)
{
  return Result::NOTHING;
}
Result CurvesAgain(const std::string& text)
{
  return Result::NOTHING;
}
Result KeepTriedCurve()
{
  return Result::DONE;
}
} // namespace HADESWEB::PARTS

#endif
