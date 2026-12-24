/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Session.h"

#include "Codes.h"
#include "FileItem.h"
#include "GUIPassword.h"
#include "Kept.h"
#include "LangInfo.h"
#include "MeterLink.h"
#include "Picture.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "XBDateTime.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/CurlFile.h"
#include "filesystem/IFileTypes.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIDialog.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/VideoAlone.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "network/hadesweb/CalibrationFiles.h"
#include "network/hadesweb/Parts.h"
#include "network/hadesweb/Phones.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/Digest.h"
#include "utils/DisplayInfo.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <system_error>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using KODI::GUILIB::CVideoAlone;

// The files of a calibration are with those that the user brings (network/hadesweb/WebCalibration.cpp): of the display,
// not of who watches it. What is only of the guide is in a folder that is not shown.
constexpr const char* FILES = "special://masterprofile/hades-calibration/";
constexpr const char* OWN = "special://masterprofile/hades-meter/";
constexpr const char* RECORDS = "records";
constexpr const char* CODES_FILE = "codes";
constexpr size_t MOST_FILES = 24; //!< as many as the page keeps
constexpr std::array<std::string_view, 1> REPORTS{".txt"};
constexpr size_t MOST_REPORT = 512 * 1024;
constexpr std::array<const char*, 2> CLIPS{"/usr/share/hades/patterns/hades-meter-sdr.mkv",
                                           "/usr/share/hades/patterns/hades-meter-hdr10.mkv"};
constexpr auto MOST_START = 25s; //!< a TV that changes to HDR takes some of them
constexpr auto MOST_SHOW = 3s;
constexpr double SHOWN = 0.15; //!< seconds from a frame that was presented to the light of any display

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

CWinSystemGbmGLESContext* Output()
{
  return dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
}

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

CGUIDialog* Window()
{
  auto* gui = CServiceBroker::GetGUI();
  return gui ? gui->GetWindowManager().GetWindow<CGUIDialog>(WINDOW_DIALOG_HADES_METER) : nullptr;
}

std::string Path(const char* folder, const std::string& name = {})
{
  return CSpecialProtocol::TranslatePath(folder) + name;
}

bool MakeFolder(const char* folder)
{
  std::error_code error;
  fs::create_directories(Path(folder), error);
  return !error;
}

std::string ReadWhole(const std::string& path, size_t most)
{
  std::error_code error;
  if (!fs::is_regular_file(path, error) || fs::file_size(path, error) > most || error)
    return {};
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

//! All of it or nothing, and on the disk once it returns
bool WriteWhole(const std::string& path, std::string_view text)
{
  const std::string part = path + ".part";
  const int file = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
  if (file < 0)
    return false;
  bool good = true;
  for (size_t at = 0; good && at < text.size();)
  {
    const ssize_t now = write(file, text.data() + at, text.size() - at);
    good = now > 0 || (now < 0 && errno == EINTR);
    at += now > 0 ? static_cast<size_t>(now) : 0;
  }
  good = fsync(file) == 0 && good;
  good = close(file) == 0 && good && rename(part.c_str(), path.c_str()) == 0;
  if (!good)
  {
    unlink(part.c_str());
    return false;
  }
  if (const int folder = open(fs::path(path).parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); folder >= 0)
  {
    fsync(folder);
    close(folder);
  }
  return true;
}

//! The files of a folder that end in one of these, by their names
template<typename Ends>
std::vector<std::string> NamesIn(const char* folder, const Ends& ends)
{
  std::vector<std::string> names;
  std::error_code error;
  for (fs::directory_iterator one(Path(folder), error), end; !error && one != end && names.size() < 200; one.increment(error))
  {
    const std::string name = one->path().filename().string();
    if (HADESWEB::IsLine(name) && !name.starts_with('.') && one->is_regular_file(error) &&
        std::ranges::any_of(ends, [&name](std::string_view end) { return HADESWEB::EndsIn(name, end); }))
      names.push_back(name);
  }
  std::ranges::sort(names);
  return names;
}

//! A name that no file of the folder has
std::string FreeName(const std::string& name, std::string_view end)
{
  std::string clean = HADESWEB::CleanFileName(name, end);
  const std::string stem = clean.substr(0, clean.size() - end.size());
  std::error_code error;
  for (int i = 2; fs::exists(Path(FILES, clean), error) && i < 1000; ++i)
    clean = StringUtils::Format("{} ({}){}", stem, i, end);
  return clean;
}

std::string Date()
{
  return CDateTime::GetCurrentDateTime().GetAsDBDate();
}

//! The settings and the records (the application thread)
class CShelf : public IShelf
{
public:
  CShelf() : m_settings(Settings()) {}

  std::string Get(std::string_view id) override
  {
    const auto setting = m_settings ? m_settings->GetSetting(std::string(id)) : nullptr;
    return setting ? setting->ToString() : std::string{};
  }

  bool Set(std::string_view id, const std::string& value) override
  {
    const auto setting = m_settings ? m_settings->GetSetting(std::string(id)) : nullptr;
    // (what is asked at the TV about some of them is asked by the guide already)
    const CDisplaySettings::CConfirmedChange confirmed;
    if (setting && setting->FromString(value))
      return true;
    CLog::Log(LOGERROR, "Colour meter: {} cannot be {}", id, value);
    return false;
  }

  bool Save() override { return m_settings && m_settings->Save(); }
  std::string Read() override { return ReadWhole(Path(OWN, RECORDS), CRecords::MOST_BYTES); }
  bool Write(const std::string& text) override { return MakeFolder(OWN) && WriteWhole(Path(OWN, RECORDS), text); }

  void Remove(const std::string& path) override
  {
    if (std::string_view name = path; name.starts_with(FILES))
    {
      name.remove_prefix(std::string_view(FILES).size());
      if (HADESWEB::IsFileName(name))
        unlink(Path(FILES, std::string(name)).c_str());
    }
  }

private:
  std::shared_ptr<CSettings> m_settings;
};

} // namespace

// ----------------------------------------------------------------------------------------- the meter

class CSession::CMeter : public IMeter
{
public:
  std::string Open() override
  {
    return m_link.Open(CODES::Load(Path(OWN, CODES_FILE)));
  }
  std::string Choose(const std::string& kind) override { return m_link.Choose(kind); }
  std::string Correct(const std::string& file) override
  {
    std::string what;
    std::string word = m_link.Correct(file, what);
    if (!word.empty())
      CLog::Log(LOGINFO, "Colour meter: that correction is not taken: {} {}", word, what);
    return word;
  }
  std::string Black() override { return m_link.Black(); }
  Reading Read() override { return m_link.Read(); }
  std::string Again() override { return m_link.Again(); }
  CMeterLink::Meter What() override { return m_link.What(); }
  void Cancel() override { m_link.Cancel(); }
  void Close() override { m_link.Close(); }

private:
  CMeterLink m_link;
};

// ----------------------------------------------------------------------------------------- the player

class CSession::CWorld : public IWorld
{
public:
  explicit CWorld(CSession& session) : m_session(session) {}

  std::vector<std::string> Plugged() override
  {
    std::vector<std::string> names;
    for (const auto& [place, name] : MetersPlugged())
      names.push_back(name);
    return names;
  }

  Screen Display() override
  {
    Screen screen;
    Now([&screen] { screen = DisplayNow(); });
    return screen;
  }

  bool Film() override
  {
    bool film = false;
    Now(
        [&film]
        {
          const auto player = Player();
          film = player && player->IsPlaying() && !IsOurs();
        });
    return film;
  }

  std::string Play(bool hdr) override
  {
    m_greys = m_cube = nullptr;
    // (its window would not let that of the video be opened)
    m_session.m_moving = true;
    const std::string word = Start(hdr);
    m_session.m_moving = false;
    return word;
  }

  void End() override
  {
    CVideoAlone::Set(false);
    m_greys = m_cube = nullptr;
    bool was = false;
    Now(
        [&was]
        {
          if (auto* output = Output())
          {
            output->ShowLutHalf(0ms);
            output->Measure(nullptr);
          }
          was = IsOurs();
          if (was)
            g_application.StopPlaying();
        });
    m_session.m_ours = false;
    if (was)
      Until([] { return !Player()->IsPlaying() && !IsFullScreen(); }, 5s);
  }

  void Alone(bool alone) override { CVideoAlone::Set(alone); }
  bool Covered() override { return m_session.m_covered; }

  bool Show(const Patch& patch) override
  {
    auto* output = Output();
    if (!output || !m_session.m_ours)
      return false;
    auto picture = std::make_shared<Picture>();
    picture->patch = patch;
    picture->greys = m_greys;
    picture->cube = m_cube;
    picture->hdr = m_hdr;
    picture->number = ++m_number;
    output->Measure(std::move(picture));
    const auto until = std::chrono::steady_clock::now() + MOST_SHOW;
    while (std::chrono::steady_clock::now() < until && !m_session.m_stopping)
    {
      const auto told = output->MeasuredNow();
      if (told.failed || told.why != DISPLAY_LUT::Reason::NONE)
        return false;
      if (static_cast<int>(told.number - m_number) >= 0)
      {
        Sleep(SHOWN);
        return m_session.m_ours;
      }
      Sleep(0.004);
    }
    return false;
  }

  void Take(const Correction& correction) override
  {
    // (from the same text that is written to its file: what is tried is what is kept)
    const auto lut = [](const std::string& text) -> std::shared_ptr<const dvbridge_lut>
    {
      std::string why;
      auto made = LutOf(text, why);
      if (!made)
        CLog::Log(LOGERROR, "Colour meter: the correction that was made is not one: {}", why);
      return made;
    };
    m_greys = correction.greys.at.empty() ? nullptr : lut(correction.greys.Text(""));
    m_cube = correction.cube.side ? lut(correction.cube.Text("")) : nullptr;
  }

  void Half(bool half) override
  {
    if (auto* output = Output())
      output->ShowLutHalf(half ? std::chrono::milliseconds(1h) : 0ms);
  }

  void Sleep(double seconds) override { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }
  double Clock() override
  {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  Undo CanUndo(bool hdr) override
  {
    Undo undo;
    Now([&undo, hdr] { undo = UndoNow(hdr); });
    return undo;
  }

  bool GoBack(bool hdr) override
  {
    bool good = false;
    Now([&good, hdr] { good = GoBackNow(hdr); });
    return good;
  }

  std::string Keep(const Result& result, const Wanted& wanted, bool adapts, const std::string& kind) override
  {
    Keeping keeping;
    keeping.hdr = wanted.transfer == Transfer::PQ;
    keeping.facts = result.facts;
    keeping.white = result.white;
    keeping.transfer = wanted.transfer;
    keeping.corrected = result.Better();
    keeping.adapts = adapts;
    keeping.colours = keeping.hdr || !Display().hdr.empty();

    const std::string name = StringUtils::Format("{} {} {}", Display().name, keeping.hdr ? "HDR" : "SDR", Date());
    std::vector<std::string> written;
    const auto write = [&written](const std::string& stem, const std::string& text, std::string& setting)
    {
      const std::string file = FreeName(stem, ".cube");
      if (!WriteWhole(Path(FILES, file), text))
        return false;
      written.push_back(file);
      setting = FILES + file;
      return true;
    };
    const auto leave = [&written](const char* word)
    {
      for (const std::string& file : written)
        unlink(Path(FILES, file).c_str());
      return std::string(word);
    };
    if (!MakeFolder(FILES))
      return "write";
    const bool greys = keeping.corrected && !result.correction.greys.at.empty();
    const bool cube = keeping.corrected && result.correction.cube.side > 0;
    const size_t more = static_cast<size_t>(greys) + static_cast<size_t>(cube);
    if (more && NamesIn(FILES, HADESWEB::ENDS).size() + more > MOST_FILES)
      return "full";
    if (greys && !write(name + " greys", result.correction.greys.Text(name), keeping.greys))
      return leave("write");
    if (cube && !write(name + " colours", result.correction.cube.Text(name), keeping.cube))
      return leave("write");

    Record record;
    record.when = CDateTime::GetCurrentDateTime().GetAsLocalizedDate();
    record.meter = m_session.Now().meter;
    record.kind = kind;
    bool good = false;
    Now(
        [&]
        {
          CShelf shelf;
          record.display = Key();
          good = MEASURE::Keep(shelf, std::move(record), keeping);
        });
    CLog::Log(LOGINFO, "Colour meter: the calibration of {} is kept: {}", keeping.hdr ? "HDR" : "SDR",
              good ? "done" : "it could not be written");
    return good ? std::string{} : leave("write");
  }

  std::vector<std::string> Files() override { return Corrections(); }

  bool File(const std::string& name, std::string& data) override
  {
    const std::vector<std::string> names = Files();
    if (std::ranges::find(names, name) == names.end())
      return false;
    data = ReadWhole(Path(FILES, name), CMeterLink::MOST_FILE);
    return !data.empty();
  }

  std::string Report(const std::string& text) override
  {
    if (!MakeFolder(FILES))
      return {};
    const std::string name = FreeName("Calibration report " + Date(), ".txt");
    return WriteWhole(Path(FILES, name), text) ? name : std::string{};
  }

  bool HasCodes() override { return CSession::HasCodes(); }
  bool ForgetCodes() override { return m_session.ForgetCodes(); }

  std::string Fetch(const std::function<bool()>& stop) override
  {
    // (a test has a server of its own. Wherever it comes from, only the file with that sum is used)
    const char* other = std::getenv("HADES_METER_CODES_FROM");
    std::string archive;
    std::atomic<bool> leave{false}, over{false};
    std::thread brings(
        [&]
        {
          XFILE::CCurlFile file;
          file.SetTimeout(20);
          file.IoControl(XFILE::IOControl::READ_ABORT, &leave);
          std::array<char, 65536> part;
          if (file.Open(CURL(other ? other : CODES::ADDRESS)))
            for (ssize_t now = 1; now > 0 && !leave && archive.size() <= CODES::BYTES;)
            {
              now = file.Read(part.data(), part.size());
              if (now > 0)
                archive.append(part.data(), static_cast<size_t>(now));
            }
          over = true;
        });
    // (whoever does not want to wait does not: a server that says nothing would take its time to be given up)
    while (!over)
    {
      if (!leave && (stop() || m_session.m_stopping))
        leave = true;
      Sleep(0.05);
    }
    brings.join();
    if (leave)
      return "stopped";
    CLog::Log(LOGINFO, "Colour meter: {} bytes came of the {} of the package of ArgyllCMS", archive.size(), CODES::BYTES);
    return archive.size() < CODES::BYTES ? std::string("net") : m_session.GiveCodes(archive);
  }

  void Changed() override
  {
    m_session.Later([this] { m_session.Follow(); });
  }

  // ---- the same, of whoever is on the application thread already
  static Screen DisplayNow()
  {
    Screen screen;
    auto* output = Output();
    const auto settings = Settings();
    if (!output || !settings)
    {
      screen.sdr = screen.hdr = "no-gpu";
      return screen;
    }
    screen.name = Name();
    const bool hdr = output->IsHDRDisplay();
    screen.sdr = hdr && settings->GetInt(AS_HDR) != 0 ? "as-hdr" : "";
    screen.hdr = hdr ? "" : "none";
    screen.adapts = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR10ADAPT) != 0;
    return screen;
  }

  static Undo UndoNow(bool hdr)
  {
    CShelf shelf;
    MEASURE::Recover(shelf, Key());
    CRecords records;
    records.Parse(shelf.Read());
    const Record* one = records.Last(Key(), hdr);
    Undo undo;
    undo.there = one && IsInUse(*one, [&shelf](std::string_view id) { return shelf.Get(id); });
    undo.when = undo.there ? one->when : "";
    return undo;
  }

  static bool GoBackNow(bool hdr)
  {
    CShelf shelf;
    const bool good = MEASURE::GoBack(shelf, Key(), hdr);
    CLog::Log(LOGINFO, "Colour meter: the picture of {} goes back to what it was before its calibration: {}",
              hdr ? "HDR" : "SDR", good ? "done" : "it could not be written");
    return good;
  }

  //! Carries out something on the application thread, and waits for it. false: it stops, and it was not
  bool Now(const std::function<void()>& what)
  {
    struct Call
    {
      std::mutex lock;
      std::condition_variable said;
      bool begun = false;
      bool done = false;
      bool nobody = false; //!< who asked for it went away: what it would write to is not there
    };
    const auto call = std::make_shared<Call>();
    HADESWEB::PARTS::OnApplication(
        [call, &what]
        {
          {
            const std::lock_guard lock(call->lock);
            if (call->nobody)
              return;
            call->begun = true;
          }
          what();
          const std::lock_guard lock(call->lock);
          call->done = true;
          call->said.notify_all();
        });
    std::unique_lock lock(call->lock);
    while (!call->done)
    {
      call->said.wait_for(lock, 50ms);
      if (m_session.m_stopping && !call->begun)
      {
        call->nobody = true;
        return false;
      }
    }
    return true;
  }

private:
  static constexpr const char* AS_HDR = "videoscreen.hadessdrashdr10";

  static std::string Key()
  {
    const auto* output = Output();
    const std::string key = output ? output->DisplayLutKey() : std::string{};
    return key.empty() ? "unknown" : key; // (one that does not say what it is)
  }

  static std::string Name()
  {
    const auto* output = Output();
    const auto info = output ? output->DeclaredDisplay() : nullptr;
    return info ? HADESWEB::CleanName(info->GetMake() + ' ' + info->GetModel(), 40) : std::string{};
  }

  static bool IsFullScreen()
  {
    return CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO;
  }

  //! The video that plays is the guide's (the application thread)
public:
  static bool IsOurs()
  {
    const auto player = Player();
    if (!player || !player->IsPlayingVideo())
      return false;
    const std::string path = g_application.CurrentFile();
    return std::ranges::any_of(CLIPS, [&path](const char* clip) { return path == clip; });
  }

private:
  //! Whether something of the application came to be in that time
  bool Until(const std::function<bool()>& is, std::chrono::steady_clock::duration most)
  {
    const auto until = std::chrono::steady_clock::now() + most;
    for (bool there = false; std::chrono::steady_clock::now() < until && !m_session.m_stopping; Sleep(0.05))
    {
      Now([&] { there = is(); });
      if (there)
        return true;
    }
    return false;
  }

  std::string Start(bool hdr)
  {
    if (!Output())
      return "way";
    if (std::error_code error; !fs::exists(CLIPS[hdr], error))
      return "clip";
    Now(
        []
        {
          if (auto* window = Window(); window && window->IsDialogRunning())
            window->Close(true);
          if (const auto player = Player(); player && player->IsPlaying())
            g_application.StopPlaying();
        });
    if (!Until([] { return !Player()->IsPlaying() && !IsFullScreen(); }, 10s))
      return "clip";
    m_hdr = hdr;
    Now(
        [this, hdr]
        {
          // (before it plays: how HDR is adapted is decided once for each video)
          auto picture = std::make_shared<Picture>();
          picture->hdr = hdr;
          picture->number = ++m_number;
          Output()->Measure(std::move(picture));
          auto item = std::make_unique<CFileItem>(CLIPS[hdr], false);
          item->SetLabel(Text(67040));
          CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, 0, 0, static_cast<void*>(item.release()));
        });
    const auto until = std::chrono::steady_clock::now() + MOST_START;
    while (std::chrono::steady_clock::now() < until && !m_session.m_stopping)
    {
      Sleep(0.05);
      const auto told = Output()->MeasuredNow();
      if (told.failed)
        return "way";
      if (!Player()->IsPlayingVideo())
        continue;
      if (told.why != DISPLAY_LUT::Reason::NONE && std::chrono::steady_clock::now() > until - MOST_START / 2)
      {
        CLog::Log(LOGINFO, "Colour meter: the video goes out in a way that is not corrected ({})", static_cast<int>(told.why));
        return "way";
      }
      if (static_cast<int>(told.number - m_number) >= 0)
      {
        bool there = false;
        Now([&there] { there = IsFullScreen() && IsOurs(); });
        if (there)
        {
          m_session.m_ours = true;
          return {};
        }
      }
    }
    return "clip";
  }

  CSession& m_session;
  std::shared_ptr<const dvbridge_lut> m_greys;
  std::shared_ptr<const dvbridge_lut> m_cube;
  bool m_hdr = false;
  // (never one that another guide gave: what was shown last says its number until something else is)
  static inline std::atomic<unsigned int> m_number{0};
};

// ----------------------------------------------------------------------------------------- the guide

struct CSession::Run
{
  explicit Run(CSession& session) : world(session), guide(world, meter) {}

  CMeter meter;
  CWorld world;
  CGuide guide;
  std::thread thread;
};

CSession& CSession::Get()
{
  static CSession session;
  return session;
}

CSession::~CSession() = default;

void CSession::Later(std::function<void()> what)
{
  if (!m_stopping)
    HADESWEB::PARTS::OnApplication(
        [this, what = std::move(what)]
        {
          if (!m_stopping)
            what();
        });
}

bool CSession::IsOpen() const
{
  const std::lock_guard lock(m_lock);
  return m_run != nullptr;
}

State CSession::Now() const
{
  const std::lock_guard lock(m_lock);
  return m_run ? m_run->guide.Now() : State{};
}

Sheet CSession::InWords(const State& state)
{
  return SheetOf(state, Text, std::use_facet<std::numpunct<char>>(g_langInfo.GetOriginalLocale()).decimal_point());
}

bool CSession::Can()
{
  return Output() != nullptr;
}

Sheet CSession::Offer() const
{
  State state;
  state.step = Step::WELCOME;
  state.plugged = Plugged();
  state.codes = HasCodes();
  state.undo = {CWorld::UndoNow(false), CWorld::UndoNow(true)};
  return InWords(state);
}

bool CSession::Begin(const Pressed& pressed)
{
  bool good = false;
  if (pressed.what == Press::UNDO)
    good = CWorld::GoBackNow(pressed.number == 1);
  else if (pressed.what == Press::FORGET)
    good = ForgetCodes();
  else
    return pressed.what == Press::NEXT && Open(pressed);
  ++m_changes;
  return good;
}

std::vector<std::string> CSession::Plugged() const
{
  const std::lock_guard lock(m_lock);
  return m_names;
}

bool CSession::Do(const Pressed& pressed, unsigned int screen)
{
  std::shared_ptr<Run> run;
  {
    const std::lock_guard lock(m_lock);
    run = m_run;
  }
  return run && run->guide.Do(pressed, screen);
}

bool CSession::Open(std::optional<Pressed> first)
{
  if (m_stopping || !Can())
    return false;
  // (one that has just ended goes first)
  Follow();
  if (IsOpen())
    return true;
  auto run = std::make_shared<Run>(*this);
  {
    const std::lock_guard lock(m_lock);
    m_run = run;
  }
  m_moving = m_covered = m_ours = false;
  CLog::Log(LOGINFO, "Colour meter: the guide is opened");
  // (from a phone, or by the meter that is plugged in, nobody has touched the remote control)
  if (const auto power = CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>())
  {
    power->ResetScreenSaver();
    power->WakeUpScreenSaverAndDPMS();
  }
  run->thread = std::thread(
      [guide = &run->guide, first = std::move(first)]
      {
        pthread_setname_np(pthread_self(), "ColourMeter");
        guide->Run(first);
      });
  return true;
}

void CSession::Follow()
{
  if (!IsOpen() || m_moving)
    return;
  auto* window = Window();
  if (Now().step == Step::CLOSED)
  {
    // (CLOSED is also what it is before its first step)
    if (Now().screen == 0)
      return;
    std::shared_ptr<Run> run;
    {
      const std::lock_guard lock(m_lock);
      run = std::exchange(m_run, nullptr);
    }
    if (run->thread.joinable())
      run->thread.join();
    ++m_changes;
    CLog::Log(LOGINFO, "Colour meter: the guide is closed");
    if (window && window->IsDialogRunning())
      window->Close();
    return;
  }
  if (window && !window->IsDialogRunning())
    window->Open(false);
}

void CSession::Frame()
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || !IsOpen() || m_moving)
    return;
  const int top = gui->GetWindowManager().GetTopmostModalDialog(true);
  m_covered = top != WINDOW_INVALID && top != WINDOW_DIALOG_HADES_METER;
  if (!m_ours)
    return;
  m_ours = CWorld::IsOurs();
  if (const auto player = Player(); !m_ours && player && player->IsPlaying())
  {
    // (somebody has put something else on: it is seen, and at once)
    CLog::Log(LOGINFO, "Colour meter: something else plays: the guide ends");
    CVideoAlone::Set(false);
    if (auto* output = Output())
      output->Measure(nullptr);
    Do({Press::CLOSE, 0, {}}, 0);
  }
}

void CSession::WindowClosed()
{
  if (m_moving || !IsOpen() || Now().step == Step::CLOSED)
    return;
  // (something of Kodi closed it: whoever was there does not see it any more)
  Do({Press::CLOSE, 0, {}}, 0);
}

void CSession::Stop()
{
  m_stopping = true;
  std::shared_ptr<Run> run;
  {
    const std::lock_guard lock(m_lock);
    run = std::exchange(m_run, nullptr);
  }
  CVideoAlone::Set(false);
  if (!run)
    return;
  run->guide.Quit();
  if (run->thread.joinable())
    run->thread.join();
  if (auto* output = Output())
    output->Measure(nullptr);
}

void CSession::LookAtUsb()
{
  if (m_stopping)
    return;
  MetersInUsb now = MetersPlugged();
  const std::vector<std::string> added = m_looked ? NewOnes(m_plugged, now) : std::vector<std::string>{};
  const bool other = m_looked && now != m_plugged;
  m_plugged = std::move(now);
  m_looked = true;
  {
    const std::lock_guard lock(m_lock);
    m_names.clear();
    for (const auto& [place, name] : m_plugged)
      m_names.push_back(name);
  }
  if (!other)
    return;
  ++m_changes;
  Later(
      [this, added]
      {
        if (IsOpen())
          return Poke();
        auto* gui = CServiceBroker::GetGUI();
        if (added.empty() || !gui || !Output())
          return;
        const auto player = Player();
        const auto profiles = CServiceBroker::GetSettingsComponent()->GetProfileManager();
        const auto& windows = gui->GetWindowManager();
        const int window = windows.GetActiveWindow();
        const bool locked = profiles->GetMasterProfile().getLockMode() != LockMode::EVERYONE && !g_passwordManager.bMasterUser &&
                            profiles->GetCurrentProfile().settingsLockLevel() != SettingsLock::NONE;
        // (one that somebody plugs in is to be used: where nothing is on its way, there is nothing to look for)
        if (player && !player->IsPlaying() && !windows.HasModalDialog(true) && !locked && window != WINDOW_INVALID &&
            window != WINDOW_LOGIN_SCREEN && window != WINDOW_STARTUP_ANIM && window != WINDOW_SPLASH)
        {
          Open();
          return;
        }
        CGUIDialogKaiToast::QueueNotification(
            CGUIDialogKaiToast::Info, StringUtils::Format(Text(67043), added.front()),
            StringUtils::Format(Text(67196), StringUtils::Format("{} > {}", Text(13000), Text(63706))), 10000);
      });
}

void CSession::Recover(const std::string& display)
{
  CShelf shelf;
  if (MEASURE::Recover(shelf, display))
    CLog::Log(LOGWARNING, "Colour meter: a calibration was cut while it was written: the picture is the one of before it");
}

std::string CSession::GiveCodes(std::string_view archive)
{
  using KODI::UTILITY::CDigest;
  if (archive.size() != CODES::BYTES ||
      !StringUtils::EqualsNoCase(CDigest::Calculate(CDigest::Type::SHA256, archive.data(), archive.size()), CODES::SHA256))
    return "bad";
  const std::string codes = CODES::FromArchive(archive);
  if (codes.empty())
    return "bad";
  if (!MakeFolder(OWN) || !CODES::Save(Path(OWN, CODES_FILE), codes))
    return "write";
  Poke();
  return {};
}

void CSession::Poke()
{
  ++m_changes;
  const std::lock_guard lock(m_lock);
  if (m_run)
    m_run->guide.Poke();
}

std::vector<std::string> CSession::Corrections()
{
  return NamesIn(FILES, HADESWEB::METER_ENDS);
}

std::vector<std::string> CSession::Reports()
{
  return NamesIn(FILES, REPORTS);
}

std::string CSession::Report(const std::string& name)
{
  const std::vector<std::string> names = Reports();
  return std::ranges::find(names, name) == names.end() ? std::string{} : ReadWhole(Path(FILES, name), MOST_REPORT);
}

std::string CSession::GiveCorrection(std::string& name, std::string_view text)
{
  // (hades-meter reads it whole when it is chosen, with the meter that it is for: here, that it is one of them)
  const std::string_view end = text.size() > CMeterLink::MOST_FILE ? std::string_view{} : HADESWEB::EndOfCorrection(text);
  if (end.empty())
    return "read";
  static std::mutex one; // (two phones at once)
  const std::lock_guard lock(one);
  const std::string clean = HADESWEB::CleanFileName(name, end);
  // (the same file again is the one that is there)
  if (ReadWhole(Path(FILES, clean), CMeterLink::MOST_FILE) != text)
  {
    if (Corrections().size() >= MOST_FILES)
      return "many";
    name = FreeName(name, end);
    if (!MakeFolder(FILES) || !WriteWhole(Path(FILES, name), text))
      return "write";
  }
  else
    name = clean;
  Poke();
  return {};
}

bool CSession::Remove(const std::string& name)
{
  const std::vector<std::string> corrections = Corrections(), reports = Reports();
  if (std::ranges::find(corrections, name) == corrections.end() && std::ranges::find(reports, name) == reports.end())
    return false;
  if (unlink(Path(FILES, name).c_str()) != 0)
    return false;
  Poke();
  return true;
}

bool CSession::HasCodes()
{
  return !CODES::Load(Path(OWN, CODES_FILE)).empty();
}

bool CSession::ForgetCodes()
{
  return CODES::Forget(Path(OWN, CODES_FILE));
}

} // namespace KODI::WINDOWING::GBM::MEASURE
