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
#include "CalibrationFiles.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "jobs/JobManager.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Timer.h"
#include "utils/DisplayInfo.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/gbm/DisplayLut.h"
#include "windowing/gbm/DisplayLutMatrix.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C"
{
#include "dvbridge_lut.h"
}

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace HADESWEB::PARTS
{
namespace
{
using namespace std::chrono_literals;
using namespace KODI::WINDOWING::GBM::DISPLAY_LUT;
using KODI::WINDOWING::GBM::CWinSystemGbmGLESContext;
namespace fs = std::filesystem;

//! (of the display, not of who watches it: the same for every profile)
constexpr const char* FOLDER = "special://masterprofile/hades-calibration/";
constexpr size_t MOST_FILES = 24;
constexpr int64_t MOST_LOOKED_AT = MOST_LUT; //!< a larger one, that somebody copied there, is read when it is used
constexpr int GREYS = 16; //!< steps of the greys that the page draws of each file
constexpr auto HALF_LASTS = 8s; //!< the page says so again every three seconds

//! What was found in a file of the folder
struct Found
{
  int64_t size{0};
  int64_t time{0};
  bool looked{false}; //!< at what is in it
  std::string bad; //!< why it cannot be used, in English; empty: it can
  std::string format;
  int points{0};
  int curve{0}; //!< points of its 1D LUT
  bool curveOnly{false};
  int signal{SIGNAL_UNKNOWN};
  int gamut{GAMUT_UNKNOWN};
  std::string title;
  std::vector<int> greys; //!< GREYS + 1 greys, from black to white: red, green and blue of each, in ten thousandths
};

std::mutex g_files; //!< one at a time writes in the folder, or looks through it
std::map<std::string, Found> g_found; //!< by its name; under g_files
int g_foundRange{0}; //!< the range that they were read with; under g_files
std::atomic<int> g_changes{0};
std::unique_ptr<CTimer> g_halfEnds;

std::string Folder()
{
  return CSpecialProtocol::TranslatePath(FOLDER);
}

std::shared_ptr<CSettings> Kodi()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

CWinSystemGbmGLESContext* Screen()
{
  return dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
}

constexpr const char* SettingOf(Kind kind)
{
  return kind == Kind::SDR ? CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR : CSettings::SETTING_VIDEOSCREEN_HADESLUT3DHDR;
}

constexpr const char* GreysOf(Kind kind)
{
  return kind == Kind::SDR ? CSettings::SETTING_VIDEOSCREEN_HADESGREYSDR : CSettings::SETTING_VIDEOSCREEN_HADESGREYHDR;
}

//! The file of the folder that the path of a setting is; empty: it is none of them
std::string OfFolder(const std::string& path)
{
  for (const std::string& folder : {std::string(FOLDER), Folder()})
    if (path.starts_with(folder) && IsFileName(std::string_view(path).substr(folder.size())))
      return path.substr(folder.size());
  return "";
}

using Lut = std::unique_ptr<dvbridge_lut, void (*)(dvbridge_lut*)>;

static_assert(MATRIX_RANGE == DVBRIDGE_LUT_FULL_RANGE);

//! \param range as videoscreen.hadeslut3drange says it
Lut Parse(const void* bytes, size_t size, const std::string& name, int range, std::string& why)
{
  char said[256] = {};
  dvbridge_lut* lut = dvbridge_lut_parse(bytes, size, name.c_str(),
                                         range == 1 ? dvbridge_lut_range{16.0f, 235.0f} : dvbridge_lut_range{0.0f, 255.0f},
                                         said, sizeof(said));
  why = said;
  return {lut, [](dvbridge_lut* one) { dvbridge_lut_free(&one); }};
}

//! What the page is told of what is in it
void Look(const dvbridge_lut& lut, Found& found)
{
  found.looked = true;
  found.format = dvbridge_lut_format_name(lut.format);
  found.points = lut.curve_only ? 0 : lut.size;
  found.curve = lut.curve_size;
  found.curveOnly = lut.curve_only;
  found.signal = lut.signal;
  found.gamut = lut.gamut;
  found.title.assign(lut.title, strnlen(lut.title, sizeof(lut.title)));
  if (!IsLine(found.title))
    found.title.clear();
  found.greys.clear();
  for (int i = 0; i <= GREYS; ++i)
  {
    const float grey = static_cast<float>(i) / GREYS;
    const float in[3] = {grey, grey, grey};
    float out[3];
    dvbridge_lut_at(&lut, in, out);
    for (const float one : out)
      found.greys.push_back(static_cast<int>(std::lrint(one * 10000.0f)));
  }
  char why[256] = {};
  if (!dvbridge_lut_shows(&lut, why, sizeof(why)))
    found.bad = why;
}

std::optional<Found> About(const fs::path& path)
{
  struct stat about{};
  if (stat(path.c_str(), &about) != 0 || !S_ISREG(about.st_mode))
    return std::nullopt;
  Found found;
  found.size = about.st_size;
  found.time = about.st_mtim.tv_sec * int64_t{1000000000} + about.st_mtim.tv_nsec;
  return found;
}

//! Those of the folder, by their names; what each one is, is looked at once. Not on the application thread: a large one
//! takes a tenth of a second
void LookThrough(int range)
{
  // (what a file does is another thing with the other range)
  if (std::exchange(g_foundRange, range) != range)
    g_found.clear();
  std::map<std::string, Found> now;
  std::error_code error;
  for (fs::directory_iterator one(Folder(), error), end; !error && one != end && now.size() < MOST_SHOWN; one.increment(error))
  {
    const std::string name = one->path().filename().string();
    if (!IsFileName(name))
      continue;
    auto found = About(one->path());
    if (!found)
      continue;
    if (const auto before = g_found.find(name);
        before != g_found.end() && before->second.size == found->size && before->second.time == found->time)
      found = before->second;
    else if (found->size <= MOST_LOOKED_AT)
    {
      std::ifstream file(one->path(), std::ios::binary);
      const std::string bytes(std::istreambuf_iterator<char>(file), {});
      std::string why;
      const Lut lut = Parse(bytes.data(), bytes.size(), name, range, why);
      if (lut)
        Look(*lut, *found);
      else
      {
        found->looked = true;
        found->bad = why;
      }
    }
    now.emplace(name, std::move(*found));
  }
  g_found = std::move(now);
}

const char* SignalId(int signal)
{
  return signal == SIGNAL_SDR ? "sdr" : signal == SIGNAL_PQ ? "pq" : signal == SIGNAL_HLG ? "hlg" : "";
}

const char* GamutId(int gamut)
{
  return gamut == GAMUT_BT709 ? "BT.709" : gamut == GAMUT_P3_D65 ? "DCI-P3" : gamut == GAMUT_BT2020 ? "BT.2020" : "";
}

//! Whether it may be one for that kind of film, by what it says of itself (Fits() says it again when it is drawn)
bool MayBeFor(Kind kind, const Found& found)
{
  if (!found.bad.empty())
    return false;
  return kind == Kind::SDR ? found.signal != SIGNAL_PQ && found.signal != SIGNAL_HLG
                           : found.signal == SIGNAL_UNKNOWN || found.signal == SIGNAL_PQ;
}

CVariant Told(const std::string& name, const Found& found)
{
  CVariant one(CVariant::VariantTypeObject);
  one["f"] = name;
  one["size"] = found.size;
  if (!found.looked)
    return one;
  if (!found.bad.empty())
  {
    one["bad"] = found.bad;
    return one;
  }
  one["kind"] = found.format;
  one["points"] = found.points;
  if (found.curve)
    one["curve"] = found.curve;
  if (const char* signal = SignalId(found.signal); *signal)
    one["signal"] = signal;
  if (const char* gamut = GamutId(found.gamut); *gamut)
    one["gamut"] = gamut;
  if (!found.title.empty())
    one["title"] = found.title;
  CVariant greys(CVariant::VariantTypeArray);
  for (const int grey : found.greys)
    greys.push_back(grey);
  one["greys"] = std::move(greys);
  return one;
}

//! What became of it in the film that plays: a code of the page; none: nothing plays, or nobody has decided yet
const char* ReasonId(Reason why)
{
  switch (why)
  {
    case Reason::APPLIED:
      return "applied";
    case Reason::OFF:
      return "off";
    case Reason::TV_LED:
      return "tvled";
    case Reason::DISPLAY_MAPS:
      return "maps";
    case Reason::PRIME_DECODER:
      return "prime";
    case Reason::OTHER_KIND:
      return "other";
    case Reason::UNREADABLE:
      return "unreadable";
    case Reason::GPU_FAILED:
      return "gpu";
    case Reason::LOADING:
      return "loading";
    case Reason::IN_HDR:
      return "inhdr";
    case Reason::NONE:
      break;
  }
  return "";
}

CVariant Now()
{
  CVariant now(CVariant::VariantTypeObject);
  auto* output = Screen();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!output || !player || !player->IsPlayingVideo())
    return now;
  const auto told = output->LutNow();
  const char* why = told.made ? ReasonId(told.why) : "";
  if (!*why)
    return now;
  now["k"] = KindName(told.kind);
  now["s"] = why;
  if (!told.path.empty())
    now["f"] = FileName(told.path);
  if (!told.detail.empty())
    now["d"] = told.detail;
  return now;
}

//! (3.0) What became of each part of the picture by hand (PictureByHand.h): only of those that are set; {"fine": {"s":
//! "applied"}, "colours": {"s": "bad", "d": why}}
CVariant ByHand()
{
  using namespace KODI::WINDOWING::GBM;
  CVariant all(CVariant::VariantTypeObject);
  const auto* output = Screen();
  if (!output)
    return all;
  const auto told = output->HandNow();
  for (int part = 0; part < BY_HAND::PARTS; ++part)
  {
    if (told[part].state == BY_HAND::State::CENTRE)
      continue;
    CVariant one(CVariant::VariantTypeObject);
    one["s"] = BY_HAND::StateId(told[part].state);
    if (!told[part].detail.empty())
      one["d"] = told[part].detail;
    all[BY_HAND::PartId(static_cast<BY_HAND::Part>(part))] = std::move(one);
  }
  return all;
}

//! The one in use of each kind, as the settings have them: those of the display that Kodi shows on
CVariant InUse(const std::shared_ptr<CSettings>& settings)
{
  CVariant all(CVariant::VariantTypeObject);
  for (const Kind kind : {Kind::SDR, Kind::HDR})
  {
    const std::string path = settings->GetString(SettingOf(kind));
    CVariant one(CVariant::VariantTypeObject);
    if (!path.empty())
    {
      one["f"] = FileName(path);
      // (chosen at the TV, from another folder: its name is all that the page knows of it)
      if (OfFolder(path).empty())
        one["else"] = true;
    }
    all[KindName(kind)] = std::move(one);
  }
  return all;
}

//! Which display it is of, and the three settings: what History() keeps
std::string State(const std::shared_ptr<CSettings>& settings)
{
  const auto* output = Screen();
  return StringUtils::Format("{}\n{}\n{}\n{}", output ? output->DisplayLutKey() : "",
                             settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D) ? 1 : 0,
                             settings->GetString(SettingOf(Kind::SDR)), settings->GetString(SettingOf(Kind::HDR)));
}

void Changed(const std::shared_ptr<CSettings>& settings)
{
  ++g_changes;
  settings->Save();
  // (a picture that is still is drawn again)
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void Use(const Order& order, const CAnswer& answer)
{
  const auto settings = Kodi();
  if (order.name != "sdr" && order.name != "hdr")
    return answer(Result::NOT_THAT);
  const Kind kind = order.name == "sdr" ? Kind::SDR : Kind::HDR;
  std::string path;
  if (!order.text.empty())
  {
    if (!IsFileName(order.text) || !About(Folder() + order.text))
      return answer(Result::NOT_THAT);
    // (a list that is being looked through now does not stop the picture: what does not fit is not drawn either)
    if (std::unique_lock lock(g_files, std::try_to_lock); lock.owns_lock())
      if (const auto found = g_found.find(order.text); found != g_found.end() && !MayBeFor(kind, found->second))
        return answer(Result::NOT_THAT);
    path = FOLDER + order.text;
  }
  const std::string before = State(settings);
  settings->SetString(SettingOf(kind), path);
  if (!path.empty())
    settings->SetBool(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D, true);
  History().Did({0, false, CALIBRATION_CHANGED, before, State(settings)}, Clock());
  Changed(settings);
  CLog::Log(LOGINFO, "Hades in the browser: the calibration for {}, from a phone: {}", kind == Kind::SDR ? "SDR" : "HDR",
            path.empty() ? "none" : order.text);
  answer(Result::DONE);
}

//! Whole or not at all. \return why not, a code of the page; empty: it is there
std::string Write(const std::string& path, const void* bytes, size_t size)
{
  mkdir(Folder().c_str(), 0755);
  const std::string next = Folder() + ".new";
  const int fd = open(next.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
  if (fd < 0)
    return "write";
  int wrong = 0;
  for (size_t at = 0; at < size && !wrong;)
  {
    const ssize_t n = write(fd, static_cast<const char*>(bytes) + at, size - at);
    if (n < 0 && errno != EINTR)
      wrong = errno;
    else if (n > 0)
      at += static_cast<size_t>(n);
  }
  if (!wrong && fsync(fd) != 0)
    wrong = errno;
  close(fd);
  if (!wrong && rename(next.c_str(), path.c_str()) != 0)
    wrong = errno;
  if (!wrong)
    return "";
  unlink(next.c_str());
  CLog::Log(LOGWARNING, "Hades in the browser: {} could not be saved: {}", path, std::strerror(wrong));
  return wrong == ENOSPC || wrong == EDQUOT ? "full" : "write";
}

//! ... in a job: a file is looked at whole before it is kept
void Add(const Order& order, const CAnswer& answer)
{
  std::optional<Transfer> curve;
  if (order.name == "matrix-2.4")
    curve = Transfer::GAMMA_24;
  else if (order.name == "matrix-2.2")
    curve = Transfer::GAMMA_22;
  else if (order.name == "matrix-pq")
    curve = Transfer::PQ;
  else if (order.name != "file")
    return answer(Result::NOT_THAT);
  if (order.File().empty())
    return answer(Result::NOTHING);
  const int range = Kodi()->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DRANGE);
  CServiceBroker::GetJobManager()->Submit(
      [answer, file = order.file, range, curve, name = order.text]
      {
        const auto no = [&answer](const char* why, const std::string& detail = "")
        {
          CVariant out(CVariant::VariantTypeObject);
          out["ok"] = false;
          out["why"] = why;
          if (!detail.empty())
            out["d"] = detail;
          answer(out);
        };
        std::string_view bytes(reinterpret_cast<const char*>(file->data()), file->size());
        std::string why, made;
        if (curve)
        {
          const auto matrix = ParseMatrix(bytes, why);
          if (!matrix)
            return no("matrix", why);
          bytes = made = CubeOf(*matrix, *curve, CleanFileName(name, ""));
        }
        const Lut lut = Parse(bytes.data(), bytes.size(), curve ? "matrix.cube" : name, range, why);
        if (!lut)
          return no("read", why);
        Found found;
        Look(*lut, found);
        if (!found.bad.empty())
          return no("black", found.bad);

        const std::lock_guard lock(g_files);
        LookThrough(range);
        // (the same file again is the one that is there)
        std::string to;
        for (const auto& [there, about] : g_found)
          if (about.size == static_cast<int64_t>(bytes.size()))
          {
            std::ifstream other(Folder() + there, std::ios::binary);
            if (const std::string all(std::istreambuf_iterator<char>(other), {}); all == bytes)
              to = there;
          }
        if (to.empty())
        {
          if (g_found.size() >= MOST_FILES)
            return no("many");
          to = FreeName(CleanFileName(name, EndOf(lut->format)), [](const std::string& one) { return About(Folder() + one).has_value(); });
          if (const std::string wrong = Write(Folder() + to, bytes.data(), bytes.size()); !wrong.empty())
            return no(wrong.c_str());
          if (const auto about = About(Folder() + to))
          {
            found.size = about->size;
            found.time = about->time;
            g_found[to] = found;
          }
          CLog::Log(LOGINFO, "Hades in the browser: a calibration came from a phone: {} ({}, {} bytes)", to, found.format, bytes.size());
        }
        ++g_changes;
        CVariant out(CVariant::VariantTypeObject);
        out["ok"] = true;
        out["file"] = Told(to, g_found[to]);
        answer(out);
      },
      CJob::PRIORITY_NORMAL);
}

void Out(const Order& order, const CAnswer& answer)
{
  if (!IsFileName(order.text) || !About(Folder() + order.text))
    return answer(Result::NOT_THAT);
  if (unlink((Folder() + order.text).c_str()) != 0)
  {
    CLog::Log(LOGWARNING, "Hades in the browser: the calibration {} could not be deleted: {}", order.text, std::strerror(errno));
    return answer(Result::NOTHING);
  }
  // (nothing is left pointing at a file that is not there, nor for another display)
  const auto settings = Kodi();
  for (const Kind kind : {Kind::SDR, Kind::HDR})
  {
    if (OfFolder(settings->GetString(SettingOf(kind))) == order.text)
      settings->SetString(SettingOf(kind), "");
    if (OfFolder(settings->GetString(GreysOf(kind))) == order.text)
      settings->SetString(GreysOf(kind), "");
  }
  for (const std::string& folder : {std::string(FOLDER), Folder()})
    Screen()->ForgetDisplayLut(folder + order.text);
  Changed(settings);
  CLog::Log(LOGINFO, "Hades in the browser: the calibration {} was deleted from a phone", order.text);
  answer(Result::DONE);
}

void Half(bool on)
{
  auto* output = Screen();
  if (!output)
    return;
  const auto drawn = []
  {
    // (a picture that is still is drawn again)
    if (auto* gui = CServiceBroker::GetGUI())
      gui->GetWindowManager().MarkDirty();
  };
  if (output->LutHalf() != on)
    drawn();
  output->ShowLutHalf(on ? std::chrono::milliseconds(HALF_LASTS) : 0ms);
  if (!on)
  {
    if (g_halfEnds)
      g_halfEnds->Stop(true);
    return;
  }
  // (with a page that went away without saying so)
  if (!g_halfEnds)
    g_halfEnds = std::make_unique<CTimer>([drawn] { OnApplication(drawn); });
  if (!g_halfEnds->Restart())
    g_halfEnds->Start(HALF_LASTS + 100ms);
}

void All(const CAnswer& answer)
{
  const auto settings = Kodi();
  CVariant out = InUse(settings);
  out["on"] = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D);
  out["now"] = Now();
  out["hand"] = ByHand();
  std::vector<std::string> used;
  if (auto* output = Screen())
  {
    for (const std::string& path : output->DisplayLutPaths())
      used.push_back(OfFolder(path));
    for (const Kind kind : {Kind::SDR, Kind::HDR})
      used.push_back(OfFolder(settings->GetString(GreysOf(kind))));
    if (const auto display = output->DeclaredDisplay())
      out["display"] = display->GetModel();
    out["kept"] = !output->DisplayLutKey().empty();
    out["half"] = output->LutHalf();
  }
  CVariant more(CVariant::VariantTypeArray);
  for (const auto* id : {&CSettings::SETTING_VIDEOSCREEN_HADESLUT3DRANGE, &CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDRGAMUT})
    more.push_back(SettingTold(*id));
  out["more"] = std::move(more);
  out["most"] = static_cast<int>(MOST_FILES);
  CServiceBroker::GetJobManager()->Submit(
      [answer, out, used, range = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DRANGE)]() mutable
      {
        const std::lock_guard lock(g_files);
        LookThrough(range);
        CVariant files(CVariant::VariantTypeArray);
        for (const auto& [name, found] : g_found)
        {
          CVariant one = Told(name, found);
          // (by any of the displays)
          if (std::ranges::find(used, name) != used.end())
            one["used"] = true;
          files.push_back(std::move(one));
        }
        out["files"] = std::move(files);
        answer(out);
      },
      CJob::PRIORITY_NORMAL);
}
} // namespace

void Calibration(const Order& order, const CAnswer& answer)
{
  const auto settings = Kodi();
  if (!settings || !Screen() || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D))
    return answer(Result::NOTHING);
  switch (order.op)
  {
    case Op::CALIBRATION:
      return All(answer);
    case Op::CALIBRATION_ADD:
      return Add(order, answer);
    case Op::CALIBRATION_USE:
      return Use(order, answer);
    case Op::CALIBRATION_OUT:
      return Out(order, answer);
    case Op::CALIBRATION_HALF:
      Half(order.number == 1);
      return answer(Result::DONE);
    default:
      return answer(Result::NOT_THAT);
  }
}

void TellCalibration(const Tell& tell)
{
  const auto settings = Kodi();
  if (!settings || !Screen() || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D))
    return;
  CVariant out = InUse(settings);
  out["on"] = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D);
  out["now"] = Now();
  out["hand"] = ByHand();
  out["half"] = Screen()->LutHalf();
  out["n"] = g_changes.load();
  out["h"] = HandIs();
  tell("lut", Level::PICTURE, out);
}

void StopCalibration()
{
  if (g_halfEnds)
    g_halfEnds->Stop(true);
  g_halfEnds.reset();
  if (auto* output = Screen())
    output->ShowLutHalf(0ms);
}

std::string CalibrationPath(const std::string& name)
{
  return IsFileName(name) && About(Folder() + name) ? FOLDER + name : "";
}

std::string CalibrationName(const std::string& path)
{
  return OfFolder(path);
}

Result CalibrationAgain(const std::string& text)
{
  const auto settings = Kodi();
  const std::vector<std::string> was = StringUtils::Split(text, '\n');
  const auto* output = Screen();
  // (they are of the display that Kodi showed on then)
  if (!settings || !output || was.size() != 4 || was[0] != output->DisplayLutKey())
    return Result::NOTHING;
  for (const std::string& path : {was[2], was[3]})
    if (const std::string name = OfFolder(path); !name.empty() && !About(Folder() + name))
      return Result::NOTHING;
  settings->SetString(SettingOf(Kind::SDR), was[2]);
  settings->SetString(SettingOf(Kind::HDR), was[3]);
  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D, was[1] == "1");
  Changed(settings);
  return Result::DONE;
}

} // namespace HADESWEB::PARTS

#else

namespace HADESWEB::PARTS
{
// (a Kodi that has no window system of its own, or was built without the bridge, has no calibration)
void Calibration(const Order& order, const CAnswer& answer)
{
  answer(Result::NOTHING);
}
void TellCalibration(const Tell& tell)
{
}
void StopCalibration()
{
}
Result CalibrationAgain(const std::string& text)
{
  return Result::NOTHING;
}
std::string CalibrationPath(const std::string& name)
{
  return "";
}
std::string CalibrationName(const std::string& path)
{
  return "";
}
} // namespace HADESWEB::PARTS

#endif
