/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

/*!
 * \file
 * \brief Hades: "Hades in your browser" while Kodi does not answer: who can still tell a phone what happens, and put it
 *        right, with a TV that shows nothing
 *
 * The porter (hades-web) comes here only where Kodi is not at its door. The lock is Kodi's own, the same code: the phones
 * that Kodi let in are the ones that get in here (Phones.h), with what each one may do (Orders.h), over the same
 * messages (Channel.h, Noise.h). It lets nobody in and changes nothing of the phones, and it has a list of its own of
 * what it carries out (Carry()): all the rest is answered that there is nothing to do it to, whatever the phone may.
 *
 * It is a program of its own with no rights (hades-rescue.service): it sees neither the drives nor the network, has
 * the phones as systemd gives them to it, without the keys for home automation (Phones.h InTwo()), keeps no file that a
 * phone sends, and can ask the kernel for little (Confine.h). What takes root are the fixed
 * words of Helper.h. It is there from the first phone that comes with Kodi away until a minute after the last one leaves.
 *
 * Called "hades-rescue key" it is the lock of the one phone that comes with a key made on another computer (Key.h), at a
 * door of its own (hades-key-rescue.service) and whether Kodi answers or not: that one is Level::RESCUE, which may do
 * less than any other, and the phones that Kodi let in are nobody there.
 *
 * packages/mediacenter/kodi of LibreELEC Hades builds it, of these files and no others of Kodi: Noise.cpp, Phones.cpp,
 * Channel.cpp, Service.cpp and this one.
 */

#include "../Displays.h"
#include "../Service.h"
#include "Confine.h"
#include "Helper.h"
#include "Key.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <pwd.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace HADESWEB;

namespace
{
#ifdef HADES_RESCUE_TEST
constexpr int64_t UNUSED_MS = 6 * 1000;
#else
constexpr int64_t UNUSED_MS = 60 * 1000; //!< nobody listens for this long: it goes
#endif
constexpr int64_t STARTS_S = 45; //!< Kodi may take this long to answer: it starts
constexpr int64_t BETWEEN_MS = 15 * 1000; //!< ... and there may be this long between one Kodi and the next
constexpr int64_t PART = 1024 * 1024; //!< of the report, as rescue-do gives it
constexpr const char* PORTER = "hadesweb";
constexpr int DOOR = 3; //!< what systemd gives: the socket of the porter
constexpr int LOCK = 4; //!< ... and the file of the key (Key.h)

#ifdef HADES_RESCUE_TEST
const std::string ROOT = std::getenv("HADES_RESCUE_ROOT") ? std::getenv("HADES_RESCUE_ROOT") : "";
#else
const std::string ROOT;
#endif

int64_t Now()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string TextOf(const std::string& path)
{
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

//! The file of the key, which is there open: this program could not open it
std::string LockText()
{
  std::string text(KEY::MOST_BYTES + 1, '\0');
  const ssize_t size = pread(LOCK, text.data(), text.size(), 0);
  text.resize(size > 0 ? static_cast<size_t>(size) : 0);
  return text;
}

//! In its place, so that nothing of what was there before is left
bool WriteLock(const std::string& text)
{
  return pwrite(LOCK, text.data(), text.size(), 0) == static_cast<ssize_t>(text.size()) &&
         ftruncate(LOCK, static_cast<off_t>(text.size())) == 0 && fsync(LOCK) == 0;
}

std::optional<int64_t> NumberOf(const std::string& path)
{
  const std::string text = TextOf(path);
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  return end != text.c_str() ? std::optional(static_cast<int64_t>(value)) : std::nullopt;
}

//! In s, as /proc/uptime has it, which is not in the sandbox
std::optional<int64_t> Uptime()
{
#ifdef HADES_RESCUE_TEST
  return NumberOf(ROOT + "/proc/uptime");
#else
  timespec up{};
  return clock_gettime(CLOCK_BOOTTIME, &up) == 0 ? std::optional<int64_t>(up.tv_sec) : std::nullopt;
#endif
}

class CRescue : public IApplication
{
public:
  explicit CRescue(bool byKey) : m_byKey(byKey) {}
  //! given: the folder of what systemd hands over
  bool Start(const std::string& given);
  void UntilUnused();
  void Stop();

private:
  void Carry(uint64_t ticket, Level level, const Order& order) override;
  void Ask(const Candidate& candidate) override;
  void CandidateGone() override {}
  void Save(const std::string& phones) override;
  int64_t Time() override
  {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  }
  int64_t Watching() override { return 0; }
  bool TakesFiles() override { return false; } //!< (it has no use for one, and little memory)
  void Look() override;
  void Log(const std::string& line) override { std::fprintf(stderr, "hades-rescue: %s\n", line.c_str()); }

  //! One at a time of each kind: what somebody waits for, and the report, which takes long
  struct Worker
  {
    std::thread thread;
    std::atomic<bool> works{false};
  };
  using Work = std::function<std::pair<Result, Bytes>()>;
  void Later(uint64_t ticket, Worker& worker, Work work);
  void Words(uint64_t ticket, std::string_view word);
  void Done(uint64_t ticket, Result result, Bytes&& given = {});
  void MakeReport();
  bool KeyEnded() const;
  std::string Helper() const { return ROOT + (m_byKey ? HELPER::KEY_SOCKET : HELPER::SOCKET); }

  std::string KodiJson();
  std::string ReportJson();
  static std::string ScreenJson();

  const bool m_byKey;
  std::atomic<bool> m_in{false}; //!< the phone of the key is in, or was
  int64_t m_until{0}; //!< the key: up to when, as Uptime()

  CService m_service{*this};
  Worker m_words, m_reports;
  std::atomic<int64_t> m_looked{Now()}; //!< when somebody listened
  int64_t m_downSince{0};
  std::atomic<bool> m_safe{false}; //!< the safe picture was asked for: Kodi puts it when it starts
  std::atomic<int64_t> m_safeAt{0};

  std::mutex m_mutex;
  struct Report
  {
    std::string state{"none"}; //!< as WebPc.cpp says it: none, making, ready or failed
    std::string why, name, files, bytes;
    int64_t since{0};
  } m_report;
};

bool CRescue::Start(const std::string& given)
{
  std::string phones;
  std::optional<KEY::Secret> secret;
  if (m_byKey)
  {
    const auto lock = KEY::Read(LockText());
    m_until = NumberOf(given + "/until").value_or(0);
    if (!lock || (!lock->secret && lock->phones.All().empty()) || KeyEnded())
    {
      Log("there is no key for a phone, or it ended");
      return false;
    }
    secret = lock->secret;
    m_in = !secret;
    if (m_in)
      phones = lock->phones.Text();
  }
  else
  {
    // (nobody gets in without them, and a phone would take it as that it was put out: better nobody at all)
    phones = TextOf(given + "/phones");
    CPhones known;
    if (!known.Read(phones) || !known.HasKey() || known.All().empty())
    {
      Log("there are no phones that were let in, or they could not be read");
      return false;
    }
  }
#ifdef HADES_RESCUE_TEST
  const passwd* user = getpwuid(getuid());
#else
  const passwd* user = getpwnam(PORTER);
#endif
  const char* fds = std::getenv("LISTEN_FDS");
  if (!user || !fds || std::string_view(fds) != (m_byKey ? "2" : "1"))
  {
    Log("it is started by its socket, for the porter of the page");
    return false;
  }
  // (the library of the keys reads what it needs of the system the first time that it is used)
  Key first{};
  if (!CRYPTO::Random(first) || !RESCUE::Confine(m_byKey ? LOCK : -1))
  {
    Log("it cannot be confined, and does not answer anybody without that");
    return false;
  }
  return m_service.Start({"", user->pw_uid, user->pw_gid, DOOR}, phones, m_byKey, secret);
}

void CRescue::UntilUnused()
{
  while ((m_words.works || m_reports.works || Now() - m_looked < UNUSED_MS) && !(m_byKey && KeyEnded()))
    std::this_thread::sleep_for(std::chrono::seconds(2));
  if (!m_byKey || !KeyEnded())
    return;
  m_service.Run([](CChannel& channel, int64_t) { channel.RemoveAll("ended"); });
  std::this_thread::sleep_for(std::chrono::seconds(1));
}

// ---------------------------------------------------------------------------------------------- the key

//! The time that it lasts is of the PC turned on: a clock that is not set, or that somebody sets, changes nothing of it
bool CRescue::KeyEnded() const
{
  const auto up = Uptime();
  return !up || *up >= m_until;
}

//! A phone that has the key, and listens: it is in, as the only one that will be
void CRescue::Ask(const Candidate& candidate)
{
  if (!m_byKey)
    return;
  m_service.Run(
      [this, serial = candidate.serial](CChannel& channel, int64_t)
      {
        if (!m_in && !KeyEnded() && channel.Answer(serial, Level::RESCUE))
        {
          m_in = true;
          Log("a phone came in with the key, which is spent");
        }
      });
}

/*!
 * \brief The phones changed. Of those of Kodi nothing is written here: when one was used is noted by Kodi, which has the
 *        file. The one of the key is written over the key itself, before the phone is told that it is in (CService): if
 *        that cannot be, it never was
 */
void CRescue::Save(const std::string& phones)
{
  if (!m_byKey || !m_in || WriteLock(KEY::Text(phones)))
    return;
  Log("the phone of the key could not be written down: it is not in");
  _exit(1);
}

void CRescue::Stop()
{
  m_service.Stop();
  for (Worker* worker : {&m_words, &m_reports})
    if (worker->thread.joinable())
      worker->thread.join();
}

// ---------------------------------------------------------------------------------------------- what it carries out

void CRescue::Done(uint64_t ticket, Result result, Bytes&& given)
{
  m_service.Run(
      [ticket, result, given = std::move(given)](CChannel& channel, int64_t) mutable
      {
        // (what gives nothing is answered with a word: "done")
        const auto what = given.empty() ? CChannel::What::PICTURE : CChannel::What::DATA;
        channel.Done(ticket, result, std::move(given), what);
      });
}

void CRescue::Later(uint64_t ticket, Worker& worker, Work work)
{
  if (worker.works.exchange(true))
    return Done(ticket, Result::BUSY);
  if (worker.thread.joinable())
    worker.thread.join();
  worker.thread = std::thread(
      [this, ticket, &worker, work = std::move(work)]
      {
        auto [result, given] = work();
        // (before it is told: who hears it may ask for the next one at once)
        worker.works = false;
        Done(ticket, result, std::move(given));
      });
}

void CRescue::Words(uint64_t ticket, std::string_view word)
{
  Later(ticket, m_words,
        [this, word]() -> std::pair<Result, Bytes>
        {
          const bool done = HELPER::Do(word, Helper().c_str());
          if (done && word == HELPER::SAFE)
          {
            m_safeAt = Now();
            m_safe = true;
          }
          return {done ? Result::DONE : Result::NOTHING, {}};
        });
}

/*!
 * \brief The whole of what a phone can have done here. CChannel has looked at what the phone may (Orders.h); a key for
 *        home automation (Actions.h) is of a program and not of a person who looks at a dark screen, and none of its
 *        orders is in the list. Of a phone that came with a key only what BY_KEY has gets here, and the script that does
 *        it looks again (rescue-do).
 */
void CRescue::Carry(uint64_t ticket, Level level, const Order& order)
{
  if (!May(level, order.op))
    return Done(ticket, Result::LEVEL);
  const auto given = [this, ticket](std::string word, size_t most, int seconds)
  {
    Later(ticket, m_words,
          [this, word = std::move(word), most, seconds]() -> std::pair<Result, Bytes>
          {
            const auto said = HELPER::Ask(word, most + 3, seconds, Helper().c_str());
            if (!said || !said->starts_with("ok\n") || said->size() == 3)
              return {Result::NOTHING, {}};
            return {Result::DONE, Bytes(said->begin() + 3, said->end())};
          });
  };
  switch (order.op)
  {
    case Op::SCREEN:
    {
      const std::string json = ScreenJson();
      return Done(ticket, Result::DONE, Bytes(json.begin(), json.end()));
    }
    case Op::LOG:
      return given(std::string(order.number ? HELPER::LOG_ALL : HELPER::LOG_WRONG), CChannel::MOST_DATA - 3, 60);
    case Op::REPORT:
      MakeReport();
      return Done(ticket, Result::DONE);
    case Op::REPORT_PART:
      return given(std::string(HELPER::PART) + std::to_string(order.number), PART, 20);
    case Op::RESTART_KODI:
      return Words(ticket, HELPER::RESTART_KODI);
    case Op::RESTART:
      // (2 is to start in Windows, which is of Kodi)
      return order.number == 1 ? Words(ticket, HELPER::RESTART) : Done(ticket, Result::NOTHING);
    case Op::START_CLEAN:
      // (the way back is a restart of Kodi: LibreELEC's safe mode is one session)
      return Words(ticket, order.number ? HELPER::CLEAN : HELPER::RESTART_KODI);
    case Op::PICTURE_SAFE:
      return order.number == 1 ? Words(ticket, HELPER::SAFE) : Done(ticket, Result::NOTHING);
    default:
      return Done(ticket, Result::NOTHING);
  }
}

void CRescue::MakeReport()
{
  if (m_reports.works.exchange(true))
    return;
  if (m_reports.thread.joinable())
    m_reports.thread.join();
  {
    const std::lock_guard lock(m_mutex);
    m_report = {};
    m_report.state = "making";
    m_report.since = Now();
  }
  m_reports.thread = std::thread(
      [this]
      {
        // "ok<tab><files><tab><bytes><tab><name>", or "no <exit status of report.sh>"
        const std::string said = HELPER::Ask(HELPER::REPORT, 4096, 300, Helper().c_str()).value_or("");
        std::vector<std::string> parts;
        for (size_t from = 0; from <= said.size();)
        {
          const size_t to = std::min(said.find_first_of("\t\n", from), said.size());
          parts.push_back(said.substr(from, to - from));
          from = to + 1;
        }
        const auto number = [](const std::string& text)
        { return !text.empty() && text.size() < 16 && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; }); };
        const std::lock_guard lock(m_mutex);
        if (parts.size() >= 4 && parts[0] == "ok" && number(parts[1]) && number(parts[2]))
        {
          m_report.state = "ready";
          m_report.files = parts[1];
          m_report.bytes = parts[2];
          m_report.name = parts[3];
        }
        else
        {
          m_report.state = "failed";
          const std::string status = said.starts_with("no ") ? parts[0].substr(3) : "";
          m_report.why = status == "12" ? "room" : status == "13" ? "memory" : status == "15" ? "busy" : "other";
        }
        m_reports.works = false;
      });
}

// ---------------------------------------------------------------------------------------------- what it tells

/*!
 * \brief What Kodi does, as systemd and kodi-failed-notice of LibreELEC Hades leave it written. (A phone that came with a
 *        key is here also with a Kodi that is well, and whether it answers is not known: it only "runs")
 */
std::string CRescue::KodiJson()
{
  const int64_t now = Now();
  const bool runs = TextOf(ROOT + "/sys/fs/cgroup/system.slice/kodi.service/cgroup.events").find("populated 1") != std::string::npos;
  const auto up = Uptime();
  const auto started = NumberOf(ROOT + "/run/kodi-failed-notice/start");
  const int64_t failed = NumberOf(ROOT + "/run/kodi-failed-notice/count").value_or(0);
  const int64_t ran = up && started ? *up - *started : -1;
  if (runs)
    m_downSince = 0;
  else if (!m_downSince)
    m_downSince = now;
  // (one that started since then has it, and asks at the TV)
  if (runs && ran >= STARTS_S && ran * 1000 < now - m_safeAt)
    m_safe = false;
  const char* state = failed > 0                                            ? "failing"
                      : runs && (ran < 0 || ran >= STARTS_S)                ? (m_byKey ? "runs" : "silent")
                      : runs || now - m_downSince < BETWEEN_MS || !started ? "starting"
                                                                            : "stopped";
  std::string out = std::string("{\"state\":\"") + state + "\"";
  if (failed > 0)
    out += ",\"n\":" + std::to_string(failed);
  if (m_safe)
    out += ",\"safe\":true";
  // (how long the key lasts, in hours: it does not change at each look)
  if (m_byKey)
    out += ",\"key\":" + std::to_string(std::max<int64_t>(0, m_until - up.value_or(m_until) + 3599) / 3600);
  return out + "}";
}

std::string CRescue::ReportJson()
{
  const std::lock_guard lock(m_mutex);
  std::string out = "{\"report\":{\"state\":" + JsonString(m_report.state);
  if (m_report.state == "making")
    out += ",\"since\":" + std::to_string(m_report.since);
  if (m_report.state == "failed")
    out += ",\"why\":" + JsonString(m_report.why);
  if (m_report.state == "ready")
    out += ",\"files\":" + m_report.files + ",\"bytes\":" + m_report.bytes + ",\"part\":" + std::to_string(PART) +
           ",\"name\":" + JsonString(m_report.name);
  return out + "}}";
}

std::string CRescue::ScreenJson()
{
  std::string out;
  for (const Display& one : Displays(ROOT + "/sys/class/drm"))
    out += std::string(out.empty() ? "" : ",") + "{\"out\":" + JsonString(one.output) + ",\"name\":" + JsonString(one.name) +
           ",\"on\":" + (one.connected ? "true" : "false") + ",\"used\":" + (one.used ? "true" : "false") +
           ",\"sleeps\":" + (one.sleeps ? "true" : "false") + "}";
  return "{\"displays\":[" + out + "]}";
}

void CRescue::Look()
{
  m_looked = Now();
  m_service.Looked(
      [byKey = m_byKey, kodi = KodiJson(), report = ReportJson()](CChannel& channel, int64_t)
      {
        channel.Tell("rescue", byKey ? Level::RESCUE : Level::GUEST, kodi);
        channel.Tell("pc", byKey ? Level::RESCUE : Level::ADMINISTER, report);
      });
}
} // namespace

int main(int argc, char** argv)
{
  // (it is the first process of its own system of processes, that no signal ends by itself. Nothing of it is left
  // half done: what it asked for goes on without it)
  std::signal(SIGTERM, [](int) { _exit(0); });
  const char* given = std::getenv("CREDENTIALS_DIRECTORY");
  CRescue rescue(argc == 2 && std::string_view(argv[1]) == "key");
  if (!given || !rescue.Start(given))
  {
    // (the porter that waits at the door is told that nobody is here, and it tells the phones)
    if (const int line = accept4(DOOR, nullptr, nullptr, SOCK_CLOEXEC); line >= 0)
      close(line);
    return 1;
  }
  rescue.UntilUnused();
  rescue.Stop();
  return 0;
}
