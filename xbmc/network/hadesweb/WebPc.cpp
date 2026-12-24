/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */


#include "GUIInfoManager.h"
#include "HadesWeb.h"
#include "InputLevel.h"
#include "Parts.h"
#include "Phones.h"
#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "jobs/JobManager.h"
#include "utils/CPUInfo.h"
#include "utils/GpuInfo.h"
#include "utils/JSONVariantParser.h"
#include "utils/StringUtils.h"
#include "utils/Temperature.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace HADESWEB::PARTS
{
namespace
{
namespace fs = std::filesystem;

// ---------------------------------------------------------------------------------- other programs of the system

constexpr const char* FILTER = "/usr/lib/hades-diag/redact.sh";
constexpr const char* REPORTS = "/usr/lib/hades-diag/report.sh";
//! The socket of LibreELEC's settings, which have the update channel (LibreELEC-settings-9931)
constexpr const char* SETTINGS_SOCKET = "/var/run/service.libreelec.settings.sock";
//! ... and what they say of it, in a property of the Home window
constexpr const char* UPDATE_PROPERTY = "hades.update";

/*!
 * \brief Runs a command that is written here whole: nothing of a phone goes in it
 * \return its exit status; -1: it could not be run
 */
int Run(const std::string& command, std::string& output, size_t most)
{
  FILE* pipe = popen(command.c_str(), "re");
  if (!pipe)
    return -1;
  std::array<char, 16384> buffer;
  for (size_t got = 0; (got = fread(buffer.data(), 1, buffer.size(), pipe)) > 0;)
    if (output.size() < most)
      output.append(buffer.data(), std::min(got, most - output.size()));
  const int status = pclose(pipe);
  return status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void InBackground(std::function<void()> what)
{
  CServiceBroker::GetJobManager()->Submit(std::move(what), CJob::PRIORITY_DEDICATED);
}

std::string FirstLine(const fs::path& path)
{
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return StringUtils::Trim(line);
}

std::optional<double> Number(const fs::path& path)
{
  const std::string line = FirstLine(path);
  char* end = nullptr;
  const double value = std::strtod(line.c_str(), &end);
  return end != line.c_str() ? std::optional(value) : std::nullopt;
}

// ---------------------------------------------------------------------------------- how it is

std::string Version()
{
  std::ifstream file("/etc/os-release");
  std::string build;
  for (std::string line; std::getline(file, line);)
  {
    for (const std::string_view name : {"BUILDER_VERSION=", "VERSION="})
      if (line.starts_with(name))
      {
        std::string value = line.substr(name.size());
        StringUtils::Trim(value, "\"");
        if (name.front() == 'B')
          return value;
        build = value;
      }
  }
  return build;
}

//! The card that the way out of the network goes by: {how: cable or wifi, mbps, signal: of 100}
CVariant Network()
{
  CVariant out(CVariant::VariantTypeObject);
  std::ifstream routes("/proc/net/route");
  std::string card;
  for (std::string line; std::getline(routes, line);)
  {
    std::array<char, 32> name{};
    unsigned long to = 1;
    if (sscanf(line.c_str(), "%31s %lx", name.data(), &to) == 2 && to == 0)
    {
      card = name.data();
      break;
    }
  }
  if (card.empty() || card.find('/') != std::string::npos)
    return out;
  std::error_code error;
  const fs::path folder = fs::path("/sys/class/net") / card;
  if (!fs::exists(folder / "wireless", error) && !fs::exists(folder / "phy80211", error))
  {
    out["how"] = "cable";
    if (const auto speed = Number(folder / "speed"); speed && *speed > 0)
      out["mbps"] = static_cast<int>(*speed);
    return out;
  }
  out["how"] = "wifi";
  std::ifstream wireless("/proc/net/wireless");
  for (std::string line; std::getline(wireless, line);)
  {
    StringUtils::Trim(line);
    float link = 0, dbm = 0;
    if (line.starts_with(card + ":") && sscanf(line.c_str() + card.size() + 1, "%*x %f %f", &link, &dbm) == 2 && dbm < 0)
      // (as the signal is drawn everywhere: all of it from -50 dBm, none at -100)
      out["signal"] = std::clamp(static_cast<int>(2.0f * (dbm + 100.0f)), 0, 100);
  }
  return out;
}

//! Whether the firmware checks what starts, and whether this system checks itself
CVariant Seal()
{
  CVariant out(CVariant::VariantTypeObject);
  std::error_code error;
  if (!fs::exists("/sys/firmware/efi", error))
    out["boot"] = "bios";
  else
  {
    std::ifstream file("/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c", std::ios::binary);
    std::array<char, 5> value{};
    file.read(value.data(), value.size());
    out["boot"] = file.gcount() != 5 ? "unknown" : value[4] == 1 ? "on" : "off";
  }
  if (const std::string seal = FirstLine("/sys/kernel/security/hades/seal"); seal == "sealed" || seal == "unsealed")
    out["seal"] = seal;
  return out;
}

//! When Kodi last had to start again by itself, in seconds since 1970; 0: not in the last week
int64_t LastCrash()
{
  std::error_code error;
  int64_t last = 0;
  for (const auto& file : fs::directory_iterator(CSpecialProtocol::TranslatePath("special://logpath/"), error))
  {
    struct stat info{};
    if (file.path().filename().string().starts_with("kodi_crashlog_") && stat(file.path().c_str(), &info) == 0)
      last = std::max<int64_t>(last, info.st_mtime);
  }
  return last > std::time(nullptr) - 7 * 24 * 60 * 60 ? last : 0;
}

//! What is slow or could be: away from the application thread
void Measure(CVariant& out)
{
  // (of this part only: Kodi's own are asked for on its application thread)
  static const std::shared_ptr<CCPUInfo> cpu = CCPUInfo::GetCPUInfo();
  static const std::unique_ptr<CGPUInfo> gpu = CGPUInfo::GetGPUInfo();
  out["version"] = Version();
  struct statvfs room{};
  if (statvfs(CSpecialProtocol::TranslatePath("special://home/").c_str(), &room) == 0)
  {
    out["room"]["all"] = static_cast<double>(room.f_blocks) * room.f_frsize;
    out["room"]["free"] = static_cast<double>(room.f_bavail) * room.f_frsize;
  }
  std::ifstream file("/proc/meminfo");
  double all = 0, available = 0;
  for (std::string line; std::getline(file, line);)
  {
    if (line.starts_with("MemTotal:"))
      all = std::strtod(line.c_str() + 9, nullptr);
    else if (line.starts_with("MemAvailable:"))
      available = std::strtod(line.c_str() + 13, nullptr);
  }
  if (all > 0)
  {
    out["memory"]["all"] = all * 1024;
    out["memory"]["free"] = available * 1024;
  }
  // (the page says it when the clock of the PC is not that of the phone: certificates and guides go by it)
  const std::time_t now = std::time(nullptr);
  std::tm here{};
  localtime_r(&now, &here);
  out["time"] = static_cast<int64_t>(now);
  out["zone"] = static_cast<int>(here.tm_gmtoff / 60);
  if (const auto up = Number("/proc/uptime"))
    out["up"] = static_cast<int64_t>(*up);
  CTemperature warm;
  if (cpu)
  {
    std::string name = cpu->GetCPUModel();
    out["cpu"]["name"] = StringUtils::Trim(name);
    if (cpu->SupportsCPUUsage())
      out["cpu"]["use"] = cpu->GetUsedPercentage();
    if (cpu->GetTemperature(warm) && warm.IsValid())
      out["cpu"]["warm"] = static_cast<int>(std::lround(warm.ToCelsius()));
  }
  CTemperature card;
  if (gpu && gpu->GetTemperature(card) && card.IsValid())
    out["gpu"]["warm"] = static_cast<int>(std::lround(card.ToCelsius()));
  out["net"] = Network();
  out["seal"] = Seal();
  if (const int64_t crash = LastCrash())
    out["crash"] = crash;
}

void State(const CAnswer& answer)
{
  CVariant out(CVariant::VariantTypeObject);
  out["there"] = CServiceBroker::GetGUI()->GetInfoManager().EvaluateBool(
                     "Library.HasContent(Video) | Library.HasContent(Music)", INFO::DEFAULT_CONTEXT) ||
                 CServiceBroker::GetAddonMgr().HasInstalledAddons(ADDON::AddonType::VIDEO);
  out["checked"] = CSpecialProtocol::TranslatePath("special://home/").empty()
                       ? false
                       : access("/storage/.cache/hades-check/last.json", R_OK) == 0;
  InBackground(
      [answer, out]() mutable
      {
        // (one at a time: they share what they measure since the last time)
        static std::mutex mutex;
        const std::lock_guard lock(mutex);
        Measure(out);
        answer(out);
      });
}

// ---------------------------------------------------------------------------------- the log and the report

//! What tells one state of the log from another: 2 to 2^30 - 1 (1: a page that has none of it yet)
int LogMark(const std::string& log)
{
  struct stat now{};
  if (stat(log.c_str(), &now) != 0)
    return 2;
  const uint64_t mark = static_cast<uint64_t>(now.st_size) * 31 + static_cast<uint64_t>(now.st_ino);
  return static_cast<int>(mark % ((1u << 30) - 2)) + 2;
}

/*!
 * \brief The log. \p has 0: as it is now; else a page follows it, and has the one with that mark: Result::NOTHING while it is
 *        the same, and then the mark of the new one, in a line of its own before it
 *
 * All of it goes through the filter each time, and not only what is new: the filter takes out names that it learns from
 * what was said before.
 */
void Log(bool all, int has, const CAnswer& answer)
{
  InBackground(
      [all, has, answer]
      {
        const std::string log = CSpecialProtocol::TranslatePath("special://logpath/kodi.log");
        const int mark = has ? LogMark(log) : 0;
        if (has && mark == has)
          return answer(Result::NOTHING);
        // (Kodi's own folder: it has no quotes, and nothing else goes in the command)
        if (access(FILTER, R_OK) != 0 || log.find('\'') != std::string::npos)
          return answer(Result::NOTHING);
        const std::string kodi = "tail -c 524288 '" + log + "'";
        const std::string wrong = "{ journalctl -b -p err --no-pager -o short-precise -n 200; echo; grep -aE "
                                  "'^[^ ]+ [^ ]+ T:[0-9]+ +(error|critical|fatal|warning) <' '" +
                                  log + "' | tail -n 600; }";
        std::string text;
        // (what plays goes before who reads it as it is written)
        const int status = Run((all ? kodi : wrong) + " 2>/dev/null | " + (has ? "nice -n 15 " : "") + "/bin/sh " + FILTER +
                                   " 2>/dev/null",
                               text, CChannel::MOST_DATA - 16);
        // (cut short: the filter failed, and what it left is not whole)
        if (status != 0)
          return answer(Result::NOTHING);
        answer.Data(has ? std::to_string(mark) + "\n" + text : std::move(text));
      });
}

struct Report
{
  std::string state{"none"}; //!< none, making, ready or failed
  std::string why;
  std::string path;
  int64_t files{0};
  int64_t bytes{0};
  int64_t since{0};
};
std::mutex g_mutex;
Report g_report;

constexpr int64_t PART = 1024 * 1024;

void MakeReport(const CAnswer& answer)
{
  {
    const std::lock_guard lock(g_mutex);
    if (g_report.state == "making")
      return answer(Result::DONE);
    if (access(REPORTS, R_OK) != 0)
      return answer(Result::NOTHING);
    g_report = {};
    g_report.state = "making";
    g_report.since = Clock();
  }
  answer(Result::DONE);
  InBackground(
      []
      {
        std::string said;
        const int status = Run(std::string("/bin/sh ") + REPORTS + " now 2>/dev/null", said, 4096);
        // "<path><tab><files><tab><bytes>"
        const std::vector<std::string> parts = StringUtils::Split(StringUtils::Trim(said), "\t");
        const std::lock_guard lock(g_mutex);
        if (status == 0 && parts.size() == 3)
        {
          g_report.path = parts[0];
          g_report.files = std::strtoll(parts[1].c_str(), nullptr, 10);
          g_report.bytes = std::strtoll(parts[2].c_str(), nullptr, 10);
          g_report.state = "ready";
          return;
        }
        CLog::Log(LOGWARNING, "Hades in the browser: the report was not made ({})", status);
        g_report.state = "failed";
        g_report.why = status == 12 ? "room" : status == 13 ? "memory" : status == 15 ? "busy" : "other";
      });
}

void ReportPart(int n, const CAnswer& answer)
{
  std::string path;
  int64_t bytes = 0;
  {
    const std::lock_guard lock(g_mutex);
    if (g_report.state != "ready")
      return answer(Result::NOTHING);
    path = g_report.path;
    bytes = g_report.bytes;
  }
  if (n * PART >= bytes)
    return answer(Result::NOT_THAT);
  InBackground(
      [path, n, answer]
      {
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        std::string part(PART, '\0');
        const ssize_t got = fd < 0 ? -1 : pread(fd, part.data(), part.size(), n * PART);
        if (fd >= 0)
          close(fd);
        if (got <= 0)
          return answer(Result::NOTHING);
        part.resize(got);
        answer.Data(std::move(part));
      });
}

// ---------------------------------------------------------------------------------- the phones, and what is new

bool g_asking = false;

//! A question that only the remote control of the TV answers. It does not return until it does, or for a minute
bool AskTheTv(const std::string& text)
{
  if (g_asking)
    return false;
  g_asking = true;
  const CInputLevel::CTvAsks asks;
  bool cancelled = false;
  const bool yes = CGUIDialogYesNo::ShowAndGetInput(CVariant{Text(66300)}, CVariant{text}, cancelled, CVariant{""},
                                                    CVariant{""}, 60 * 1000);
  g_asking = false;
  return yes && !cancelled;
}

std::string NameOf(const std::string& name)
{
  return name.empty() ? Text(66321) : name;
}

std::optional<Phone> PhoneOf(const std::string& id)
{
  for (const Phone& phone : CHadesWeb::Get().Phones())
    if (Hex(phone.id) == id)
      return phone;
  return std::nullopt;
}

void Phones(const Order& order, const CAnswer& answer)
{
  CVariant out(CVariant::VariantTypeArray);
  for (const Phone& phone : CHadesWeb::Get().Phones())
  {
    CVariant one(CVariant::VariantTypeObject);
    one["id"] = Hex(phone.id);
    one["name"] = NameOf(phone.name);
    one["level"] = static_cast<int>(phone.level);
    one["used"] = phone.used;
    if (phone.level == Level::GUEST && phone.since)
      one["ends"] = phone.since + GUEST_LASTS;
    one["me"] = phone.id == order.from;
    out.push_back(std::move(one));
  }
  answer(out);
}

void ChangeLevel(const Order& order, const CAnswer& answer)
{
  const auto phone = PhoneOf(order.name);
  const auto level = order.text.size() == 1 ? AsLevel(order.text[0] - '0') : std::nullopt;
  if (!phone || !level)
    return answer(Result::NOT_THAT);
  if (*level == phone->level)
    return answer(Result::DONE);
  if (*level != Level::ADMINISTER)
  {
    CHadesWeb::Get().SetLevel(phone->id, *level);
    return answer(Result::DONE);
  }
  // (a phone does not make another one an administrator: who is at the TV does)
  if (g_asking)
    return answer(Result::BUSY);
  answer(Result::QUESTION);
  if (AskTheTv(StringUtils::Format(Text(66351), NameOf(phone->name), NameOf(order.by))))
    CHadesWeb::Get().SetLevel(phone->id, *level);
}

//! Says something to LibreELEC's settings, which are another program: it has nothing to answer
bool TellSettingsOfSystem(std::string_view what)
{
  const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0)
    return false;
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::string_view(SETTINGS_SOCKET).copy(address.sun_path, sizeof(address.sun_path) - 1);
  const bool said = connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
                    send(fd, what.data(), what.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(what.size());
  close(fd);
  return said;
}

//! What the settings of the system say of a new version, and only what can be of it
CVariant NewVersion()
{
  CVariant out(CVariant::VariantTypeObject), said;
  const CGUIWindow* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME);
  const std::string text = home ? home->GetProperty(UPDATE_PROPERTY).asString() : "";
  out["state"] = "unknown";
  if (text.empty() || text.size() > 4096 || !CJSONVariantParser::Parse(text, said) || !said.isObject())
    return out;
  const std::string state = said["state"].asString();
  for (const char* known : {"looking", "current", "newer", "getting", "waiting", "failed"})
    if (state == known)
      out["state"] = state;
  if (said["version"].isString())
    out["version"] = CleanName(said["version"].asString());
  if (said["why"].isString() && IsUtf8(said["why"].asString()))
    out["why"] = said["why"].asString();
  // (what is new in it, as the manifest of the update channel says it, once its signature was checked: LibreELEC-settings-9965)
  if (said["notes"].isString() && IsHttps(said["notes"].asString()))
    out["notes"] = said["notes"].asString();
  return out;
}

// ---- the keys for home automation

//! (of the application alone, as all that is asked here)
CNewKeys g_newKeys;

void Keys(const Order& order, const CAnswer& answer)
{
  CVariant out(CVariant::VariantTypeArray);
  for (const ActionKey& key : CHadesWeb::Get().Keys())
  {
    CVariant one(CVariant::VariantTypeObject), may(CVariant::VariantTypeArray);
    one["id"] = key.id;
    one["name"] = key.name;
    if (g_newKeys.Tells(key.id, order.from, Clock()))
      one["secret"] = Hex(key.secret);
    for (const std::string& name : key.may)
      may.push_back(name);
    one["may"] = std::move(may);
    out.push_back(std::move(one));
  }
  answer(out);
}

void AddKey(const Order& order, const CAnswer& answer)
{
  CVariant said;
  if (!CJSONVariantParser::Parse(order.text, said) || !said.isObject() || !said["name"].isString() || !said["may"].isArray())
    return answer(Result::NOT_THAT);
  ActionKey key;
  key.name = CleanName(said["name"].asString());
  for (auto name = said["may"].begin_array(); name != said["may"].end_array(); ++name)
    if (std::ranges::find(key.may, name->asString()) == key.may.end())
      key.may.push_back(name->asString());
  std::array<uint8_t, 8> id;
  if (!CRYPTO::Random(id) || !CRYPTO::Random(key.secret))
    return answer(Result::BUSY);
  for (const uint8_t b : id)
    key.id += "abcdefghijkmnpqrstuvwxyz23456789"[b & 31];
  if (CPhones empty; !empty.AddKey(key))
    return answer(Result::NOT_THAT);
  if (g_asking || CHadesWeb::Get().Keys().size() >= CPhones::MOST_KEYS)
    return answer(Result::BUSY);
  answer(Result::QUESTION);
  // (something new gets in: as with a phone, who is at the TV says yes)
  if (AskTheTv(StringUtils::Format(Text(66353), NameOf(order.by), key.name)))
  {
    g_newKeys.Made(key.id, order.from, Clock());
    CHadesWeb::Get().AddKey(key);
  }
}

void Update(const Order& order, const CAnswer& answer)
{
  if (order.number == 0)
    return answer(TellSettingsOfSystem("hades-update-look") ? Result::DONE : Result::NOTHING);
  const CVariant version = NewVersion();
  if (version["state"].asString() != "newer")
    return answer(Result::NOTHING);
  if (g_asking)
    return answer(Result::BUSY);
  answer(Result::QUESTION);
  if (AskTheTv(StringUtils::Format(Text(66352), NameOf(order.by), version["version"].asString())))
    TellSettingsOfSystem("hades-update-install");
}
} // namespace

void Pc(const Order& order, const CAnswer& answer)
{
  switch (order.op)
  {
    case Op::PC:
      return State(answer);
    case Op::LOG:
      return Log(order.number & 1, order.number >> 1, answer);
    case Op::REPORT:
      return MakeReport(answer);
    case Op::REPORT_PART:
      return ReportPart(order.number, answer);
    case Op::PHONES:
      return Phones(order, answer);
    case Op::PHONE_LEVEL:
      return ChangeLevel(order, answer);
    case Op::PHONE_OUT:
    {
      const auto phone = PhoneOf(order.name);
      if (!phone)
        return answer(Result::NOT_THAT);
      // (answered before: the phone may be that one)
      answer(Result::DONE);
      return CHadesWeb::Get().Remove(phone->id);
    }
    case Op::UPDATE:
      return Update(order, answer);
    case Op::KEYS:
      return Keys(order, answer);
    case Op::KEY_ADD:
      return AddKey(order, answer);
    case Op::KEY_OUT:
      answer(Result::DONE);
      return CHadesWeb::Get().RemoveKey(order.name);
    default:
      return;
  }
}

void TellPc(const Tell& tell)
{
  CVariant out(CVariant::VariantTypeObject), report(CVariant::VariantTypeObject);
  {
    const std::lock_guard lock(g_mutex);
    report["state"] = g_report.state;
    if (g_report.state == "making")
      report["since"] = g_report.since;
    if (g_report.state == "failed")
      report["why"] = g_report.why;
    if (g_report.state == "ready")
    {
      report["files"] = g_report.files;
      report["bytes"] = g_report.bytes;
      report["part"] = PART;
      report["name"] = g_report.path.substr(g_report.path.rfind('/') + 1);
    }
  }
  out["report"] = std::move(report);
  out["update"] = NewVersion();
  out["asking"] = g_asking;
  tell("pc", Level::ADMINISTER, out);
}

void StopPc()
{
  const std::lock_guard lock(g_mutex);
  // (one that is being made is finished, and stays where the settings of the system leave theirs)
  if (g_report.state != "making")
    g_report = {};
}

} // namespace HADESWEB::PARTS
