/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PictureByHandKodi.h"

#include "ServiceBroker.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"

extern "C"
{
#include "dvbridge_colorimetry.h"
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace KODI::WINDOWING::GBM::BY_HAND
{
namespace
{
//! A value of the film: its profile's where it gives one, else the setting's
int OfFilm(const std::shared_ptr<CSettings>& settings, const char* id, unsigned int video, bool* profiled)
{
  if (const std::optional<int> value = KODI::SETTINGS::PROFILES::Override(id, video))
  {
    if (profiled)
      *profiled = true;
    return *value;
  }
  return settings && settings->GetSetting(id) ? settings->GetInt(id) : 0;
}

std::string Text(const std::shared_ptr<CSettings>& settings, const char* id)
{
  return settings && settings->GetSetting(id) ? settings->GetString(id) : std::string();
}

std::array<double, 8> Primaries(const float* xy)
{
  std::array<double, 8> out{};
  std::copy(xy, xy + 8, out.begin());
  return out;
}

std::mutex g_draftsLock;
CDrafts g_drafts;

//! (the gamuts of DisplayLut.h and those of the mapping)
dvbridge_hdr10_gamut GamutOf(DISPLAY_LUT::Gamut gamut)
{
  return gamut == DISPLAY_LUT::GAMUT_BT2020   ? DVBRIDGE_HDR10_GAMUT_BT2020
         : gamut == DISPLAY_LUT::GAMUT_P3_D65 ? DVBRIDGE_HDR10_GAMUT_P3_D65
                                              : DVBRIDGE_HDR10_GAMUT_BT709;
}
} // namespace

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

dvbridge_fine Fine(DISPLAY_LUT::Kind kind, bool* bad)
{
  const auto fine = FineOf(Text(Settings(), kind == DISPLAY_LUT::Kind::SDR
                                                ? CSettings::SETTING_VIDEOSCREEN_HADESFINESDR
                                                : CSettings::SETTING_VIDEOSCREEN_HADESFINEHDR));
  if (bad)
    *bad = !fine;
  dvbridge_fine centre;
  dvbridge_fine_centre(&centre);
  return fine.value_or(centre);
}

int BrighterIn3D(unsigned int video)
{
  if (!KODI::SETTINGS::PROFILES::ShownIn3D(video))
    return 0;
  return std::clamp(OfFilm(Settings(), CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER, video, nullptr), 0, 100);
}

std::string Greys(DISPLAY_LUT::Kind kind)
{
  return Text(Settings(), kind == DISPLAY_LUT::Kind::SDR ? CSettings::SETTING_VIDEOSCREEN_HADESGREYSDR
                                                         : CSettings::SETTING_VIDEOSCREEN_HADESGREYHDR);
}

std::optional<Colours> DisplayColours(bool* bad)
{
  const std::string text = Text(Settings(), CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS);
  const auto colours = ColoursOf(text);
  if (bad)
    *bad = !text.empty() && !colours;
  return colours;
}

dvbridge_colour Colour(unsigned int video, bool* profiled)
{
  static constexpr std::array<const char*, DVBRIDGE_COLOURS> saturations{
      CSettings::SETTING_VIDEOSCREEN_HADESSATRED,   CSettings::SETTING_VIDEOSCREEN_HADESSATYELLOW,
      CSettings::SETTING_VIDEOSCREEN_HADESSATGREEN, CSettings::SETTING_VIDEOSCREEN_HADESSATCYAN,
      CSettings::SETTING_VIDEOSCREEN_HADESSATBLUE,  CSettings::SETTING_VIDEOSCREEN_HADESSATMAGENTA};
  static constexpr std::array<const char*, DVBRIDGE_COLOURS> hues{
      CSettings::SETTING_VIDEOSCREEN_HADESHUERED,   CSettings::SETTING_VIDEOSCREEN_HADESHUEYELLOW,
      CSettings::SETTING_VIDEOSCREEN_HADESHUEGREEN, CSettings::SETTING_VIDEOSCREEN_HADESHUECYAN,
      CSettings::SETTING_VIDEOSCREEN_HADESHUEBLUE,  CSettings::SETTING_VIDEOSCREEN_HADESHUEMAGENTA};
  const auto settings = Settings();
  const auto of = [&](const char* id) { return static_cast<float>(OfFilm(settings, id, video, profiled)); };
  dvbridge_colour colour{};
  colour.saturation = of(CSettings::SETTING_VIDEOSCREEN_HADESSATURATION);
  colour.hue = of(CSettings::SETTING_VIDEOSCREEN_HADESHUE);
  for (int i = 0; i < DVBRIDGE_COLOURS; ++i)
  {
    colour.saturation_of[i] = of(saturations[i]);
    colour.hue_of[i] = of(hues[i]);
  }
  dvbridge_colour_hold(&colour);
  return colour;
}

std::vector<Curve> Curves(bool* bad)
{
  auto curves = CurvesOf(Text(Settings(), CSettings::SETTING_VIDEOSCREEN_HADESCURVES));
  if (bad)
    *bad = !curves;
  return curves ? std::move(*curves) : std::vector<Curve>();
}

int KeepDraft(Curve curve, const std::function<bool(int)>& named)
{
  const auto saved = Curves();
  const std::lock_guard lock(g_draftsLock);
  return g_drafts.Keep(std::move(curve), saved, named);
}

std::optional<Curve> Draft(int id)
{
  const std::lock_guard lock(g_draftsLock);
  const Curve* one = g_drafts.Find(id);
  return one ? std::optional<Curve>(*one) : std::nullopt;
}

std::string ColoursWhy()
{
  bool bad = false;
  const auto colours = DisplayColours(&bad);
  if (!colours)
    return bad ? "not the x and y of red, green, blue and white" : "";
  return ColoursWhy(*colours);
}

std::string ColoursWhy(const Colours& colours)
{
  // (a mapping of the bridge says it: the same check that it makes when it is given them)
  dvbridge_hdr10_mapping any{};
  const char* said = nullptr;
  if (dvbridge_hdr10_mapping_set_own(&any, colours.data(), &said))
    return "";
  return said ? said : "not a gamut";
}

dvbridge_shape Shape(unsigned int video, bool* profiled, bool* missing)
{
  const auto settings = Settings();
  const auto of = [&](const char* id) { return OfFilm(settings, id, video, profiled); };
  const int chosen = of(CSettings::SETTING_VIDEOSCREEN_HADESCURVE);
  std::vector<Curve> curves;
  if (chosen)
    curves = Curves();
  auto curve = std::find_if(curves.begin(), curves.end(), [chosen](const Curve& c) { return c.id == chosen; });
  // (one that is being drawn, and is tried in this video)
  if (chosen && curve == curves.end())
    if (auto draft = Draft(chosen))
      curve = curves.insert(curves.end(), std::move(*draft));
  if (missing)
    *missing = chosen && curve == curves.end();
  return ShapeOf(of(CSettings::SETTING_VIDEOSCREEN_HADESMAPSTART), of(CSettings::SETTING_VIDEOSCREEN_HADESMAPSHOULDER),
                 of(CSettings::SETTING_VIDEOSCREEN_HADESMAPMIDTONES),
                 of(CSettings::SETTING_VIDEOSCREEN_HADESMAPSHADOWS), of(CSettings::SETTING_VIDEOSCREEN_HADESMAPCOLOUR),
                 curve == curves.end() ? nullptr : &*curve);
}

Speeds SceneSpeeds(unsigned int video)
{
  const auto settings = Settings();
  const auto of = [&](const char* id)
  { return static_cast<float>(std::clamp(OfFilm(settings, id, video, nullptr), 0, 100)) / 10.0f; };
  return {of(CSettings::SETTING_VIDEOSCREEN_HADESSCENERISE), of(CSettings::SETTING_VIDEOSCREEN_HADESSCENEFALL)};
}

bool RaisedBlack(unsigned int video)
{
  return OfFilm(Settings(), CSettings::SETTING_VIDEOSCREEN_HADESRAISEDBLACK, video, nullptr) == 1;
}

bool LeaveBurnt(unsigned int video)
{
  const char* id = CSettings::SETTING_VIDEOSCREEN_HADESBURNTSUBS;
  if (const std::optional<int> value = KODI::SETTINGS::PROFILES::Override(id, video))
    return *value != 0;
  const auto settings = Settings();
  return !settings || !settings->GetSetting(id) || settings->GetBool(id);
}

float FilmPeak(unsigned int video)
{
  const int peak = OfFilm(Settings(), CSettings::SETTING_VIDEOSCREEN_HADESFILMPEAK, video, nullptr);
  return peak > 0 ? static_cast<float>(std::clamp(peak, 100, 10000)) : 0.0f;
}

void Into(dvbridge_hdr10_mapping& mapping, unsigned int video, bool* profiled, std::string* why)
{
  if (!mapping.enabled)
    return;
  bool bad = false;
  if (const auto colours = DisplayColours(&bad))
  {
    const char* said = nullptr;
    if (!dvbridge_hdr10_mapping_set_own(&mapping, colours->data(), &said) && why)
      *why = said ? said : "";
  }
  else if (bad && why)
    *why = "not the x and y of red, green, blue and white";
  dvbridge_hdr10_mapping shaped = mapping;
  shaped.shape = Shape(video, profiled);
  // (never a mapping that cannot be used for it: the one without)
  if (dvbridge_hdr10_mapping_valid(&shaped))
    mapping = shaped;
}

dvbridge_hdr10_mapping SdrTarget(const std::shared_ptr<CSettings>& settings, const float* source)
{
  // (Hades: for the display that videoscreen.hadesdvsdrtarget says it is shown on: Reference, the
  // output as it was, unless the user chose another)
  const int target = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSDRTARGET)
                         ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVSDRTARGET)
                         : DVBRIDGE_SDR_TARGET_REFERENCE;
  // (Hades: or a display of the white and the gamma set for a custom one; the reference's values give
  // the reference's mapping, bit for bit)
  if (target != DVBRIDGE_SDR_TARGET_CUSTOM)
    return dvbridge_sdr_mapping_for(target, source);
  return dvbridge_sdr_mapping_custom(
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSDRWHITE)
          ? static_cast<float>(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVSDRWHITE))
          : DVBRIDGE_SDR_WHITE,
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSDRGAMMA)
          ? static_cast<float>(settings->GetNumber(CSettings::SETTING_VIDEOSCREEN_HADESDVSDRGAMMA))
          : 2.4f,
      source);
}

std::string GamutText(const dvbridge_hdr10_mapping& mapping)
{
  const float* own = mapping.sdr_own                                 ? mapping.sdr_xy
                     : mapping.gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM ? mapping.target_xy
                                                                     : nullptr;
  static constexpr std::array<const char*, 3> names{"BT.2020", "DCI-P3 (D65)", "BT.709"};
  const std::string name = mapping.gamut < names.size() ? names[mapping.gamut] : "";
  if (!own)
    return name;
  return StringUtils::Format("{}the display's own colours ({:.4f},{:.4f} {:.4f},{:.4f} {:.4f},{:.4f})",
                             name.empty() ? "" : name + " within ", own[0], own[1], own[2], own[3], own[4], own[5]);
}

std::string Told(const dvbridge_hdr10_mapping& mapping)
{
  std::string told;
  const dvbridge_shape& shape = mapping.shape;
  if (mapping.enabled && !dvbridge_shape_neutral(&shape))
  {
    const auto hundredths = [](float value) { return static_cast<int>(std::lround(value * 100.0f)); };
    told = StringUtils::Format("its curve with the shape that the user gave it: start {:+d}, shoulder {:+d}, midtones "
                               "{:+d}, shadows {:+d}, colour of the highlights {:+d}, of 100",
                               hundredths(shape.start), hundredths(shape.shoulder), hundredths(shape.midtones),
                               hundredths(shape.shadows), hundredths(shape.colour));
    if (shape.curve != DVBRIDGE_SHAPE_NO_CURVE)
      told += StringUtils::Format(", and a curve drawn by hand of {} points {}", shape.points,
                                  shape.curve == DVBRIDGE_SHAPE_FIXED
                                      ? StringUtils::Format("instead of the automatic one (drawn for {:.0f} cd/m2)",
                                                            shape.made_for)
                                      : std::string("over the automatic one"));
  }
  if (mapping.enabled && DisplayColours() &&
      (mapping.sdr_own || mapping.gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM))
    told += (told.empty() ? "" : "; ") + std::string("mapped to ") + GamutText(mapping);
  return told;
}

Signal SignalOf(const dvbridge_hdr10_mapping& mapping)
{
  Signal signal;
  float xy[8] = {};
  signal.peak = static_cast<double>(mapping.peak);
  signal.pq = mapping.target != DVBRIDGE_HDR10_TARGET_SDR;
  if (signal.pq)
  {
    dvbridge_hdr10_gamut_xy(DVBRIDGE_HDR10_GAMUT_BT2020, xy);
    signal.container = Primaries(xy);
    if (!dvbridge_hdr10_gamut_xy(mapping.gamut, xy))
      dvbridge_hdr10_custom_xy(&mapping, xy);
    signal.gamut = Primaries(xy);
    return signal;
  }
  signal.gamma = mapping.gamma != 0.0f ? static_cast<double>(mapping.gamma) : mapping.gamma22 ? 2.2 : 2.4;
  dvbridge_hdr10_gamut_xy(mapping.gamut, xy);
  signal.container = Primaries(xy);
  signal.gamut = mapping.sdr_own ? Primaries(mapping.sdr_xy) : signal.container;
  return signal;
}

Signal SignalOfSdr(DISPLAY_LUT::Gamut container)
{
  dvbridge_hdr10_mapping display = SdrTarget(Settings(), nullptr);
  display.gamut = GamutOf(container);
  if (const auto colours = DisplayColours())
  {
    const char* why = nullptr;
    dvbridge_hdr10_mapping_set_own(&display, colours->data(), &why);
  }
  return SignalOf(display);
}

bool CSteps::Are(const dvbridge_fine& fine, const dvbridge_colour& colour, const Signal& signal) const
{
  // (both are floats alone, one after the other)
  return m_made && signal == m_signal && !std::memcmp(&fine, &m_fine, sizeof(fine)) &&
         !std::memcmp(&colour, &m_colour, sizeof(colour));
}

void CSteps::Make(const dvbridge_fine& fine, const dvbridge_colour& colour, const Signal& signal)
{
  m_made = true;
  m_fine = fine;
  m_colour = colour;
  m_signal = signal;
  dvbridge_fine_signal corrected{};
  corrected.pq = signal.pq;
  corrected.peak = signal.peak;
  corrected.gamma = signal.gamma;
  std::copy(signal.container.begin(), signal.container.end(), corrected.primaries);
  m_fineStep.reset(dvbridge_fine_lut(&fine, &corrected));
  dvbridge_colour_signal coloured{};
  coloured.pq = signal.pq;
  coloured.gamma = signal.gamma;
  coloured.white = signal.peak;
  std::copy(signal.container.begin(), signal.container.end(), coloured.container);
  std::copy(signal.gamut.begin(), signal.gamut.end(), coloured.gamut);
  m_colourStep.reset(dvbridge_colour_lut(&colour, &coloured));
}

} // namespace KODI::WINDOWING::GBM::BY_HAND
