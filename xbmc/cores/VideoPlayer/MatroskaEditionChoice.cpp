/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MatroskaEditionChoice.h"

#include "DVDDemuxers/MatroskaEditions.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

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

// How long the reading of the header may take before the file plays as it is stored
constexpr auto PROBE_DEADLINE = 10s;

struct Probe
{
  XFILE::CFile file;
  std::chrono::steady_clock::time_point deadline;
  //! the application thread stopped waiting (the deadline, or the busy dialog cancelled)
  std::atomic<bool> abandoned{false};
};

int ProbeRead(void* opaque, uint8_t* buf, int size)
{
  auto* probe = static_cast<Probe*>(opaque);
  if (probe->abandoned)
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
  return probe->abandoned || std::chrono::steady_clock::now() > probe->deadline ? 1 : 0;
}

// Reads the header of a Matroska file (no stream probing, no packets) and what the demuxer exports
// of its editions. Runs on a thread of its own (ReadEditionsWaiting()).
bool ReadEditions(Probe& probe,
                  const std::string& path,
                  MKV_EDITIONS::File& out,
                  int64_t& durationMs)
{
  if (!probe.file.Open(path, XFILE::READ_TRUNCATED) || probe.abandoned)
    return false;

  constexpr int BUFFER_SIZE = 32768;
  auto* buffer = static_cast<unsigned char*>(av_malloc(BUFFER_SIZE));
  if (!buffer)
    return false;
  AVIOContext* io =
      avio_alloc_context(buffer, BUFFER_SIZE, 0, &probe, ProbeRead, nullptr, ProbeSeek);
  if (!io)
  {
    av_free(buffer);
    return false;
  }

  bool ok = false;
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
      AVDictionary* editions = nullptr;
      if (av_opt_get_dict_val(fc, "editions", AV_OPT_SEARCH_CHILDREN, &editions) >= 0 && editions)
      {
        out = MKV_EDITIONS::Parse(
            [editions](const char* key) -> const char*
            {
              const AVDictionaryEntry* e = av_dict_get(editions, key, nullptr, AV_DICT_MATCH_CASE);
              return e ? e->value : nullptr;
            });
        ok = true;
      }
      av_dict_free(&editions);
      durationMs = fc->duration > 0 ? fc->duration / (AV_TIME_BASE / 1000) : 0;
      avformat_close_input(&fc);
    }
  }
  av_freep(&io->buffer);
  avio_context_free(&io);
  return ok;
}

// What a reading on its own thread leaves for the application thread, which may stop waiting for it
// before it ends: shared by both, freed by the last
struct Reading
{
  Probe probe;
  std::string path;
  MKV_EDITIONS::File file;
  int64_t durationMs = 0;
  bool ok = false;
  std::atomic<bool> finished{false};
  CEvent done{true}; // manual reset: the busy dialog and the deadline both wait on it
};

enum class ReadResult
{
  READ,
  FAILED,
  LATE, //!< not done within the deadline: abandoned
  CANCELLED, //!< the user cancelled the busy dialog: abandoned
};

// The header is read on a thread of its own, and the application thread waits with the busy dialog,
// which keeps the interface drawn and can be cancelled: a server that does not answer (an open or a
// read of the network that does not return, which no deadline of FFmpeg's reaches) never freezes
// the interface. At the deadline, or when cancelled, the reading is abandoned: it stops at its next
// read, or when its server gives up, and frees what it holds; its answer is not used.
ReadResult ReadEditionsWaiting(const std::string& path,
                               MKV_EDITIONS::File& out,
                               int64_t& durationMs)
{
  auto reading = std::make_shared<Reading>();
  reading->path = path;
  reading->probe.deadline = std::chrono::steady_clock::now() + PROBE_DEADLINE;
  std::thread(
      [reading]
      {
        reading->ok =
            ReadEditions(reading->probe, reading->path, reading->file, reading->durationMs);
        reading->finished = true;
        reading->done.Set();
      })
      .detach();
  // the deadline, for a reading that hangs where FFmpeg's interrupt is not asked
  std::thread(
      [reading]
      {
        if (!reading->done.Wait(
                std::chrono::duration_cast<std::chrono::milliseconds>(PROBE_DEADLINE + 1s)))
          reading->done.Set();
      })
      .detach();
  const bool waited = CGUIDialogBusy::WaitOnEvent(reading->done, 100, true);
  if (!reading->finished)
  {
    reading->probe.abandoned = true;
    return waited ? ReadResult::LATE : ReadResult::CANCELLED;
  }
  if (!reading->ok)
    return ReadResult::FAILED;
  out = reading->file;
  durationMs = reading->durationMs;
  return ReadResult::READ;
}
} // namespace

namespace MKV_EDITIONS
{

std::optional<CFileItem> AskBeforePlayback(const CFileItem& item)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings || !settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESMKVEDITIONS))
    return std::nullopt;
  if (item.IsFolder() || item.HasPVRChannelInfoTag())
    return std::nullopt;
  const std::string path = item.GetDynPath();
  if (!URIUtils::HasExtension(path, ".mkv|.mk3d"))
    return std::nullopt;

  // Only a file on this device or on the local network is read before playback: a file over the
  // internet (an add-on's stream) would be opened twice, the second time by the player, with range
  // requests to its end, which servers that limit requests count
  if (!URIUtils::IsLocalOrLAN(path))
  {
    CLog::Log(LOGINFO,
              "MKV editions: {} is not on this device or the local network: it is not read before "
              "playback, and plays as it is stored",
              CURL::GetRedacted(path));
    return std::nullopt;
  }

  File file;
  int64_t durationMs = 0;
  const auto start = std::chrono::steady_clock::now();
  const ReadResult read = ReadEditionsWaiting(path, file, durationMs);
  if (read != ReadResult::READ)
  {
    CLog::Log(LOGINFO,
              "MKV editions: could not read the editions of {} ({}): it plays as it is stored",
              CURL::GetRedacted(path),
              read == ReadResult::LATE        ? "not within the deadline"
              : read == ReadResult::CANCELLED ? "cancelled"
                                              : "not a Matroska file it could read");
    return std::nullopt;
  }
  const auto took =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  const std::vector<size_t> offered = Offered(file, durationMs);
  CLog::Log(LOGINFO, "MKV editions: {} edition(s) in {} ({} ms to read), {} that can be offered",
            file.editions.size(), CURL::GetRedacted(path), took.count(), offered.size());
  if (offered.size() < 2)
    return std::nullopt;

  auto* dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return std::nullopt;
  dialog->Reset();
  dialog->SetHeading(CVariant{CGUIUtils::GetHadesString(39807, 32288)});
  const size_t fileDefault = DefaultEdition(file);
  int preselect = 0;
  for (size_t k = 0; k < offered.size(); k++)
  {
    const size_t i = offered[k];
    const Plan plan = PlanEdition(file, i, durationMs);
    const std::string label = file.editions[i].name.empty()
                                  ? StringUtils::Format(CGUIUtils::GetHadesString(39808, 32289), i + 1)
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

} // namespace MKV_EDITIONS
