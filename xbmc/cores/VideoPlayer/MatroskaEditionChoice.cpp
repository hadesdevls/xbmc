/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MatroskaEditionChoice.h"

#include "DVDDemuxers/MatroskaEditions.h"
#include "DVDDemuxers/MatroskaHeaderRead.h"
#include "FileItem.h"
#include "MatroskaHttpRange.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/CurlFile.h"
#include "filesystem/DllLibCurl.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

extern "C"
{
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
}

namespace
{
using namespace std::chrono_literals;

// How long the reading may take before the file plays as it is stored
constexpr auto PROBE_DEADLINE = 10s;
// How long Kodi, closing, waits for readings over HTTP that are left (StopReadings())
constexpr auto STOP_WAIT = 2s;
// How many paths what was read is kept for (the application thread only)
constexpr size_t REMEMBERED = 32;

//! Kodi is closing: every reading stops, and none starts
std::atomic<bool> g_closing{false};

//! The readings that have not ended, over HTTP and of files. Never freed, so that a reading that
//! outlives StopReadings() does not touch a freed object when it ends.
struct InFlight
{
  std::mutex lock;
  std::condition_variable ended;
  int http = 0;
  int files = 0;
};

InFlight& Readings()
{
  static InFlight* readings = new InFlight;
  return *readings;
}

enum class How
{
  FILE, //!< on this device or the local network: FFmpeg's demuxer
  HTTP, //!< by byte ranges (MatroskaHttpRange.h)
};

enum class ReadResult
{
  READ,
  FAILED,
  LATE, //!< not done within the deadline: abandoned
  CANCELLED, //!< the user cancelled the busy dialog: abandoned
};

struct ReadOutcome
{
  ReadResult result = ReadResult::FAILED;
  MKV_EDITIONS::File file;
  int64_t durationMs = 0;
  std::string why;
  int requests = 0;
  int64_t bytes = 0;
  bool tagsSkipped = false;
};

// What a reading on its own thread leaves for the application thread, which may stop waiting for it
// before it ends: shared by both, freed by the last
struct Reading
{
  How how = How::FILE;
  std::string path;
  std::chrono::steady_clock::time_point deadline;
  //! the application thread stopped waiting (the deadline, or the busy dialog cancelled)
  std::atomic<bool> abandoned{false};
  ReadOutcome outcome; // written before finished
  std::atomic<bool> finished{false};
  CEvent done{true}; // manual reset: the busy dialog and the deadline both wait on it
  bool Stopped() const { return abandoned || g_closing; }
};

struct Probe
{
  XFILE::CFile file;
  const Reading* reading = nullptr;
};

int ProbeRead(void* opaque, uint8_t* buf, int size)
{
  auto* probe = static_cast<Probe*>(opaque);
  if (probe->reading->Stopped())
    return AVERROR_EXIT;
  const ssize_t n = probe->file.Read(buf, static_cast<size_t>(size));
  if (n < 0)
    return AVERROR(EIO);
  return n == 0 ? AVERROR_EOF : static_cast<int>(n);
}

int64_t ProbeSeek(void* opaque, int64_t pos, int whence)
{
  auto* probe = static_cast<Probe*>(opaque);
  if (whence == AVSEEK_SIZE)
    return probe->file.GetLength();
  return probe->file.Seek(pos, whence & ~AVSEEK_FORCE);
}

int ProbeInterrupt(void* opaque)
{
  const auto* probe = static_cast<Probe*>(opaque);
  return probe->reading->Stopped() || std::chrono::steady_clock::now() > probe->reading->deadline
             ? 1
             : 0;
}

// A file on this device or the local network: the header of the Matroska file (no stream probing,
// no packets) and what the demuxer exports of its editions
void ReadFile(Reading& reading)
{
  ReadOutcome& out = reading.outcome;
  // here, on the thread of the reading: for a server named with dots this can ask DNS
  if (!URIUtils::IsLocalOrLAN(reading.path))
  {
    out.why = "not on this device or the local network, and not over HTTP: not read";
    return;
  }
  Probe probe;
  probe.reading = &reading;
  if (!probe.file.Open(reading.path, XFILE::READ_TRUNCATED) || reading.Stopped())
  {
    out.why = "the file could not be opened";
    return;
  }

  constexpr int BUFFER_SIZE = 32768;
  auto* buffer = static_cast<unsigned char*>(av_malloc(BUFFER_SIZE));
  if (!buffer)
    return;
  AVIOContext* io =
      avio_alloc_context(buffer, BUFFER_SIZE, 0, &probe, ProbeRead, nullptr, ProbeSeek);
  if (!io)
  {
    av_free(buffer);
    return;
  }

  const AVInputFormat* format = av_find_input_format("matroska");
  AVFormatContext* fc = format ? avformat_alloc_context() : nullptr;
  if (fc)
  {
    fc->pb = io;
    fc->flags |= AVFMT_FLAG_CUSTOM_IO;
    fc->interrupt_callback.callback = ProbeInterrupt;
    fc->interrupt_callback.opaque = &probe;
    // on failure avformat_open_input() frees the context, not the custom I/O
    if (avformat_open_input(&fc, "", format, nullptr) >= 0)
    {
      // a file without editions has no "editions": it is read, with none
      AVDictionary* editions = nullptr;
      if (av_opt_get_dict_val(fc, "editions", AV_OPT_SEARCH_CHILDREN, &editions) >= 0 && editions)
        out.file = MKV_EDITIONS::Parse(
            [editions](const char* key) -> const char*
            {
              const AVDictionaryEntry* e = av_dict_get(editions, key, nullptr, AV_DICT_MATCH_CASE);
              return e ? e->value : nullptr;
            });
      av_dict_free(&editions);
      out.durationMs = fc->duration > 0 ? fc->duration / (AV_TIME_BASE / 1000) : 0;
      out.result = ReadResult::READ;
      avformat_close_input(&fc);
    }
    else
      out.why = "not a Matroska file that the demuxer opens";
  }
  av_freep(&io->buffer);
  avio_context_free(&io);
}

// The curl session of a server, as CCurlFile::Open() takes it: DllLibCurlGlobal::easy_acquire()
// keeps sessions by protocol and server name, and curl keeps the connections in the session's multi
// handle. Released (idle, 30 s before it is closed) when this is destroyed: the player's own
// opening of the file takes the same session next, and the connection that is still open.
class CEditionsCurl : public XFILE::CCurlFile
{
public:
  bool Acquire(const std::string& path)
  {
    CURL url(path);
    ParseAndCorrectUrl(url);
    g_curlInterface.easy_acquire(url.GetProtocol().c_str(), url.GetHostName().c_str(),
                                 &m_state->m_easyHandle, &m_state->m_multiHandle);
    if (!m_state->m_easyHandle || !m_state->m_multiHandle)
      return false;
    // the options of any request of Kodi's (user agent, proxy, certificates, the headers of the
    // path): MatroskaHttpRange.h sets the rest
    SetCommonOptions(m_state);
    SetRequestHeaders(m_state);
    return true;
  }
  CURL_HANDLE* Easy() const { return m_state->m_easyHandle; }
  CURLM* Multi() const { return m_state->m_multiHandle; }
};

// A file over HTTP: by byte ranges, what names its editions
void ReadHttp(Reading& reading)
{
  using MKV_EDITIONS::HTTP::Failure;
  ReadOutcome& out = reading.outcome;
  CEditionsCurl session;
  if (!session.Acquire(reading.path))
  {
    out.why = "no curl session";
    return;
  }
  const MKV_EDITIONS::HTTP::Read read = MKV_EDITIONS::HTTP::ReadEditions(
      session.Easy(), session.Multi(), session.GetURL(), [&reading] { return reading.Stopped(); },
      reading.deadline);
  out.requests = read.requests;
  out.bytes = read.bytes;
  if (read.failure != Failure::NONE)
  {
    out.result = read.failure == Failure::LATE      ? ReadResult::LATE
                 : read.failure == Failure::STOPPED ? ReadResult::CANCELLED
                                                    : ReadResult::FAILED;
    out.why = read.why;
    return;
  }
  if (read.header.outcome != MKV_EDITIONS::HEADER::Outcome::READ)
  {
    out.why = read.header.why;
    return;
  }
  out.file = MKV_EDITIONS::HEADER::FromExported(read.header.exported);
  out.durationMs = read.header.durationMs;
  out.tagsSkipped = read.header.tagsSkipped;
  out.result = ReadResult::READ;
}

// The reading runs on a thread of its own, and the application thread waits with the busy dialog,
// which keeps the interface drawn and can be cancelled: a server that does not answer (an open or a
// read that does not return, which no deadline of FFmpeg's or curl's reaches) never freezes the
// interface. At the deadline, or when cancelled, the reading is abandoned: it stops at its next
// read (over HTTP within 100 ms), or when its server gives up, and frees what it holds; its answer
// is not used.
ReadOutcome ReadWaiting(How how, const std::string& path)
{
  auto reading = std::make_shared<Reading>();
  reading->how = how;
  reading->path = path;
  reading->deadline = std::chrono::steady_clock::now() + PROBE_DEADLINE;
  InFlight& inFlight = Readings();
  int& counted = how == How::HTTP ? inFlight.http : inFlight.files;
  {
    std::lock_guard lock(inFlight.lock);
    counted++;
  }
  try
  {
    std::thread(
        [reading]
        {
          if (reading->how == How::HTTP)
            ReadHttp(*reading);
          else
            ReadFile(*reading);
          reading->finished = true;
          reading->done.Set();
          // the session and the file of the reading are closed by now
          InFlight& readings = Readings();
          {
            std::lock_guard lock(readings.lock);
            (reading->how == How::HTTP ? readings.http : readings.files)--;
          }
          readings.ended.notify_all();
        })
        .detach();
  }
  catch (const std::system_error&)
  {
    {
      std::lock_guard lock(inFlight.lock);
      counted--;
    }
    ReadOutcome none;
    none.why = "no thread to read it";
    return none;
  }
  // the deadline, for a reading that hangs where neither FFmpeg's interrupt nor curl looks
  try
  {
    std::thread(
        [reading]
        {
          if (!reading->done.Wait(
                  std::chrono::duration_cast<std::chrono::milliseconds>(PROBE_DEADLINE + 1s)))
            reading->done.Set();
        })
        .detach();
  }
  catch (const std::system_error&)
  {
    reading->abandoned = true;
    ReadOutcome none;
    none.why = "no thread to wait for it";
    return none;
  }
  const bool waited = CGUIDialogBusy::WaitOnEvent(reading->done, 100, true);
  if (!reading->finished)
  {
    reading->abandoned = true;
    ReadOutcome abandoned;
    abandoned.result = waited ? ReadResult::LATE : ReadResult::CANCELLED;
    abandoned.why = waited ? "not within the deadline" : "cancelled";
    return abandoned;
  }
  return reading->outcome;
}

// What was read of a path in this session, the last REMEMBERED (only the application thread)
std::list<std::pair<std::string, ReadOutcome>>& Remembered()
{
  static std::list<std::pair<std::string, ReadOutcome>> remembered;
  return remembered;
}

const ReadOutcome* Recall(const std::string& path)
{
  auto& remembered = Remembered();
  for (auto it = remembered.begin(); it != remembered.end(); ++it)
    if (it->first == path)
    {
      remembered.splice(remembered.begin(), remembered, it);
      return &remembered.front().second;
    }
  return nullptr;
}

void Remember(const std::string& path, const ReadOutcome& outcome)
{
  auto& remembered = Remembered();
  remembered.emplace_front(path, outcome);
  if (remembered.size() > REMEMBERED)
    remembered.pop_back();
}
} // namespace

namespace MKV_EDITIONS
{

std::optional<CFileItem> AskBeforePlayback(const CFileItem& item)
{
  if (g_closing)
    return std::nullopt;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings || !settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESMKVEDITIONS))
    return std::nullopt;
  if (item.IsFolder() || item.HasPVRChannelInfoTag())
    return std::nullopt;
  // the path that plays: for an add-on's item, the URL it resolved to
  // (CApplicationPlay::ResolvePath())
  const std::string path = item.GetDynPath();
  if (!URIUtils::HasExtension(path, ".mkv|.mk3d") &&
      !StringUtils::EqualsNoCase(item.GetMimeType(), "video/x-matroska"))
    return std::nullopt;

  How how = How::FILE;
  const std::string protocol = CURL(path).GetTranslatedProtocol();
  if (URIUtils::IsPlugin(path))
  {
    CLog::Log(LOGINFO, "MKV editions: {} is an add-on's path that was not resolved: it is not read",
              CURL::GetRedacted(path));
    return std::nullopt;
  }
  // Nothing here resolves a name: on this thread that would hold the interface, before the busy
  // dialog. URIUtils::IsInternetStream() looks at the protocol only; whether a file server is on
  // the local network (URIUtils::IsLocalOrLAN(), which can ask DNS) is asked by the reading.
  if (protocol == "http" || protocol == "https")
    how = How::HTTP;
  else if (URIUtils::IsInternetStream(path))
  {
    CLog::Log(LOGINFO,
              "MKV editions: {} is a stream of a protocol that is not read before playback: it "
              "plays as it is stored",
              CURL::GetRedacted(path));
    return std::nullopt;
  }

  const auto start = std::chrono::steady_clock::now();
  ReadOutcome read;
  bool again = false;
  if (const ReadOutcome* known = Recall(path))
  {
    read = *known;
    again = true;
  }
  else
  {
    read = ReadWaiting(how, path);
    // a reading cancelled by the user is not kept: the next playback may read it
    if (read.result != ReadResult::CANCELLED)
      Remember(path, read);
  }
  const auto took =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  if (read.result != ReadResult::READ)
  {
    CLog::Log(LOGINFO,
              "MKV editions: could not read the editions of {} ({}{}): it plays as it is stored",
              CURL::GetRedacted(path), read.why,
              again ? "; read before in this session, not read again" : "");
    return std::nullopt;
  }
  if (read.tagsSkipped && !again)
    CLog::Log(LOGINFO,
              "MKV editions: the tags of {} that name editions do not fit in what is read before "
              "playback: those editions are offered without their name",
              CURL::GetRedacted(path));
  const File& file = read.file;
  const int64_t durationMs = read.durationMs;
  const std::vector<size_t> offered = Offered(file, durationMs);
  if (again)
    CLog::Log(LOGINFO,
              "MKV editions: {} edition(s) in {} (read before in this session, not read again), {} "
              "that can be offered",
              file.editions.size(), CURL::GetRedacted(path), offered.size());
  else if (how == How::HTTP)
    CLog::Log(LOGINFO,
              "MKV editions: {} edition(s) in {} ({} ms to read, by byte ranges: {} request(s), {} "
              "bytes), {} that can be offered",
              file.editions.size(), CURL::GetRedacted(path), took.count(), read.requests,
              read.bytes, offered.size());
  else
    CLog::Log(LOGINFO, "MKV editions: {} edition(s) in {} ({} ms to read), {} that can be offered",
              file.editions.size(), CURL::GetRedacted(path), took.count(), offered.size());
  if (offered.size() < 2)
    return std::nullopt;

  auto* dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return std::nullopt;
  dialog->Reset();
  dialog->SetHeading(CVariant{CGUIUtils::GetHadesString(59807, 52288)});
  const size_t fileDefault = DefaultEdition(file);
  int preselect = 0;
  for (size_t k = 0; k < offered.size(); k++)
  {
    const size_t i = offered[k];
    const Plan plan = PlanEdition(file, i, durationMs);
    const std::string label = file.editions[i].name.empty()
                                  ? StringUtils::Format(CGUIUtils::GetHadesString(59808, 52289), i + 1)
                                  : file.editions[i].name;
    CFileItem entry(label);
    entry.SetLabel2(StringUtils::SecondsToTimeString(static_cast<long>(plan.durationMs / 1000)));
    dialog->Add(entry);
    if (i == fileDefault)
      preselect = static_cast<int>(k);
  }
  dialog->SetSelected(preselect);
  dialog->Open();

  // Only a choice the user confirmed counts: a dialog closed by anything else plays the file as
  // it is stored, as without the setting.
  const int selected = dialog->GetSelectedItem();
  if (!dialog->IsConfirmed() || selected < 0 || static_cast<size_t>(selected) >= offered.size())
  {
    CLog::Log(LOGINFO, "MKV editions: no edition chosen: the file plays as it is stored");
    return std::nullopt;
  }
  const size_t chosen = offered[static_cast<size_t>(selected)];
  CFileItem withEdition(item);
  withEdition.SetProperty(PROPERTY_INDEX, static_cast<int>(chosen));
  withEdition.SetProperty(PROPERTY_UID, std::to_string(file.editions[chosen].uid));
  CLog::Log(LOGINFO, "MKV editions: edition {} \"{}\" chosen", chosen, file.editions[chosen].name);
  return withEdition;
}

std::optional<CFileItem> WithoutEdition(const CFileItem& item)
{
  if (!item.HasProperty(PROPERTY_INDEX) && !item.HasProperty(PROPERTY_UID))
    return std::nullopt;
  CFileItem without(item);
  without.ClearProperty(PROPERTY_INDEX);
  without.ClearProperty(PROPERTY_UID);
  CLog::Log(LOGINFO, "MKV editions: the edition of an earlier playback is not kept: the file plays "
                     "as it is stored");
  return without;
}

void StopReadings()
{
  g_closing = true;
  InFlight& inFlight = Readings();
  std::unique_lock lock(inFlight.lock);
  if (inFlight.http + inFlight.files == 0)
    return;
  // A reading over HTTP stops within 100 ms of being told. A reading of a file on the local network
  // stops at its next read, but a call to its server that does not answer (SMB, NFS) returns only
  // at the timeout of that client: it is waited for, so that it does not use the SMB client that
  // CApplication::Stop() frees right after this.
  std::chrono::seconds limit = std::chrono::duration_cast<std::chrono::seconds>(STOP_WAIT);
  if (inFlight.files > 0)
  {
    const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
    limit = std::chrono::seconds(std::max<int64_t>(advanced->m_sambaclienttimeout,
                                                   static_cast<int64_t>(advanced->m_nfsTimeout)) +
                                 2);
  }
  const int waiting = inFlight.http + inFlight.files;
  CLog::Log(LOGINFO,
            "MKV editions: {} reading(s) of a file's editions left running: they are stopped (at "
            "most {} s)",
            waiting, limit.count());
  const auto start = std::chrono::steady_clock::now();
  if (inFlight.ended.wait_for(lock, limit,
                              [&inFlight] { return inFlight.http + inFlight.files == 0; }))
    CLog::Log(LOGINFO, "MKV editions: the readings stopped in {} ms",
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start)
                  .count());
  else
    CLog::Log(
        LOGWARNING,
        "MKV editions: {} reading(s) over HTTP and {} of files did not stop within {} s: left",
        inFlight.http, inFlight.files, limit.count());
}

} // namespace MKV_EDITIONS
