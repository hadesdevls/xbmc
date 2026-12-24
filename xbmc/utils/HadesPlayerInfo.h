/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

/*!
 * \file
 * \brief What the player information of Hades decides before it shows it (the overview page, the
 *        badges, the speaker layout, the table of the metadata levels, the values that just
 *        changed). Nothing of Kodi is here: a test runs it on the host.
 *
 * The skin draws what this says. It does not decide (a skin cannot test a list of conditions by
 * severity without evaluating all of them on every frame), and a decision made here is the same
 * in every skin and can be tested in both directions.
 */
namespace KODI
{
namespace UTILS
{
namespace PLAYERINFO
{

//! The three states of the sentence at the top of the overview page; the skin draws a symbol and
//! the sentence, never a colour alone: a tick, an "i" and an exclamation mark
enum class Severity
{
  OK, //!< it works as intended
  NOTE, //!< worth knowing, nothing is lost
  WARN, //!< not as it was meant to be
};

inline const char* SeverityName(Severity severity)
{
  switch (severity)
  {
    case Severity::OK:
      return "ok";
    case Severity::NOTE:
      return "note";
    case Severity::WARN:
      return "warn";
  }
  return "";
}

//! What is known of the playback when the sentence is decided; every field is "not so" or empty
//! where it is not known, and the sentence then says nothing about it
struct SummaryInput
{
  bool video = false; //!< a video is playing
  //! hades.src.hdrtype: what the file is: dolbyvision, hdr10, hdr10plus, hlg, or empty (SDR)
  std::string source;
  //! hades.dv.state: native, hdr10 (Dolby Vision rebuilt as HDR10), sdr, or empty
  std::string dvState;
  //! hades.dv.reason: why a Dolby Vision video is not native (empty when it is, or when not known)
  std::string dvReason;
  //! hades.out.signal: what the display is told: dv, hdr10plus, pq, hlg, hdrgamma, sdr, or empty
  //! (the connector does not say)
  std::string signal;
  //! why the display is not told that an HDR video is HDR (CHDRSignal::Reason, as a code): noprop,
  //! noedid, nostatic, noeotf, noblob, notqueued; empty when it is, or when the video is not HDR
  std::string hdrNotSent;
  //! Hades: the connector names the kernel option that gives the HDMI port of Intel graphics of
  //! display version 9 its HDR property ("HDR over HDMI on this Intel graphics",
  //! videoscreen.hadeshdrgmp: CWinSystemGbm::OffersBootOption()); where it has no such property
  //! (hdrNotSent noprop), turning that setting on is what to do
  bool hdrGmpOffered = false;
  //! Hades: the video is HDR and goes out as SDR because the user chose so ("Play HDR videos as
  //! SDR", videoscreen.hadeshdrassdr), on an output that would send its HDR
  bool hdrAsSdr = false;
  int failed = 0; //!< pictures of the last 10 s that were not shown (native Dolby Vision)
  int failedBefore = 0; //!< Hades: ... and of the 10 s before those, with some in the last too
  //! Hades: frames that Kodi lost in steady playback over the last CLostFrames::WINDOW_S seconds
  //! (CLostFrames): dropped by its video player (behind), skipped by its renderer (too late for
  //! their refresh); and whether that loss is sustained, the only loss that the sentence says
  int dropped = 0;
  int skipped = 0;
  bool lostSustained = false;
  //! Hades: ... frames lost while the stream was buffering, sustained (not a fault of the PC)
  bool bufferingLost = false;
  //! Hades: how busy the graphics are, in percent (hades.sys.gpu); -1: not known
  int gpuBusy = -1;
  //! Hades: the source gives less than the video takes, measured (utils/ConnectionMeter.h: SHORT),
  //! and the end of the file is not here yet
  bool sourceShort = false;
  int stepLevel = 0; //!< the level of simplification of the drawing of native Dolby Vision
  bool felGap = false; //!< the FEL residual was omitted for this picture
  //! the display rate against the video's (FitRate(): exact, multiple, near, mismatch), or empty
  std::string rateFit;
  //! "Adjust display refresh rate" is on (videoplayer.adjustrefreshrate): a rate that does not fit is
  //! then no setting to turn on, but a display without a mode at the video's rate that Kodi may use
  bool rateFollows = false;
  std::string audioWhy; //!< hades.audio.why: why the sound is decoded where it could be passed
  //! Hades: what is worth saying of a 3D video of two views (ViewsWord()): that its second view is
  //! not shown and why, "slow" (the processor did not keep up with both, and the video went back to
  //! 2D) or "dvipt" (Dolby Vision profile 20 whose base layer is no picture by itself: one view is
  //! rebuilt); that both are shown and what does not keep up, "draw" (the graphics card) or "copy"
  //! (the copies of the pictures); "paced", that fewer of its pictures are shown, at even distances,
  //! for the graphics card; or empty
  std::string secondView;
  //! Hades: why an HDR10+ video was not sent as Dolby Vision (DVBRIDGE::Hdr10PlusAsDolbyVisionWhy()):
  //! off, choice, nodv, hdr10plus, or empty (it was, or nothing was decided)
  std::string hdr10PlusAsDv;
  //! Hades: what sent an HDR10+ video as Dolby Vision to a display that takes HDR10+
  //! (DVBRIDGE::Hdr10PlusAsDolbyVisionOver()): always (the setting), choice (the video's own), or empty
  std::string hdr10PlusOver;
  //! Hades: why the HDR10+ metadata of the video do not go out, and it goes out as HDR10
  //! (CHDR10PlusOutput::NotSentWhy()): display, driver, displayport, layout, version, or empty
  std::string hdr10PlusNotSent;
  //! Hades: an HDR10 video whose light is fitted to the display by Hades (hades.out.adapt): not as it was made
  bool hdr10Adapted = false;
  bool dvReachable = false; //!< Hades: with it: this display can be sent native Dolby Vision
  bool hdr10PlusDpOffered = false; //!< Hades: ... and "HDR10+ over DisplayPort" can be tried
};

/*!
 * \brief Hades: SummaryInput::secondView
 * \param notShown why the second view is not shown (CDataCacheCore::SetVideoSecondView())
 * \param heldBy what holds the playback back with both views (SetVideoViewsHeldBy())
 * \param every one of every so many pictures is shown (SetVideoViewsPace())
 */
inline std::string ViewsWord(const std::string& notShown, const std::string& heldBy, int every)
{
  if (!notShown.empty())
    return notShown;
  return every > 1 ? "paced" : heldBy;
}

//! One thing worth saying about the playback
struct Note
{
  Severity severity = Severity::OK;
  //! dv_not_native, hdr_to_sdr, hdr_not_sent, frames_failed, frames_dropped, frames_skipped,
  //! frames_gpu, frames_buffering, step_down, fel_resync,
  //! rate_mismatch, audio_decoded, unknown_output, hdr_as_sdr, second_view (Hades: its arg is
  //! SummaryInput::secondView), hdr10plus_not_dv (Hades: its arg is SummaryInput::hdr10PlusAsDv),
  //! hdr10plus_as_dv (Hades: its arg is SummaryInput::hdr10PlusOver), hdr10plus_not_sent (Hades: its
  //! arg is SummaryInput::hdr10PlusNotSent)
  std::string code;
  std::string arg; //!< the reason, or the number, that the sentence has in it
  //! what to do about it: tv, mode, choice, rate, ratemode, hdr, sync, system, converteron,
  //! convertertry, port, hdrassdr (Hades: the setting "Play HDR videos as SDR"), dvthisvideo (Hades:
  //! Dolby Vision chosen for the video), hdr10plusmode (Hades: the setting "Play HDR10+ videos as
  //! Dolby Vision"), hdr10plusdv (Hades: the same setting, off, on a display that takes Dolby Vision),
  //! hdr10plusdp (Hades: the setting "HDR10+ over DisplayPort"), hdrgmp (Hades: the setting "HDR over
  //! HDMI on this Intel graphics"); or empty
  std::string todo;
};

//! The sentence of the overview page
struct Summary
{
  Severity state = Severity::OK; //!< hades.sum.state
  std::string code = "ok"; //!< hades.sum.code
  std::string arg; //!< hades.sum.arg
  std::string todo; //!< hades.sum.todo
  int more = 0; //!< hades.sum.more: the other things worth saying
  std::string head; //!< hades.sum.head: the heading
};

/*!
 * \brief What to do about a reason that a Dolby Vision video is not sent as Dolby Vision, in one
 *        of a few kinds: the TV input (tv), the output mode (mode), a choice that was made (choice)
 *        or nothing that a person does here (empty)
 *
 * (Hades: and the setting of the DisplayPort to HDMI converter of the board,
 * videoscreen.hadesdvconverter (DV_CONVERTER::Decide()), in the display settings: turned off
 * (converteroff), it goes back to Automatic (converteron); a board that is not on the list of those
 * where Dolby Vision was seen working through it (converterunlisted) can try it with On, and go back
 * to Automatic if the picture goes (convertertry). The display on a connector that the driver calls
 * DisplayPort with no converter that it takes (converter: an LSPCON or a dual-mode port on the
 * board, a DisplayPort or USB-C adapter; or the driver says so of the link) is the connection: an
 * HDMI output that the graphics card drives itself (port), not the TV input.)
 */
inline std::string TodoForReason(const std::string& reason)
{
  if (reason == "converteroff")
    return "converteron";
  if (reason == "converterunlisted")
    return "convertertry";
  if (reason == "converter")
    return "port";
  static const std::set<std::string> tv{"display",    "lloff", "legacy", "invalid", "edid",
                                        "driveredid", "sink",  "frl",    "nodv",    "edidpart"};
  static const std::set<std::string> mode{"mode", "refresh", "rate", "nomode", "noratemode", "link"};
  static const std::set<std::string> choice{"settings", "choice", "dualhdr", "view"};
  if (tv.count(reason))
    return "tv";
  if (mode.count(reason))
    return "mode";
  if (choice.count(reason))
    return "choice";
  return "";
}

/*!
 * \brief Hades: what to do about an HDR10+ video that "Play HDR10+ videos as Dolby Vision" did not send
 *        as Dolby Vision: Dolby Vision chosen for the video, where the display takes HDR10+
 *        (dvthisvideo); the choice of the video again (choice); for no native Dolby Vision, what the
 *        reason of the output says (TodoForReason())
 */
inline std::string Hdr10PlusAsDvTodo(const std::string& why, const std::string& dvReason)
{
  if (why == "hdr10plus")
    return "dvthisvideo";
  if (why == "choice")
    return "choice";
  if (why == "nodv")
    return TodoForReason(dvReason);
  return "";
}

/*!
 * \brief Hades: what would carry the data of each scene of an HDR10+ video that goes out as HDR10: the
 *        setting that sends it as Dolby Vision, where that is off and the display takes Dolby Vision;
 *        or the one that sends HDR10+ over DisplayPort, where that is what keeps it and can be tried.
 *        Nothing in 3D, which Dolby Vision does not go with, nor where nothing here would
 */
inline std::string Hdr10PlusNotSentTodo(const SummaryInput& in)
{
  if (in.hdr10PlusNotSent != "layout" && in.hdr10PlusAsDv == "off" && in.dvReachable)
    return "hdr10plusdv";
  if (in.hdr10PlusNotSent == "displayport" && in.hdr10PlusDpOffered)
    return "hdr10plusdp";
  return "";
}

/*!
 * \brief What to do about a reason that the sound is decoded where it could be passed through: the
 *        sync to the display (sync), passthrough turned off (passthrough) or turned off for this
 *        format (codec); nothing where the reason is not one that a setting changes
 */
inline std::string AudioTodo(const std::string& why)
{
  if (why == "syncdisplay")
    return "sync";
  if (why == "passthroughoff")
    return "passthrough";
  if (why == "codecoff")
    return "codec";
  return "";
}

/*!
 * \brief Whether the settings are why a stream that can be passed through is not: "passthroughoff"
 *        (passthrough is off), "codecoff" (it is on, and off for the format of this stream), or
 *        empty (it is on for it, or the format cannot be passed through)
 * \param codec the codec of the stream as VideoPlayer.AudioCodec has it (ac3, eac3, truehd, dts,
 *        dtshd_ma, ..., with the "_atmos" and "_x" kinds)
 */
inline std::string PassthroughOffWhy(const std::string& codec,
                                     bool passthrough,
                                     bool ac3,
                                     bool eac3,
                                     bool dts,
                                     bool truehd,
                                     bool dtshd)
{
  bool formatOn;
  if (codec == "ac3")
    formatOn = ac3;
  else if (codec.compare(0, 4, "eac3") == 0)
    formatOn = eac3;
  else if (codec.compare(0, 6, "truehd") == 0)
    formatOn = truehd;
  else if (codec.compare(0, 5, "dtshd") == 0)
    formatOn = dtshd;
  else if (codec == "dts")
    formatOn = dts;
  else
    return "";
  if (!passthrough)
    return "passthroughoff";
  return formatOn ? "" : "codecoff";
}

/*!
 * \brief The heading of the overview page: what the display is told, and, where it is not what
 *        the file is, that it is not
 * \return dv, dv_hdr10, dv_sdr, hdr10plus, hdr10plus_hdr10 (Hades: an HDR10+ file that goes out as
 *         HDR10), hdr10, hdr10_adapted (Hades: ... with its light fitted to the display), hlg, sdr,
 *         sdr_as_hdr10 (Hades: an SDR file whose display is told it is HDR10: "SDR videos in HDR10"),
 *         hdr_lost (an HDR file whose display is told it is not HDR),
 *         hdr_as_sdr (Hades: ... because the user chose so), or empty (not known)
 */
inline std::string HeadCode(const SummaryInput& in)
{
  if (!in.video)
    return "";
  if (in.dvState == "native" || in.signal == "dv")
    return "dv";
  if (in.source == "dolbyvision" && in.dvState == "hdr10")
    return "dv_hdr10";
  if (in.source == "dolbyvision" && in.dvState == "sdr")
    return "dv_sdr";
  const bool hdr = in.source == "hdr10" || in.source == "hdr10plus" || in.source == "hlg" ||
                   in.source == "dolbyvision";
  if (in.signal == "hdr10plus")
    return "hdr10plus";
  if (in.signal == "pq")
    return in.source == "sdr"            ? "sdr_as_hdr10"
           : in.source != "hdr10plus"    ? (in.hdr10Adapted ? "hdr10_adapted" : "hdr10")
           : in.hdr10PlusNotSent.empty() ? "hdr10plus"
                                         : "hdr10plus_hdr10";
  if (in.signal == "hlg")
    return "hlg";
  // an HDR file and an output that says SDR: the display is not told (Hades: or not because the
  // user chose so)
  if (in.signal == "sdr")
    return hdr ? (in.hdrAsSdr ? "hdr_as_sdr" : "hdr_lost") : in.source.empty() ? "" : "sdr";
  // the connector does not say what it is told: an SDR file is SDR whatever it says
  if (in.signal.empty() && in.source == "sdr")
    return "sdr";
  // ... and an HDR file whose display Kodi knows it does not tell that it is HDR (hdrNotSent: no HDR
  // property on the connector, no HDR in the EDID, ...) goes out as SDR all the same
  if (in.signal.empty() && hdr && !in.hdrNotSent.empty())
    return "hdr_lost";
  return "";
}

//! Hades: the graphics are named as the cause of frames lost from this busy, in percent
constexpr int LOST_GPU_BUSY = 90;

//! Hades: this many pictures of native Dolby Vision not shown in 10 s are said by themselves
constexpr int FAILED_SAID = 3;

//! Hades: a picture this many ms away from its sound, or less, goes out together with it: one refresh at
//! 24 Hz, and under what a viewer notices (ITU-R BT.1359-1: from 45 ms with the sound first, from 125 ms
//! with the picture first)
constexpr double AV_TOGETHER_MS = 42.0;

/*!
 * \brief Everything that is worth saying, most serious first, and in the order of the table of the
 *        overview page within a severity
 */
inline std::vector<Note> Notes(const SummaryInput& in)
{
  std::vector<Note> warn, note;
  if (!in.video)
    return {};
  const bool dv = in.source == "dolbyvision";
  // Dolby Vision that is not sent as Dolby Vision
  if (dv && in.dvState == "sdr")
    warn.push_back({Severity::WARN, "hdr_to_sdr", "", ""});
  else if (dv && in.dvState != "native" && in.signal != "dv")
    warn.push_back({Severity::WARN, "dv_not_native", in.dvReason, TodoForReason(in.dvReason)});
  // an HDR video whose display is not told it is HDR
  if (!in.hdrNotSent.empty())
    warn.push_back({Severity::WARN, "hdr_not_sent", in.hdrNotSent,
                    in.hdrNotSent == "noprop" && in.hdrGmpOffered ? "hdrgmp" : "hdr"});
  // Hades: pictures of native Dolby Vision that could not be shown, where it is more than one that came
  // too late by chance: several of them in 10 s, or some in one span of 10 s and in the next
  if (in.failed >= FAILED_SAID || (in.failed > 0 && in.failedBefore > 0))
    warn.push_back({Severity::WARN, "frames_failed", std::to_string(in.failed), "system"});
  // Hades: ... or a video that will stop to wait for its source: another version is the remedy
  if (in.sourceShort)
    warn.push_back({Severity::WARN, "source_slow", "", "lowerbitrate"});
  // Hades: frames that Kodi lost, only where the loss is sustained in steady playback (CLostFrames:
  // never a start, a seek, a pause, a new mode or a stream that buffers), named by its cause where
  // one can be seen: the graphics busy; a display rate that does not fit the video is said by
  // rate_mismatch, whose cadence skips frames by itself. Else how many, and what lost them.
  // Hades: ... and with a 3D video of two views, which of them it is was measured: it is said, and
  // not a second time by the count of the frames
  const bool views = in.secondView == "draw" || in.secondView == "copy" || in.secondView == "paced";
  if (views)
    warn.push_back({Severity::WARN, "second_view", in.secondView, "system"});
  else if (in.lostSustained && (in.dropped > 0 || in.skipped > 0) && in.rateFit != "mismatch")
  {
    if (in.gpuBusy >= LOST_GPU_BUSY)
      warn.push_back({Severity::WARN, "frames_gpu", std::to_string(in.gpuBusy), "system"});
    else
    {
      const Note dropped{Severity::WARN, "frames_dropped", std::to_string(in.dropped), "system"};
      const Note skipped{Severity::WARN, "frames_skipped", std::to_string(in.skipped), "system"};
      if (in.dropped >= in.skipped)
      {
        warn.push_back(dropped);
        if (in.skipped > 0)
          warn.push_back(skipped);
      }
      else
      {
        warn.push_back(skipped);
        if (in.dropped > 0)
          warn.push_back(dropped);
      }
    }
  }
  if (in.stepLevel > 0)
    warn.push_back({Severity::WARN, "step_down", std::to_string(in.stepLevel), "system"});
  // Hades: a 3D video that went back to 2D because the processor did not decode both views in
  // time: not as it was meant to be, and the system (a faster processor) is what changes it
  if (in.secondView == "slow")
    warn.push_back({Severity::WARN, "second_view", in.secondView, "system"});
  // (with the rate following the video already, what is missing is the mode: ratemode)
  if (in.rateFit == "mismatch")
    warn.push_back({Severity::WARN, "rate_mismatch", "", in.rateFollows ? "ratemode" : "rate"});
  if (in.felGap)
    note.push_back({Severity::NOTE, "fel_resync", "", ""});
  // Hades: frames lost while the stream buffers: the network or the source, not the PC
  if (in.bufferingLost)
    note.push_back({Severity::NOTE, "frames_buffering", "", ""});
  // Hades: ... and a Dolby Vision 3D video (profile 20) that plays one view, rebuilt: nothing is
  // shown wrong, and nothing is to be done
  if (in.secondView == "dvipt")
    note.push_back({Severity::NOTE, "second_view", in.secondView, ""});
  // Hades: an HDR video sent as SDR by the user's choice: not a fault, said with where it is chosen
  if (in.hdrAsSdr && !dv)
    note.push_back({Severity::NOTE, "hdr_as_sdr", "", "hdrassdr"});
  // Hades: an HDR10+ video that "Play HDR10+ videos as Dolby Vision", on, did not send as Dolby Vision:
  // why (nothing where the setting is off, which says it all; nothing is lost: it plays as HDR10+ or
  // HDR10)
  if (in.source == "hdr10plus" && in.dvState != "native" && in.signal != "dv" &&
      !in.hdr10PlusAsDv.empty() && in.hdr10PlusAsDv != "off")
    note.push_back({Severity::NOTE, "hdr10plus_not_dv", in.hdr10PlusAsDv,
                    Hdr10PlusAsDvTodo(in.hdr10PlusAsDv, in.dvReason)});
  // Hades: ... and one whose HDR10+ metadata do not reach the display: it is sent HDR10, and why
  if (in.source == "hdr10plus" && in.dvState != "native" && in.signal == "pq" &&
      !in.hdr10PlusNotSent.empty())
    note.push_back(
        {Severity::NOTE, "hdr10plus_not_sent", in.hdr10PlusNotSent, Hdr10PlusNotSentTodo(in)});
  // Hades: ... and one that "Play HDR10+ videos as Dolby Vision", Always, sent as Dolby Vision to a
  // display that takes HDR10+: the user's preference, not a fault, said with where it is chosen, as
  // the video's own HDR10+ is the more faithful picture there (Dolby Vision chosen for the video is
  // not said: the page shows that choice on its button)
  if (in.source == "hdr10plus" && (in.dvState == "native" || in.signal == "dv") &&
      in.hdr10PlusOver == "always")
    note.push_back({Severity::NOTE, "hdr10plus_as_dv", in.hdr10PlusOver, "hdr10plusmode"});
  if (!in.audioWhy.empty())
    note.push_back({Severity::NOTE, "audio_decoded", in.audioWhy, AudioTodo(in.audioWhy)});
  // what the display is told could not be read (the connector has no such property): the page
  // says so, for a video that is not a plain SDR one
  const bool hdr = dv || in.source == "hdr10" || in.source == "hdr10plus" || in.source == "hlg";
  if (in.signal.empty() && hdr && in.dvState != "native" && in.hdrNotSent.empty())
    note.push_back({Severity::NOTE, "unknown_output", "", ""});
  warn.insert(warn.end(), note.begin(), note.end());
  return warn;
}

/*!
 * \brief Hades: the frames that Kodi lost in steady playback, and whether the loss is sustained, for
 *        the sentence of the overview (SummaryInput::dropped, skipped, lostSustained, bufferingLost)
 *
 * Kodi counts, from the start of a video, the frames that its video player dropped because it was
 * behind and those that its renderer skipped because they came too late for their refresh (the
 * "drop" and "skip" of its debug information: CDataCacheCore::GetVideoDropped(),
 * GetVideoSkipped()). The window system samples them for as long as a video plays, twice a second,
 * with the state of the player (WatchPlayback()), so that who opens the player information because the
 * picture stutters is told so at once. Kodi loses frames by design around a start, a seek or a
 * chapter jump, a pause and its resume, a change of the refresh rate or of a stream, and while its
 * cache refills: those are no fault, and a person would blame Hades for what the network or a seek
 * caused. So the loss counts only in steady playback: for SETTLE_S seconds after a new output of a
 * video, a seek (the renderer's queue emptied) or any sample that is not playing at normal speed
 * (Restart()), nothing is counted; what is lost while the player buffers is counted apart.
 *
 * The sentence changes only on sustained loss: at least MIN_LOST frames over the last WINDOW_S
 * seconds, lost in at least MIN_PARTS of its parts of PART_S seconds, so that a one-off burst never
 * flips it. (The case of the audit: 4 dropped and 8 skipped in 10 s at 59.94 Hz, a frame lost about
 * every second, is past both in its second part; a burst of a few frames, or two lost a minute
 * apart, is not.) Samples after a gap (nothing was presented) or with counters that went back
 * (another video) start again. Pure logic: a host test runs it (tools/regress of LibreELEC,
 * kodi-host: verdict_test.cpp).
 */
class CLostFrames
{
public:
  static constexpr double WINDOW_S = 30.0;
  static constexpr double PART_S = 10.0;
  static constexpr double SETTLE_S = 5.0;
  //! the longest time between two samples of one window (seconds)
  static constexpr double GAP_S = 2.0;
  static constexpr int MIN_LOST = 6;
  static constexpr int MIN_PARTS = 2;

  //! What the window holds
  struct Lost
  {
    int dropped = 0;
    int skipped = 0;
    bool sustained = false; //!< in steady playback
    int buffering = 0; //!< lost while the player buffered
    bool bufferingSustained = false;
  };

  //! a new output of a video (its start, a new mode), a seek or a change of stream, or a moment that
  //! is not steady playback (paused, another speed, seeking), at now (seconds of a steady clock)
  void Restart(double now)
  {
    m_settleUntil = now + SETTLE_S;
    m_last.valid = false;
  }

  //! the counters of the video since it began at now, and whether the player is buffering
  void Sample(double now, int dropped, int skipped, bool buffering)
  {
    // (another video, a gap while nothing was presented, a clock that went back: nothing of what
    // was before is of this window)
    if (m_last.valid && (dropped < m_last.dropped || skipped < m_last.skipped || now < m_last.when ||
                         now - m_last.when > GAP_S))
    {
      m_events.clear();
      m_last.valid = false;
    }
    if (m_last.valid && now >= m_settleUntil)
    {
      const int d = dropped - m_last.dropped;
      const int s = skipped - m_last.skipped;
      if (d > 0 || s > 0)
        m_events.push_back({now, d, s, buffering});
    }
    m_last = {true, now, dropped, skipped};
    while (!m_events.empty() && m_events.front().when <= now - WINDOW_S)
      m_events.erase(m_events.begin());
  }

  Lost Window(double now) const
  {
    Lost lost;
    bool steadyPart[PARTS] = {};
    bool bufferingPart[PARTS] = {};
    for (const Event& e : m_events)
    {
      const double age = now - e.when;
      if (age < 0 || age >= WINDOW_S)
        continue;
      const int part = std::min(PARTS - 1, static_cast<int>(age / PART_S));
      if (e.buffering)
      {
        lost.buffering += e.dropped + e.skipped;
        bufferingPart[part] = true;
      }
      else
      {
        lost.dropped += e.dropped;
        lost.skipped += e.skipped;
        steadyPart[part] = true;
      }
    }
    const auto parts = [](const bool* p) { return static_cast<int>(std::count(p, p + PARTS, true)); };
    lost.sustained = lost.dropped + lost.skipped >= MIN_LOST && parts(steadyPart) >= MIN_PARTS;
    lost.bufferingSustained = lost.buffering >= MIN_LOST && parts(bufferingPart) >= MIN_PARTS;
    return lost;
  }

private:
  static constexpr int PARTS = static_cast<int>(WINDOW_S / PART_S);
  struct Event
  {
    double when;
    int dropped;
    int skipped;
    bool buffering;
  };
  struct Last
  {
    bool valid = false;
    double when = 0.0;
    int dropped = 0;
    int skipped = 0;
  };
  std::vector<Event> m_events;
  Last m_last;
  double m_settleUntil = 0.0;
};

//! The sentence: the first of the notes, and how many others there are
inline Summary Decide(const SummaryInput& in)
{
  Summary summary;
  summary.head = HeadCode(in);
  const std::vector<Note> notes = Notes(in);
  if (notes.empty())
    return summary;
  summary.state = notes.front().severity;
  summary.code = notes.front().code;
  summary.arg = notes.front().arg;
  summary.todo = notes.front().todo;
  summary.more = static_cast<int>(notes.size()) - 1;
  return summary;
}

/*!
 * \brief How the rate of the display fits the video's
 * \return exact (the same), multiple (a whole number of times, as 120 Hz for 24 fps), near (within
 *         1.5 % of one or of a multiple of it: 23.976 fps at 24 Hz is not a judder anyone sees),
 *         mismatch (anything else: 24 fps at 60 Hz), or empty where either is not known
 */
inline std::string FitRate(double hz, double fps)
{
  if (!(hz > 1.0) || !(fps > 1.0) || hz > 1000.0 || fps > 1000.0)
    return "";
  const double ratio = hz / fps;
  const double k = std::max(1.0, std::round(ratio));
  const double off = std::fabs(ratio - k) / k;
  if (off < 0.00005)
    return k == 1.0 ? "exact" : "multiple";
  if (off < 0.015)
    return "near";
  return "mismatch";
}

// ---- a 3D video

/*!
 * \brief Hades: what each eye gets of the output, in pixels, for a 3D output that goes this way
 *        (StereoShownCode()): the whole picture in frame packing, half its lines one above the other, half
 *        its columns side by side
 * \param width, height the picture of the mode, as it is in 2D
 * \return "1920x1080", or empty where it is not known (another layout) or the output is in 2D
 */
inline std::string EyeOfOutput(const std::string& shown, int width, int height)
{
  if (shown == "tab" || shown == "overunder")
    height /= 2;
  else if (shown == "sbs" || shown == "sidebyside")
    width /= 2;
  else if (shown != "fp")
    return "";
  return width > 0 && height > 0 ? std::to_string(width) + "x" + std::to_string(height) : "";
}

// ---- the decoder

/*!
 * \brief Whether a decoder's name says that the graphics card decodes part of the video and the
 *        processor the rest: the base view of MV-HEVC by the card's decoder, the second view by
 *        the processor ("ff-hevc-vaapi+cpu", KODI::MULTIVIEW::HybridBase)
 */
inline bool DecoderMixed(const std::string& name)
{
  return name.find("+cpu") != std::string::npos;
}

/*!
 * \brief The interface that a hardware decoder is named after: "VAAPI", "DRM PRIME", "VDPAU", "NVDEC",
 *        or empty (the name says none). The name is what Kodi gives (Player.Process(videodecoder):
 *        "ff-hevc-vaapi", "hevc-drm_prime"...).
 */
inline std::string DecoderApi(const std::string& name)
{
  std::string lower = name;
  for (auto& c : lower)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (lower.find("vaapi") != std::string::npos)
    return "VAAPI";
  if (lower.find("drm_prime") != std::string::npos || lower.find("drmprime") != std::string::npos)
    return "DRM PRIME";
  if (lower.find("vdpau") != std::string::npos)
    return "VDPAU";
  if (lower.find("nvdec") != std::string::npos || lower.find("cuvid") != std::string::npos)
    return "NVDEC";
  return "";
}

/*!
 * \brief What the video is (hades.src.hdrtype): what its stream says, or, where the stream says
 *        nothing of HDR, what its decoded picture is
 *
 * The stream's HDR type is the demuxer's, from the transfer function that the container or the
 * stream says when it opens (VideoPlayer.HdrType). A stream that says none there, as an add-on's
 * HLG stream may, was named SDR while its pictures are HLG (ARIB STD-B67), and the
 * display was sent HLG for them (CWinSystemGbm::SetHDR() goes by the picture). The transfer
 * function of the decoded picture names it then: HLG, or PQ (HDR10, or HDR10+ while its frames
 * carry that metadata). Not a stream with a Dolby Vision configuration record, nor one that says
 * what it is.
 * \param stream what the stream says: sdr, hdr10, hdr10plus, hlg or dolbyvision
 *        (COREELEC::StreamHdrName()), or empty where no video stream is open
 * \param dvProfile the profile of its Dolby Vision configuration record, 0 without one
 * \param transfer the transfer function of its decoded picture (AVCOL_TRC_*: 16 PQ, 18 HLG), -1
 *        before one is known (CWinSystemGbm::SourceColour)
 * \param hdr10PlusNow its frames carry HDR10+ metadata
 */
inline std::string SourceHdrType(const std::string& stream,
                                 int dvProfile,
                                 int transfer,
                                 bool hdr10PlusNow)
{
  if (stream != "sdr" || dvProfile != 0)
    return stream;
  if (transfer == 18)
    return "hlg";
  if (transfer == 16)
    return hdr10PlusNow ? "hdr10plus" : "hdr10";
  return stream;
}

// ---- the badges

//! "Dolby Vision, FEL", "Dolby Vision, P8.1", "Dolby Vision, P20.0", "HDR10+", "HDR10", "HLG", "SDR"
inline std::string VideoBadge(const std::string& hdrType,
                              bool hdr10plus,
                              int dvProfile,
                              int dvCompat,
                              const std::string& layers)
{
  if (hdrType == "dolbyvision")
  {
    std::string detail;
    if (dvProfile == 7)
    {
      if (layers == "FEL" || layers == "FELGAP")
        detail = "FEL";
      else if (layers == "MEL" || layers == "MELSKIP")
        detail = "MEL";
      else
        detail = "P7";
    }
    else if (dvProfile > 0)
    {
      detail = "P" + std::to_string(dvProfile);
      // (a second number of 0 is told where it says what the base layer is: 10.0 and 20.0, like 5)
      if ((dvProfile == 8 && dvCompat > 0) ||
          ((dvProfile == 10 || dvProfile == 20) && dvCompat >= 0))
        detail += "." + std::to_string(dvCompat);
    }
    return detail.empty() ? "Dolby Vision" : "Dolby Vision, " + detail;
  }
  if (hdrType == "hdr10plus" || (hdrType == "hdr10" && hdr10plus))
    return "HDR10+";
  if (hdrType == "hdr10")
    return "HDR10";
  if (hdrType == "hlg")
    return "HLG";
  return "SDR";
}

//! The name of the layout of so many channels, as the sound of a film is called
inline std::string ChannelsName(int channels)
{
  switch (channels)
  {
    case 1:
      return "1.0";
    case 2:
      return "2.0";
    case 3:
      return "2.1";
    case 4:
      return "4.0";
    case 5:
      return "5.0";
    case 6:
      return "5.1";
    case 7:
      return "6.1";
    case 8:
      return "7.1";
    default:
      return channels > 0 ? std::to_string(channels) + " ch" : "";
  }
}

/*!
 * \brief The bed of an object-based stream where it is a layout of speakers ("7.1.2", "5.1"), or
 *        empty where it is not: a program of dynamic objects has no bed but its LFE, which the
 *        audio presentation names "LFE" (KODI::AE::PRESENTATION::Bed::Name()), as most streams
 *        of Dolby Atmos have it
 */
inline std::string BedLayout(const std::string& bed)
{
  int main = 0, lfe = 0;
  if (std::sscanf(bed.c_str(), "%d.%d", &main, &lfe) < 2 || main <= 0)
    return "";
  return bed;
}

/*!
 * \brief "TrueHD Atmos 7.1.2", "DTS-HD MA 5.1", "Dolby Digital+ 5.1"
 * \param codec the codec of the stream as VideoPlayer.AudioCodec has it (truehd_atmos, ...)
 * \param bed the bed of an object-based stream (7.1.2), or empty; one that is no layout of
 *        speakers (BedLayout(): an LFE alone) says nothing, and the channels do
 * \param channels the channels of the stream, where it has no bed
 * \param decoded (Hades) the sound is decoded to PCM here, not passed through to the receiver
 *
 * Dolby Atmos is a bed or core of channels and objects that the receiver renders to its speakers,
 * its heights included: passed through, the badge says so ("DD+ Atmos 5.1 + objects": E-AC-3 with
 * Atmos names no bed, and its 5.1 are the channels of its core). Decoded here, FFmpeg decodes the
 * core alone, without the objects, and the badge says that too ("DD+ 5.1, no Atmos"), so that a
 * receiver of heights that shows none is explained.
 */
inline std::string AudioBadge(const std::string& codec,
                              const std::string& bed,
                              int channels,
                              bool decoded = false)
{
  // (Hades) Atmos decoded here: the channels of the core, without its objects
  const bool atmos = codec == "truehd_atmos" || codec == "eac3_ddp_atmos";
  if (atmos && decoded)
  {
    const std::string core = codec == "truehd_atmos" ? "TrueHD" : "DD+";
    const std::string layout = ChannelsName(channels);
    return (layout.empty() ? core : core + " " + layout) + ", no Atmos";
  }
  static const std::map<std::string, std::string> names{
      {"truehd_atmos", "TrueHD Atmos"}, {"truehd", "Dolby TrueHD"},
      {"eac3_ddp_atmos", "DD+ Atmos"},  {"eac3", "Dolby Digital+"},
      {"ac3", "Dolby Digital"},         {"dtshd_ma_x", "DTS:X"},
      {"dtshd_ma_x_imax", "DTS:X"},     {"dtshd_ma", "DTS-HD MA"},
      {"dtshd_hra", "DTS-HD HRA"},      {"dtshd", "DTS-HD"},
      {"dts", "DTS"},                   {"mlp", "MLP"},
      {"aac", "AAC"},                   {"flac", "FLAC"},
      {"opus", "Opus"},                 {"vorbis", "Vorbis"},
      {"mp3", "MP3"},                   {"alac", "ALAC"},
  };
  if (codec.empty())
    return "";
  std::string name;
  const auto it = names.find(codec);
  if (it != names.end())
    name = it->second;
  else if (codec.compare(0, 4, "pcm_") == 0 || codec == "pcm")
    name = "PCM";
  else
  {
    name = codec;
    for (auto& c : name)
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  const std::string bedLayout = BedLayout(bed);
  const std::string layout = !bedLayout.empty() ? bedLayout : ChannelsName(channels);
  const std::string badge = layout.empty() ? name : name + " " + layout;
  return atmos ? badge + " + objects" : badge;
}

// ---- the speakers

/*!
 * \brief The speakers that a layout lights, as ";FL;FR;FC;LFE;SL;SR;TFL;TFR;" (a semicolon at each
 *        end, so that a skin tests one name as ";FL;" and not as the end of another: a comma would
 *        be taken for the separator of the parameters of the condition that tests it)
 * \param channels the channel names of Kodi's audio engine, as Player.Process(audiochannels) has
 *        them ("FL,FR,FC,LFE,BL,BR"), in any separator
 * \param bed the bed of an object-based stream ("7.1.2"); where it is given it says what is lit
 *        (a bed of Dolby Atmos is not the channels of its core)
 */
inline std::string Speakers(const std::string& channels, const std::string& bed)
{
  std::set<std::string> lit;
  int main = 0, lfe = 0, top = 0;
  if (!bed.empty() && std::sscanf(bed.c_str(), "%d.%d.%d", &main, &lfe, &top) >= 2 && main > 0)
  {
    // the bed of Dolby Atmos: the front pair, the centre, the sides, the backs; the height
    // speakers in pairs from the front. Around the listener a bed has pairs (L/R, Ls/Rs, Lb/Rb,
    // Lw/Rw) and one single channel, the centre (ETSI TS 103 420 table 12): an odd number of
    // them has the centre, an even one has not (6 is L, R, Ls, Rs, Lb, Rb)
    if (main % 2 == 1)
      lit.insert("FC");
    if (main >= 2)
    {
      lit.insert("FL");
      lit.insert("FR");
    }
    if (main == 4)
    {
      lit.insert("BL");
      lit.insert("BR");
    }
    if (main >= 5)
    {
      lit.insert("SL");
      lit.insert("SR");
    }
    if (main >= 6)
    {
      lit.insert("BL");
      lit.insert("BR");
    }
    if (lfe > 0)
      lit.insert("LFE");
    if (top >= 2)
    {
      lit.insert("TFL");
      lit.insert("TFR");
    }
    if (top >= 4)
    {
      lit.insert("TBL");
      lit.insert("TBR");
    }
  }
  else
  {
    static const std::set<std::string> known{"FL",  "FR",  "FC",  "LFE", "BL",  "BR",  "FLOC",
                                             "FROC", "BC",  "SL",  "SR",  "TFL", "TFR", "TFC",
                                             "TC",  "TBL", "TBR", "TBC"};
    std::string token;
    const auto flush = [&]() {
      if (known.count(token))
        lit.insert(token);
      token.clear();
    };
    for (const char c : channels)
    {
      if (std::isalnum(static_cast<unsigned char>(c)))
        token += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      else
        flush();
    }
    flush();
  }
  if (lit.empty())
    return "";
  std::string out = ";";
  for (const auto& name : lit)
    out += name + ";";
  return out;
}

/*!
 * \brief The usual layout of a number of channels, in the names of Kodi's audio engine: the
 *        standard layout that CAEUtil::GuessChLayout() gives it (AE_CH_LAYOUT_1_0 to
 *        AE_CH_LAYOUT_7_1), without the warning that it writes to the log; empty for any other
 *        number. It is a guess: six channels may as well have their surrounds at the sides
 */
inline std::string UsualLayout(int channels)
{
  switch (channels)
  {
    case 1:
      return "FC";
    case 2:
      return "FL,FR";
    case 3:
      return "FL,FR,FC";
    case 4:
      return "FL,FR,BL,BR";
    case 5:
      return "FL,FR,FC,BL,BR";
    case 6:
      return "FL,FR,FC,LFE,BL,BR";
    case 7:
      return "FL,FR,FC,BL,BR,SL,SR";
    case 8:
      return "FL,FR,FC,LFE,BL,BR,SL,SR";
    default:
      return "";
  }
}

//! What the plane of the speakers shows
struct SpeakersShown
{
  std::string lit; //!< as Speakers() gives it; empty where nothing is known
  //! it is the usual layout of the stream's number of channels (UsualLayout()), not what the
  //! player said: the page says so
  bool fromCount = false;
};

/*!
 * \brief The speakers of the plane: what the player said of the stream (Speakers()); where that
 *        names none (nothing said yet, or "unknown", or what was said was cleared), the usual
 *        layout of the number of channels that its demuxer gives the stream, said as such
 * \param streamChannels the stream's number of channels (AudioStreamInfo::channels; 0 where it is
 *        not known)
 */
inline SpeakersShown SpeakersOrUsual(const std::string& channels,
                                     const std::string& bed,
                                     int streamChannels)
{
  SpeakersShown shown;
  shown.lit = Speakers(channels, bed);
  if (shown.lit.empty())
  {
    shown.lit = Speakers(UsualLayout(streamChannels), "");
    shown.fromCount = !shown.lit.empty();
  }
  return shown;
}

/*!
 * \brief Whether what the player told of its stream for the player information has been cleared
 *        since: the audio engine clears it whenever its own format changes
 *        (CDataCacheCore::ResetAudioCache(), from ActiveAE::Configure()), and the player then
 *        tells it again (CVideoPlayerAudio::KeepStreamInfo())
 * \param told the player has told it for this stream
 * \param channelsNow the layout that the data cache has now (CDataCacheCore::GetAudioChannels())
 */
inline bool StreamInfoCleared(bool told, const std::string& channelsNow)
{
  return told && channelsNow.empty();
}

// ---- what the picture says of its colour

//! The primaries of a picture by their number (ISO/IEC 23091-2, as FFmpeg's AVCOL_PRI_*)
inline std::string PrimariesText(int primaries)
{
  switch (primaries)
  {
    case 1:
      return "BT.709";
    case 4:
      return "BT.470 M";
    case 5:
      return "BT.601 (PAL)";
    case 6:
      return "BT.601 (NTSC)";
    case 7:
      return "SMPTE 240M";
    case 8:
      return "Film";
    case 9:
      return "BT.2020";
    case 10:
      return "XYZ";
    case 11:
      return "DCI-P3";
    case 12:
      return "P3-D65";
    case 22:
      return "EBU 3213";
    default:
      return "";
  }
}

//! The transfer function by its number (AVCOL_TRC_*)
inline std::string TransferText(int transfer)
{
  switch (transfer)
  {
    case 1:
    case 6:
    case 14:
    case 15:
      return "BT.709/BT.1886";
    case 4:
      return "gamma 2.2";
    case 5:
      return "gamma 2.8";
    case 7:
      return "SMPTE 240M";
    case 8:
      return "linear";
    case 13:
      return "sRGB";
    case 16:
      return "PQ";
    case 17:
      return "DCI gamma 2.6";
    case 18:
      return "HLG";
    default:
      return "";
  }
}

//! The matrix by its number (AVCOL_SPC_*)
inline std::string MatrixText(int matrix)
{
  switch (matrix)
  {
    case 0:
      return "RGB";
    case 1:
      return "BT.709";
    case 5:
    case 6:
      return "BT.601";
    case 7:
      return "SMPTE 240M";
    case 9:
      return "BT.2020 NCL";
    case 10:
      return "BT.2020 CL";
    case 14:
      return "ICtCp";
    default:
      return "";
  }
}

/*!
 * \brief The words of ColourText() in the language of the interface: Estuary's strings, with which
 *        the player information says its words in every skin ($ADDON[skin.estuary n]; the window
 *        system takes them so). English where none is given.
 */
struct ColourWords
{
  std::string notGiven{"not given"}; //!< Estuary #51834
  std::string assumed{"assumed"}; //!< Estuary #52007
  std::string fullRange{"full range"}; //!< Estuary #52008
  std::string limitedRange{"limited range"}; //!< Estuary #52009
  std::string linear{"linear"}; //!< Estuary #52010: the transfer function AVCOL_TRC_LINEAR
};

/*!
 * \brief "BT.2020, PQ, limited range": what the decoder gives the renderer
 * \param primariesAssumed the stream did not say its primaries and Kodi chose them by the size of
 *        the picture (DVDVideoCodecFFmpeg.cpp): then "(assumed)" follows them. A part that the
 *        stream does not give and Kodi does not choose is "not given".
 * \param words those words, the range and "linear" in the language of the interface (the names
 *        of the standards are the same in every language)
 */
inline std::string ColourText(int primaries,
                              int transfer,
                              bool fullRange,
                              bool primariesAssumed,
                              const ColourWords& words = {})
{
  const std::string p = PrimariesText(primaries);
  const std::string t = transfer == 8 ? words.linear : TransferText(transfer);
  std::string out =
      p.empty() ? words.notGiven : p + (primariesAssumed ? " (" + words.assumed + ")" : "");
  out += ", " + (t.empty() ? words.notGiven : t);
  out += ", " + (fullRange ? words.fullRange : words.limitedRange);
  return out;
}

/*!
 * \brief "1000 / 400 nits": the light levels MaxCLL / MaxFALL (of HDR static metadata, CTA-861.3, or of the
 *        level 6 of a Dolby Vision RPU), where 0 is not given: "none" where both are (the skin says "not given",
 *        Estuary #51834), and the word for the one that is ("1000 nits / not given")
 * \param notGiven that word in the language of the interface (English by default)
 */
inline std::string LightLevelsText(unsigned int maxCll,
                                   unsigned int maxFall,
                                   const std::string& notGiven = "not given")
{
  if (!maxCll && !maxFall)
    return "none";
  if (maxCll && maxFall)
    return std::to_string(maxCll) + " / " + std::to_string(maxFall) + " nits";
  const auto part = [&notGiven](unsigned int nits)
  { return nits ? std::to_string(nits) + " nits" : notGiven; };
  return part(maxCll) + " / " + part(maxFall);
}

/*!
 * \brief The colour of the film, as the player information says it (hades.video.color and
 *        hades.video.matrix, and hades.video.colorkind for the skin's own words)
 *
 * What the video says of itself (ColourText(), MatrixText(): CWinSystemGbm::SourceColour, of the
 * picture of the video, also where it is converted for the output). A Dolby Vision stream whose
 * base layer is no picture by itself (profile 5, and 10.0: DVBRIDGE::BaseLayerIsNoPicture()) is
 * coded in IPT-PQ-c2, which the tags of its pictures do not say (they say nothing, and Kodi takes
 * primaries by the size of the picture): it is named so, with no matrix, which IPT-PQ-c2 has of its
 * own. Nothing while no colour is known (no video plays).
 */
struct FilmColour
{
  std::string colour; //!< hades.video.color
  std::string matrix; //!< hades.video.matrix
  std::string kind; //!< hades.video.colorkind: "iptpqc2", or empty
};

inline FilmColour FilmColourOf(const std::string& colour,
                               const std::string& matrix,
                               bool baseIsNoPicture)
{
  if (baseIsNoPicture && !colour.empty())
    return {"IPT-PQ-c2 (Dolby Vision)", "", "iptpqc2"};
  return {colour, matrix, ""};
}

/*!
 * \brief The name of the primaries that CIE xy coordinates are (red, green, blue), where they are
 *        those of BT.709, P3-D65 or BT.2020 within 0.003; "custom" for others
 */
inline std::string PrimariesName(double rx, double ry, double gx, double gy, double bx, double by)
{
  struct Set
  {
    const char* name;
    double v[6];
  };
  static const Set sets[] = {
      {"BT.709", {0.640, 0.330, 0.300, 0.600, 0.150, 0.060}},
      {"P3-D65", {0.680, 0.320, 0.265, 0.690, 0.150, 0.060}},
      {"BT.2020", {0.708, 0.292, 0.170, 0.797, 0.131, 0.046}},
  };
  const double given[6] = {rx, ry, gx, gy, bx, by};
  for (const auto& set : sets)
  {
    bool same = true;
    for (int i = 0; i < 6; ++i)
      same = same && std::fabs(set.v[i] - given[i]) <= 0.003;
    if (same)
      return set.name;
  }
  return "custom";
}

/*!
 * \brief "3840x1606 (2.39:1)": the part of a picture that is not bars, from the offsets of the
 *        level 5 block of its RPU (pixels of the picture, as the RPU gives them); empty where they
 *        do not fit the picture
 */
inline std::string PictureArea(int width, int height, int left, int right, int top, int bottom)
{
  if (width <= 0 || height <= 0 || left < 0 || right < 0 || top < 0 || bottom < 0)
    return "";
  const int w = width - left - right;
  const int h = height - top - bottom;
  if (w <= 0 || h <= 0)
    return "";
  char text[64];
  std::snprintf(text, sizeof(text), "%dx%d (%.2f:1)", w, h,
                static_cast<double>(w) / static_cast<double>(h));
  return text;
}

// ---- the levels of the Dolby Vision metadata

//! The levels that a stream can carry, in the order of the table
inline const std::vector<int>& MetadataLevels()
{
  static const std::vector<int> levels{1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 254, 255};
  return levels;
}

/*!
 * \brief How a Dolby Vision picture goes out, for the levels of its metadata that Hades acts on
 *        (LevelUsed())
 */
enum class LevelPath
{
  NONE, //!< not drawn by Hades
  NATIVE, //!< native output, Standard: the display maps the picture
  LOW_LATENCY, //!< native output as Low-Latency: Hades maps the picture to the display
  LOW_LATENCY_HLG, //!< ... a picture of HLG sent so, which has nothing to map
  AS_MASTERED, //!< rebuilt and sent as HDR10 as it was mastered: the display maps it
  MAPPED_HDR10, //!< rebuilt and sent as HDR10, mapped to the display by Hades
  MAPPED_SDR, //!< rebuilt and mapped to SDR by Hades
};

/*!
 * \brief Whether Hades reads the values of a level and acts on them, and does not only carry its
 *        bytes. Read from the code (dvbridge_metadata.h, dvbridge_placebo.c, dvbridge_render.c):
 *        native output: L1 (checked, clamped), L5 (the active area, remade from what is drawn
 *        over the bars);
 *        Low-Latency, and a picture rebuilt and mapped (to the display or to SDR): L1 with the
 *        offsets of L3, which guide the mapping (map_to_display(): not for a picture of HLG,
 *        which has nothing to map), and L5 in Low-Latency (the bars);
 *        a picture rebuilt as HDR10: L6, the static values of its InfoFrame (as mastered; mapped,
 *        the black of the source);
 *        L2 where the trims are on, wherever the picture is not sent as mastered: sent to the
 *        display (native output), or its trim pass applied where Hades maps the picture
 *        (dvbridge_trims.h).
 *        The others (L3, L4, L8, L9, L10, L11, L254 for native output) go to the display as they
 *        are in the RPU, converted for the tunnel; L255 is the encoder's own data.
 * \param trims the trims are on for this way out: sent to the display (native output,
 *        videoscreen.hadesdvnotrims off), or their trim pass drawn where Hades maps the picture
 *        (dvbridge_hdr10_mapping::trims: videoscreen.hadesdvtrimpasshdr, or videoscreen.hadesdvtrimpass
 *        for SDR, on, and not left out)
 */
inline bool LevelUsed(int level, LevelPath path, bool trims)
{
  if (level == 2)
    return trims && path != LevelPath::NONE && path != LevelPath::AS_MASTERED;
  switch (path)
  {
    case LevelPath::NATIVE:
      return level == 1 || level == 5;
    case LevelPath::LOW_LATENCY:
      return level == 1 || level == 3 || level == 5;
    case LevelPath::LOW_LATENCY_HLG:
      return level == 5;
    case LevelPath::AS_MASTERED:
      return level == 6;
    case LevelPath::MAPPED_HDR10:
      return level == 1 || level == 3 || level == 6;
    case LevelPath::MAPPED_SDR:
      return level == 1 || level == 3;
    case LevelPath::NONE:
      return false;
  }
  return false;
}

/*!
 * \brief The table of the levels as four lines of text of a monospaced font (the header and three
 *        rows), a column of five characters for each level, "+" where it holds and "-" where it
 *        does not
 * \param file the levels of the extension blocks of the RPU
 * \param sent the levels of the blocks that the display is sent; sentKnown false where that is not
 *        known (nothing is shown as sent then)
 * \param path how the picture goes out, and trims whether the trims are on for it (LevelUsed())
 * \return {header, file, used, sent}
 */
inline std::vector<std::string> LevelTable(const std::vector<int>& file,
                                           const std::vector<int>& sent,
                                           bool sentKnown,
                                           LevelPath path,
                                           bool trims)
{
  std::string head, in, used, out;
  for (const int level : MetadataLevels())
  {
    const std::string name = "L" + std::to_string(level);
    const auto cell = [](const std::string& text) {
      return text + std::string(text.size() < 5 ? 5 - text.size() : 0, ' ');
    };
    const bool inFile = std::find(file.begin(), file.end(), level) != file.end();
    const bool inSent = sentKnown && std::find(sent.begin(), sent.end(), level) != sent.end();
    head += cell(name);
    in += cell(inFile ? "+" : "-");
    used += cell(inFile && LevelUsed(level, path, trims) ? "+" : "-");
    out += cell(inSent ? "+" : "-");
  }
  return {head, in, used, out};
}

/*!
 * \brief The cells of a row of LevelTable(), one per level of MetadataLevels(): "L1", "+", "-"...
 *        (its columns of five characters, without their spaces), for a page that draws each in a
 *        column of its own
 */
inline std::vector<std::string> LevelCells(const std::string& row)
{
  std::vector<std::string> cells;
  for (size_t i = 0; i < MetadataLevels().size(); ++i)
  {
    std::string cell = i * 5 < row.size() ? row.substr(i * 5, 5) : std::string();
    cell.erase(cell.find_last_not_of(' ') + 1);
    cells.push_back(cell);
  }
  return cells;
}

// ---- the values that just changed

/*!
 * \brief Which published values changed a moment ago, for the page to show them lit
 *
 * A value that goes from one to another (not from nothing, which is the page opening, and not to
 * nothing) is lit from the publication that shows it for `hold`. The page is published twice a
 * second, so a value is lit and put out on those beats: with a hold of 750 ms it is lit for
 * 1000 ms, the first beat at or after the hold. A value that changes again while it is lit stays
 * lit.
 */
class CChangeFlash
{
public:
  using Clock = std::chrono::steady_clock;
  //! Told when a key is lit (true) or put out (false)
  using Sink = std::function<void(const std::string& key, bool lit)>;

  explicit CChangeFlash(std::chrono::milliseconds hold = std::chrono::milliseconds(750))
    : m_hold(hold)
  {
  }

  //! A key is published with this value; it was published with the other one before
  void Observe(const std::string& key,
               const std::string& before,
               const std::string& now,
               Clock::time_point at)
  {
    if (before.empty() || now.empty() || before == now)
      return;
    m_entries[key].until = at + m_hold;
  }

  //! Lights what changed since the last call and puts out what has been lit for the hold
  void Update(Clock::time_point at, const Sink& sink)
  {
    for (auto it = m_entries.begin(); it != m_entries.end();)
    {
      Entry& entry = it->second;
      const bool should = at < entry.until;
      if (should && !entry.lit)
      {
        entry.lit = true;
        sink(it->first, true);
      }
      else if (!should && entry.lit)
      {
        sink(it->first, false);
        it = m_entries.erase(it);
        continue;
      }
      else if (!should)
      {
        it = m_entries.erase(it);
        continue;
      }
      ++it;
    }
  }

  //! Puts everything out (the page closes)
  void Clear(const Sink& sink)
  {
    for (const auto& [key, entry] : m_entries)
      if (entry.lit)
        sink(key, false);
    m_entries.clear();
  }

  size_t Size() const { return m_entries.size(); }

private:
  struct Entry
  {
    Clock::time_point until{};
    bool lit = false;
  };
  std::chrono::milliseconds m_hold;
  std::map<std::string, Entry> m_entries;
};

} // namespace PLAYERINFO
} // namespace UTILS
} // namespace KODI
