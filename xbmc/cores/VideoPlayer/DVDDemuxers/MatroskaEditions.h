/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// The editions of a Matroska file, as the demuxer exports them (the read-only "editions" option of
// FFmpeg's matroska demuxer, ffmpeg-9940), and what playing one of them means for Kodi.
//
// An edition that is not ordered plays the whole file but its disabled chapters (RFC 9559: their
// content is skipped), which are cut out; its other chapters are marks. An ordered edition
// plays its enabled chapters, in their order; when they are parts of this same file, in ascending order
// and without overlap, that is the whole file with the parts in between cut out, which Kodi's edit
// decision list does (cuts with a seek). An ordered edition that uses parts of other files (segment
// linking), plays parts out of order or twice, or has a chapter without a start or an end, cannot be
// played that way and is not offered. A hidden edition is not offered either (RFC 9559: hidden editions
// are not available to the user interface). A hidden chapter is still played (hiding is for menus).
//
// Pure: no Kodi or FFmpeg state, so that a host test can run it.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace MKV_EDITIONS
{

// Gaps between two parts shorter than this are not cut, and overlaps shorter than this are taken as
// parts that follow each other: chapter times written by muxers are rounded (to the millisecond, or to a
// frame), and a cut is a seek, which costs more than the few milliseconds it would remove.
constexpr int64_t MIN_CUT_MS = 100;
constexpr int MAX_EDITIONS = 256;
constexpr int MAX_CHAPTERS = 4096;

struct Chapter
{
  int64_t startNs = -1; // -1: the file gives none
  int64_t endNs = -1;
  uint64_t uid = 0;
  bool hidden = false;
  bool enabled = true;
  std::string segmentUid; // lowercase hex; empty: the chapter names no segment
  std::string title;
};

struct Edition
{
  uint64_t uid = 0;
  bool isDefault = false;
  bool hidden = false;
  bool ordered = false;
  std::string name;
  std::vector<Chapter> chapters;
};

struct File
{
  std::string segmentUid;
  std::vector<Edition> editions;
};

enum class Reason
{
  NONE,
  HIDDEN, // EditionFlagHidden
  LINKED, // a part is in another file
  OUT_OF_ORDER, // parts out of order, overlapping or played twice
  INCOMPLETE, // no enabled part, a part without a start or an end, beyond the end, or no file length
};

inline const char* ReasonName(Reason r)
{
  switch (r)
  {
    case Reason::NONE:
      return "playable";
    case Reason::HIDDEN:
      return "hidden by the file";
    case Reason::LINKED:
      return "uses parts of other files (segment linking)";
    case Reason::OUT_OF_ORDER:
      return "its parts are out of order, overlap or repeat";
    case Reason::INCOMPLETE:
      return "a part has no start or end, or lies beyond the end of the file";
  }
  return "?";
}

struct Cut
{
  int64_t startMs;
  int64_t endMs;
  bool operator==(const Cut& o) const { return startMs == o.startMs && endMs == o.endMs; }
};

struct Plan
{
  bool offered = false;
  Reason reason = Reason::NONE;
  std::vector<Cut> cuts; // ascending, not overlapping, in file time
  int64_t durationMs = 0; // what plays
};

namespace DETAIL
{
inline bool ToU64(const char* s, uint64_t& out)
{
  if (!s || !*s || !std::isdigit(static_cast<unsigned char>(*s)))
    return false;
  char* end = nullptr;
  out = std::strtoull(s, &end, 10);
  return end && !*end;
}

inline std::string Lower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

inline int64_t NsToMs(int64_t ns)
{
  return (ns + 500000) / 1000000;
}
} // namespace DETAIL

// lookup(key) returns the value of that key of the exported dictionary, or nullptr.
template<typename Lookup>
File Parse(Lookup lookup)
{
  using namespace DETAIL;
  File file;
  uint64_t count = 0;
  if (!ToU64(lookup("count"), count))
    return file;
  count = std::min<uint64_t>(count, MAX_EDITIONS);
  if (const char* s = lookup("segment_uid"))
    file.segmentUid = Lower(s);
  auto flag = [&](const std::string& key, bool def)
  {
    uint64_t v = 0;
    return ToU64(lookup(key.c_str()), v) ? v != 0 : def;
  };
  for (uint64_t e = 0; e < count; e++)
  {
    const std::string ek = std::to_string(e) + ".";
    Edition ed;
    ToU64(lookup((ek + "uid").c_str()), ed.uid);
    ed.isDefault = flag(ek + "default", false);
    ed.hidden = flag(ek + "hidden", false);
    ed.ordered = flag(ek + "ordered", false);
    if (const char* s = lookup((ek + "name").c_str()))
      ed.name = s;
    uint64_t nch = 0;
    ToU64(lookup((ek + "chapters").c_str()), nch);
    nch = std::min<uint64_t>(nch, MAX_CHAPTERS);
    for (uint64_t c = 0; c < nch; c++)
    {
      const std::string ck = ek + std::to_string(c) + ".";
      Chapter ch;
      uint64_t v = 0;
      if (ToU64(lookup((ck + "start").c_str()), v) && v <= static_cast<uint64_t>(INT64_MAX))
        ch.startNs = static_cast<int64_t>(v);
      if (ToU64(lookup((ck + "end").c_str()), v) && v <= static_cast<uint64_t>(INT64_MAX))
        ch.endNs = static_cast<int64_t>(v);
      ToU64(lookup((ck + "uid").c_str()), ch.uid);
      ch.hidden = flag(ck + "hidden", false);
      ch.enabled = flag(ck + "enabled", true);
      if (const char* s = lookup((ck + "segment_uid").c_str()))
        ch.segmentUid = Lower(s);
      if (const char* s = lookup((ck + "title").c_str()))
        ch.title = s;
      ed.chapters.push_back(std::move(ch));
    }
    file.editions.push_back(std::move(ed));
  }
  return file;
}

inline Plan PlanEdition(const File& file, size_t index, int64_t fileDurationMs)
{
  using namespace DETAIL;
  Plan plan;
  if (index >= file.editions.size())
  {
    plan.reason = Reason::INCOMPLETE;
    return plan;
  }
  const Edition& ed = file.editions[index];
  if (ed.hidden)
  {
    plan.reason = Reason::HIDDEN;
    return plan;
  }
  if (!ed.ordered)
  {
    // RFC 9559: the content of a disabled chapter is skipped, in any edition
    std::vector<Cut> skip;
    for (const Chapter& ch : ed.chapters)
      if (!ch.enabled && ch.startNs >= 0 && ch.endNs > ch.startNs)
      {
        const int64_t s = NsToMs(ch.startNs);
        const int64_t e = fileDurationMs > 0 ? std::min(NsToMs(ch.endNs), fileDurationMs) : NsToMs(ch.endNs);
        if (e - s >= MIN_CUT_MS)
          skip.push_back({s, e});
      }
    std::sort(skip.begin(), skip.end(),
              [](const Cut& a, const Cut& b) { return a.startMs < b.startMs; });
    for (const Cut& c : skip)
    {
      if (!plan.cuts.empty() && c.startMs <= plan.cuts.back().endMs)
        plan.cuts.back().endMs = std::max(plan.cuts.back().endMs, c.endMs);
      else
        plan.cuts.push_back(c);
    }
    int64_t cutMs = 0;
    for (const Cut& c : plan.cuts)
      cutMs += c.endMs - c.startMs;
    plan.offered = true;
    plan.durationMs = std::max<int64_t>(fileDurationMs - cutMs, 0);
    return plan;
  }

  std::vector<const Chapter*> parts;
  for (const Chapter& ch : ed.chapters)
    if (ch.enabled)
      parts.push_back(&ch);
  for (const Chapter* ch : parts)
    if (!ch->segmentUid.empty() && ch->segmentUid != file.segmentUid)
    {
      plan.reason = Reason::LINKED;
      return plan;
    }
  if (parts.empty() || fileDurationMs <= 0)
  {
    plan.reason = Reason::INCOMPLETE;
    return plan;
  }

  int64_t played = 0; // end of what plays so far
  for (const Chapter* ch : parts)
  {
    if (ch->startNs < 0 || ch->endNs <= ch->startNs) // also no end (-1)
    {
      plan.reason = Reason::INCOMPLETE;
      plan.cuts.clear();
      return plan;
    }
    const int64_t start = NsToMs(ch->startNs);
    const int64_t end = NsToMs(ch->endNs);
    if (start >= fileDurationMs)
    {
      plan.reason = Reason::INCOMPLETE;
      plan.cuts.clear();
      return plan;
    }
    if (start <= played - MIN_CUT_MS)
    {
      plan.reason = Reason::OUT_OF_ORDER;
      plan.cuts.clear();
      return plan;
    }
    if (start - played >= MIN_CUT_MS)
      plan.cuts.push_back({played, start});
    played = std::max(played, end); // a part past the end: the tail is not cut
  }
  if (fileDurationMs - played >= MIN_CUT_MS)
    plan.cuts.push_back({played, fileDurationMs});

  int64_t cut = 0;
  for (const Cut& c : plan.cuts)
    cut += c.endMs - c.startMs;
  plan.offered = true;
  plan.durationMs = fileDurationMs - cut;
  return plan;
}

// The editions Kodi can offer, in the order of the file.
inline std::vector<size_t> Offered(const File& file, int64_t fileDurationMs)
{
  std::vector<size_t> out;
  for (size_t i = 0; i < file.editions.size(); i++)
    if (PlanEdition(file, i, fileDurationMs).offered)
      out.push_back(i);
  return out;
}

// The edition the file asks for when nobody chooses (EditionFlagDefault), else the first one.
inline size_t DefaultEdition(const File& file)
{
  for (size_t i = 0; i < file.editions.size(); i++)
    if (file.editions[i].isDefault)
      return i;
  return 0;
}

inline std::string FormatMs(int64_t ms)
{
  if (ms < 0)
    ms = 0;
  const int64_t s = (ms + 500) / 1000;
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", static_cast<long long>(s / 3600),
                static_cast<long long>(s / 60 % 60), static_cast<long long>(s % 60));
  return buf;
}

// What kodi.log says about the editions of a file: nothing for a file without editions or with a
// single one that is not ordered (an ordinary file with chapters).
inline std::vector<std::string> Describe(const File& file, int64_t fileDurationMs)
{
  std::vector<std::string> out;
  if (file.editions.empty() || (file.editions.size() == 1 && !file.editions[0].ordered))
    return out;
  const size_t offered = Offered(file, fileDurationMs).size();
  out.push_back(std::to_string(file.editions.size()) + " edition(s), " + std::to_string(offered) +
                " that can be offered, default " + std::to_string(DefaultEdition(file)) +
                (offered >= 2 ? "" : " (nothing to choose: the file plays as it is stored)"));
  for (size_t i = 0; i < file.editions.size(); i++)
  {
    const Edition& ed = file.editions[i];
    const Plan plan = PlanEdition(file, i, fileDurationMs);
    std::string line = "[" + std::to_string(i) + "] \"" + ed.name + "\" uid " + std::to_string(ed.uid) +
                       (ed.ordered ? ", ordered, " : ", not ordered, ") +
                       std::to_string(ed.chapters.size()) + " chapter(s): ";
    if (!plan.offered)
      line += std::string("not offered, ") + ReasonName(plan.reason);
    else if (!ed.ordered && plan.cuts.empty())
      line += "the whole file, " + FormatMs(plan.durationMs);
    else if (!ed.ordered)
      line += "the whole file but its disabled chapters, " + FormatMs(plan.durationMs) + " with " +
              std::to_string(plan.cuts.size()) + " cut(s)";
    else
      line += FormatMs(plan.durationMs) + " with " + std::to_string(plan.cuts.size()) + " cut(s)";
    out.push_back(line);
  }
  return out;
}

struct Choice
{
  bool play = false; // false: the file plays as it is stored
  size_t index = 0;
  Plan plan;
  std::string why; // when it does not play an edition although one was asked for
};

// The edition chosen before playback (index and uid, as MatroskaEditionChoice put them in the item),
// checked against what the player's own demuxer reads. requestedIndex < 0: none was chosen.
inline Choice Chosen(const File& file, int64_t requestedIndex, uint64_t requestedUid, int64_t fileDurationMs)
{
  Choice choice;
  if (requestedIndex < 0)
    return choice;
  if (static_cast<uint64_t>(requestedIndex) >= file.editions.size() ||
      file.editions[static_cast<size_t>(requestedIndex)].uid != requestedUid)
  {
    choice.why = "the edition chosen is not in the file the player opened";
    return choice;
  }
  choice.index = static_cast<size_t>(requestedIndex);
  choice.plan = PlanEdition(file, choice.index, fileDurationMs);
  if (!choice.plan.offered)
  {
    choice.why = std::string("the edition chosen cannot be played: ") + ReasonName(choice.plan.reason);
    return choice; // (a plan that is not offered has no cuts)
  }
  choice.play = true;
  return choice;
}

// --- the chapters of an edition

struct ChapterMark
{
  std::string name;
  int64_t startMs;
  int64_t endMs;
};

// The chapters Kodi lists for an edition, in file time (Kodi maps them to the time of the edition
// with its cuts): its enabled chapters that are not hidden and have a start, by start; the end is
// the chapter's own, else where the next one starts, else the end of the file.
inline std::vector<ChapterMark> EditionChapters(const File& file, size_t index, int64_t fileDurationMs)
{
  using namespace DETAIL;
  std::vector<ChapterMark> out;
  if (index >= file.editions.size())
    return out;
  std::vector<const Chapter*> list;
  for (const Chapter& ch : file.editions[index].chapters)
    if (ch.enabled && !ch.hidden && ch.startNs >= 0)
      list.push_back(&ch);
  std::stable_sort(list.begin(), list.end(),
                   [](const Chapter* a, const Chapter* b) { return a->startNs < b->startNs; });
  for (size_t i = 0; i < list.size(); i++)
  {
    int64_t end = list[i]->endNs > list[i]->startNs ? NsToMs(list[i]->endNs)
                  : i + 1 < list.size()              ? NsToMs(list[i + 1]->startNs)
                                                     : std::max<int64_t>(fileDurationMs, 0);
    out.push_back({list[i]->title, NsToMs(list[i]->startNs), end});
  }
  return out;
}

// --- positions saved while an edition played (resume point, bookmarks)
//
// Kodi saves a position in the time of what plays (the file without its cuts) and restores it with
// the cuts of the session that restores it. With editions those can differ, so the edition a
// position was saved with goes with it, in the player state that Kodi already saves with resume
// points and bookmarks (no new database field): "<hadesmkvedition>UID</hadesmkvedition>", or "none"
// for a file with editions played as it is stored.

struct Saved
{
  bool chosen = false;
  uint64_t uid = 0;
};

constexpr const char* STATE_OPEN = "<hadesmkvedition>";
constexpr const char* STATE_CLOSE = "</hadesmkvedition>";

inline std::string StateTag(const Saved& s)
{
  return std::string(STATE_OPEN) + (s.chosen ? std::to_string(s.uid) : std::string("none")) + STATE_CLOSE;
}

// The whole state must be the tag (a state of another player, a disc or a stack is not ours).
inline std::optional<Saved> ParseStateTag(const std::string& state)
{
  const std::string open(STATE_OPEN), close(STATE_CLOSE);
  if (state.size() <= open.size() + close.size() || state.compare(0, open.size(), open) != 0 ||
      state.compare(state.size() - close.size(), close.size(), close) != 0)
    return std::nullopt;
  const std::string v = state.substr(open.size(), state.size() - open.size() - close.size());
  Saved s;
  if (v == "none")
    return s;
  if (!DETAIL::ToU64(v.c_str(), s.uid))
    return std::nullopt;
  s.chosen = true;
  return s;
}

// What a saved player state says of the edition, for a file with editions to choose from: a state
// of ours names it ("none" from builds before positions without an edition were saved without a
// state); no state at all is the file as it is stored (as Kodi saves a position, and as every
// position saved before editions could be chosen is). Nothing for a state of another kind.
inline std::optional<Saved> SavedOfState(const std::string& state)
{
  if (state.empty())
    return Saved{};
  return ParseStateTag(state);
}

// Whether two saved editions are the same (the file as stored counts as one)
inline bool SameSaved(const Saved& a, const Saved& b)
{
  return a.chosen == b.chosen && (!a.chosen || a.uid == b.uid);
}

// The same arithmetic as CEdl::GetTimeWithoutCuts() and CEdl::GetTimeAfterRestoringCuts(), for cuts
// in ascending order that do not overlap.
inline int64_t RemoveCuts(const std::vector<Cut>& cuts, int64_t t)
{
  int64_t cut = 0;
  for (const Cut& c : cuts)
  {
    if (t >= c.startMs && t < c.endMs)
      cut += t - c.startMs - 1;
    else if (t >= c.startMs)
      cut += c.endMs - c.startMs;
  }
  return t - cut;
}

inline int64_t RestoreCuts(const std::vector<Cut>& cuts, int64_t t)
{
  for (const Cut& c : cuts)
    if (t > c.startMs + 1)
      t += c.endMs - c.startMs;
  return t;
}

// The rule of CEdl::AddEdit() for an edit added to a list: refused when its times are the wrong way
// round or before the start, when its start, or its end less 1 ms, lies in an edit that is there
// (start <= t < end, as CEdl::InEdit() reads it), or when it surrounds one. `there`: every edit of
// the list, cuts or not (a mute or a commercial break of an edit decision list file refuses a cut
// that falls in it as well).
inline bool EditAccepted(const std::vector<Cut>& there, const Cut& e)
{
  if (e.startMs < 0 || e.startMs >= e.endMs)
    return false;
  for (const Cut& h : there)
  {
    const auto in = [&h](int64_t t) { return t >= h.startMs && t < h.endMs; };
    if (in(e.startMs) || in(e.endMs - 1) || (e.startMs < h.startMs && e.endMs > h.endMs))
      return false;
  }
  return true;
}

// An edit of the edit list of a session (CEdl::GetRawEditList()), in milliseconds
struct ListEdit
{
  int64_t startMs;
  int64_t endMs;
  bool cut;
};

// The edits of the edit list of this session that come from edit decision list files, for
// FileTimeOfSaved(): the list less the cuts of the edition that CEdl::AddEdit() took into it
// (editionInList, CEdl::AddCuts()). A cut of a file identical to one of the edition is in the
// list once: as the file's, which came first, and AddEdit() refused the edition's (an edit is not
// applied twice); it is the file's, and stays.
inline void EditsOfFiles(const std::vector<ListEdit>& list,
                         const std::vector<Cut>& editionInList,
                         std::vector<Cut>& otherCuts,
                         std::vector<Cut>& otherEdits)
{
  for (const ListEdit& e : list)
  {
    const Cut c{e.startMs, e.endMs};
    if (e.cut && std::find(editionInList.begin(), editionInList.end(), c) != editionInList.end())
      continue;
    (e.cut ? otherCuts : otherEdits).push_back(c);
  }
}

// Where in the file a position saved with `saved` is. otherCuts: the cuts that do not come from an
// edition (edit decision list files), which were there when it was saved too; otherEdits: the other
// edits of those files (mutes, commercial breaks), which cut nothing but refuse an edition's cut
// that falls in them. The session that saved the position read those files first and then added the
// cuts of its edition one by one through CEdl::AddEdit(), which refuses a cut that overlaps an edit
// already there: such a cut was not removed from the time it saved, and is not added back here
// (EditAccepted()). The result lies within the file (0 to its duration, where that is known).
// Nothing when that edition is not in this file or cannot be played: the position cannot be placed.
inline std::optional<int64_t> FileTimeOfSaved(const File& file,
                                              const Saved& saved,
                                              std::vector<Cut> otherCuts,
                                              int64_t savedMs,
                                              int64_t fileDurationMs,
                                              const std::vector<Cut>& otherEdits = {})
{
  if (saved.chosen)
  {
    size_t i = 0;
    while (i < file.editions.size() && file.editions[i].uid != saved.uid)
      i++;
    const Plan plan = PlanEdition(file, i, fileDurationMs); // not in the file: not offered
    if (!plan.offered)
      return std::nullopt;
    std::vector<Cut> there = otherCuts;
    there.insert(there.end(), otherEdits.begin(), otherEdits.end());
    for (const Cut& cut : plan.cuts)
    {
      if (!EditAccepted(there, cut))
        continue;
      there.push_back(cut);
      otherCuts.push_back(cut);
    }
  }
  std::sort(otherCuts.begin(), otherCuts.end(),
            [](const Cut& a, const Cut& b) { return a.startMs < b.startMs; });
  int64_t t = RestoreCuts(otherCuts, savedMs);
  if (fileDurationMs > 0)
    t = std::min(t, fileDurationMs);
  return std::max<int64_t>(t, 0);
}

} // namespace MKV_EDITIONS
