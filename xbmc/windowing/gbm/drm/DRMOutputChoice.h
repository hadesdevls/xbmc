/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Which output Kodi shows itself on
 *
 * Kodi drives one output of one graphics device. Of the outputs of a device it used to take
 * the one named in the settings, or else the first that is connected; and of several devices,
 * the first that had any such output, without a look at the others. A PC with a display on
 * each of two graphics cards, or a laptop whose own panel hangs from the integrated graphics
 * and whose HDMI socket from the other card, then showed Kodi wherever the first device had
 * a display: on the panel of the laptop, with the TV connected.
 *
 * The outputs are ranked here instead, those of every device alike, and the best one is
 * used: the one named in the settings; then an HDMI output whose display takes Dolby Vision
 * Standard (two cables to one TV, an input set up for games and another for films), then any
 * HDMI output, where the TV normally is; then any other output; and last the panel of the
 * machine itself and a head-mounted display. Of outputs that rank the same the first one is
 * taken, in the order of the devices and, within a device, of its driver: with one device, or
 * with one display, nothing changes.
 *
 * Only what is decided is here, with nothing of DRM in it, so that it can be tested by itself.
 */
struct DRMOutput
{
  std::string name; //!< as Kodi names it: "HDMI-A-1"
  std::string type; //!< "HDMI-A", "DP", "eDP"...
  //! what tells its device from the others: the driver ("i915", "amdgpu", "nvidia-drm"), with
  //! the place of the device on its bus when two devices have the same driver
  std::string device;
  bool connected{false};
  //! connected and driven already: Kodi takes over an output that is on (CDRMUtils::FindCrtc)
  bool usable{false};
  bool nonDesktop{false}; //!< a head-mounted display
  bool dolbyVision{false}; //!< its display says that it takes Dolby Vision Standard
  //! the name that its display gives itself in its EDID (EdidDisplayName()): what the settings
  //! show it by; empty when it gives none, or nothing of it was read
  std::string model;
  //! (Hades) a sum of the EDID of its display (EdidSum()): what tells that display from another
  //! one; empty when nothing of it was read
  std::string edid;

  bool operator==(const DRMOutput&) const = default;
};

inline constexpr int OUTPUT_RANK_NONE = 0; //!< cannot be used
inline constexpr int OUTPUT_RANK_OWN_PANEL = 1;
inline constexpr int OUTPUT_RANK_OTHER = 2;
inline constexpr int OUTPUT_RANK_HDMI = 3;
inline constexpr int OUTPUT_RANK_HDMI_DOLBY_VISION = 4;
inline constexpr int OUTPUT_RANK_ASKED = 5;

/*!
 * \brief The name of an output with its device: "HDMI-A-1 (nvidia-drm)"
 *
 * Two devices can each have an output of the same name.
 */
inline std::string QualifiedOutputName(const DRMOutput& output)
{
  return output.name + " (" + output.device + ")";
}

/*!
 * \brief Whether an output is the one named in the settings, by its name or by its name with
 * its device. "Default", which asks for none, is the name of no output.
 */
inline bool IsAskedOutput(const DRMOutput& output, const std::string& asked)
{
  return asked == output.name || (!output.device.empty() && asked == QualifiedOutputName(output));
}

inline int RankOutput(const DRMOutput& output, const std::string& asked)
{
  if (!output.usable)
    return OUTPUT_RANK_NONE;
  if (IsAskedOutput(output, asked))
    return OUTPUT_RANK_ASKED;
  if (output.nonDesktop || output.type == "eDP" || output.type == "LVDS" ||
      output.type == "DSI" || output.type == "DPI")
    return OUTPUT_RANK_OWN_PANEL;
  if (output.type == "HDMI-A")
    return output.dolbyVision ? OUTPUT_RANK_HDMI_DOLBY_VISION : OUTPUT_RANK_HDMI;
  return OUTPUT_RANK_OTHER;
}

/*!
 * \brief The output to use of those of one device: the first of those of the highest rank
 * \return its index, or -1 when none of them can be used
 */
inline int BestOutput(const std::vector<DRMOutput>& outputs, const std::string& asked)
{
  int best = -1;
  int bestRank = OUTPUT_RANK_NONE;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    const int rank = RankOutput(outputs[i], asked);
    if (rank > bestRank)
    {
      bestRank = rank;
      best = static_cast<int>(i);
    }
  }
  return best;
}

/*!
 * \brief The device to use: the first of those whose best output ranks highest
 * \param devices the outputs of each device, in the order of the devices; those of a device
 * that Kodi cannot drive are left out by the caller
 * \return its index, or -1 when no device has an output that can be used
 */
inline int BestDevice(const std::vector<std::vector<DRMOutput>>& devices, const std::string& asked)
{
  int best = -1;
  int bestRank = OUTPUT_RANK_NONE;
  for (std::size_t i = 0; i < devices.size(); ++i)
  {
    const int output = BestOutput(devices[i], asked);
    const int rank = output < 0 ? OUTPUT_RANK_NONE : RankOutput(devices[i][output], asked);
    if (rank > bestRank)
    {
      bestRank = rank;
      best = static_cast<int>(i);
    }
  }
  return best;
}

/*!
 * \brief Whether a display is connected to an output that nothing drives
 *
 * The kernel's console drives the displays of one device only. Those of another are connected
 * and off until that device is closed by its last user, which makes the kernel turn them on:
 * the caller, who has just opened and closed every device to look at it, looks once more.
 */
inline bool AnyOutputOff(const std::vector<std::vector<DRMOutput>>& devices)
{
  for (const auto& outputs : devices)
  {
    for (const DRMOutput& output : outputs)
    {
      if (output.connected && !output.usable)
        return true;
    }
  }
  return false;
}

/*!
 * \brief Where Kodi shows itself with the output that the settings name now, against where it is
 */
struct DRMMove
{
  enum class Kind
  {
    STAY, //!< on the output in use; also where no output would be used
    HERE, //!< on another output of the device in use
    ELSEWHERE, //!< on an output of another device
  };
  Kind kind{Kind::STAY};
  int device{-1}; //!< the device of that output (HERE, ELSEWHERE)
  int output{-1}; //!< ... and the output, among the outputs of that device
};

/*!
 * \brief Where Kodi would show itself, were it started now (Hades: what a change of the Monitor
 *        setting does, CWinSystemGbm::ChangeScreen())
 * \param devices the outputs of each device, in the order of the devices
 * \param device the device in use, and \param output its output in use
 * \param asked the output that the settings name now
 *
 * At a start every display that is connected is on (see AnyOutputOff()), also one that Kodi
 * itself turned off since it started: a connected output counts as one that can be used.
 */
inline DRMMove MoveFor(std::vector<std::vector<DRMOutput>> devices,
                       int device,
                       int output,
                       const std::string& asked)
{
  for (auto& outputs : devices)
  {
    for (DRMOutput& one : outputs)
      one.usable = one.connected;
  }

  DRMMove move;
  const int best = BestDevice(devices, asked);
  if (best < 0)
    return move;

  const int chosen = BestOutput(devices[best], asked);
  if (best == device && chosen == output)
    return move;

  move.kind = best == device ? DRMMove::Kind::HERE : DRMMove::Kind::ELSEWHERE;
  move.device = best;
  move.output = chosen;
  return move;
}

/*!
 * \brief Whether Kodi would show itself on another output when it is started again (MoveFor())
 */
inline bool WouldChooseAnother(const std::vector<std::vector<DRMOutput>>& devices,
                               int device,
                               int output,
                               const std::string& asked)
{
  return MoveFor(devices, device, output, asked).kind != DRMMove::Kind::STAY;
}

/*!
 * \brief The CRTC that an output of the device in use is driven by when Kodi moves to it while
 *        it runs
 * \param possible the CRTCs that the encoders of that output can drive, by the index of each
 *        CRTC (the bits of possible_crtcs)
 * \param current the index of the CRTC in use
 * \param count how many CRTCs the device has
 * \param active the CRTCs that are on now, by their index: those that feed a display (the
 *        console's, in the first seconds after Kodi starts)
 * \return current, where that output can be driven by it: what shows Kodi stays as it is then
 *         (its plane, which is often of one CRTC only); else the first of the others that can and
 *         is off; else the first of the others that can, whose display the commit of the move
 *         takes off it (CDRMAtomic: every output on the CRTC of the move but its own leaves it);
 *         -1 when none can. The commit turns current off.
 */
inline int MoveCrtc(uint32_t possible, int current, int count, uint32_t active = 0)
{
  const auto in = [](uint32_t mask, int index)
  { return index >= 0 && index < 32 && (mask & (uint32_t{1} << index)) != 0; };
  if (current < count && in(possible, current))
    return current;
  for (int index = 0; index < count; ++index)
  {
    if (in(possible, index) && !in(active, index))
      return index;
  }
  for (int index = 0; index < count; ++index)
  {
    if (in(possible, index))
      return index;
  }
  return -1;
}

/*!
 * \brief The outputs of every graphics device at one moment (CDRMUtils::LookAtOutputs())
 */
struct DRMLook
{
  std::vector<std::string> nodes; //!< the node of each device: "/dev/dri/card0"
  //! the outputs of each; none for a device that Kodi cannot show itself with
  std::vector<std::vector<DRMOutput>> outputs;
  //! whether each device could be asked this time: one that could not be opened, or whose
  //! outputs could not be read, tells nothing of what is connected to it
  std::vector<bool> read;

  bool Empty() const { return nodes.empty(); }
};

/*!
 * \brief Whether two looks are at the same devices, in the same order: only then can what the
 * one found be compared with what the other found
 */
inline bool SameDevices(const DRMLook& a, const DRMLook& b)
{
  return !a.Empty() && a.nodes == b.nodes && a.outputs.size() == a.nodes.size() &&
         b.outputs.size() == b.nodes.size() && a.read.size() == a.nodes.size() &&
         b.read.size() == b.nodes.size();
}

/*!
 * \brief A look, with what was last known of the devices that could not be asked this time
 * \param before the look before, at the same devices (else \p now is given as it is)
 *
 * A device that could not be asked has no outputs in the look: taken as it is, everything
 * connected to it would be new the next time it can be asked.
 */
inline DRMLook KeepWhatWasNotRead(const DRMLook& before, DRMLook now)
{
  if (!SameDevices(before, now))
    return now;

  for (std::size_t i = 0; i < now.nodes.size(); ++i)
  {
    if (!now.read[i])
    {
      now.outputs[i] = before.outputs[i];
      now.read[i] = before.read[i];
    }
  }
  return now;
}

/*!
 * \brief The output in use, with its device named as a look names it
 * \param look a look at the devices
 * \param node the node of the device in use
 *
 * What tells a device from the others in a name depends on the other devices (DeviceNames()),
 * and the device in use is not always opened as one of several (see CDRMUtils::OpenDrm()): its
 * output is found by the node of its device, and takes the name that the look gives the device.
 */
inline DRMOutput LabelInUse(const DRMLook& look, const std::string& node, DRMOutput inUse)
{
  for (std::size_t i = 0; i < look.nodes.size() && i < look.outputs.size(); ++i)
  {
    if (look.nodes[i] != node)
      continue;
    for (const DRMOutput& output : look.outputs[i])
    {
      if (output.name == inUse.name)
        inUse.device = output.device;
    }
  }
  return inUse;
}

/*!
 * \brief The highest rank that an output other than the one in use can have
 * \param inUse the output that Kodi shows itself on
 * \param asked the output that the settings name now
 *
 * The rank of the one named in the settings, when that is another output than the one in use;
 * else that of an HDMI output whose display takes Dolby Vision Standard.
 */
inline int BestRankOfAnother(const DRMOutput& inUse, const std::string& asked)
{
  if (asked.empty() || asked == "Default" || IsAskedOutput(inUse, asked))
    return OUTPUT_RANK_HDMI_DOLBY_VISION;
  return OUTPUT_RANK_ASKED;
}

/*!
 * \brief Whether a display that is connected later could be a reason to move
 * \param inUse the output that Kodi shows itself on; one without a name when it shows itself
 * on none
 *
 * Not where the output in use ranks as high as another one can: an HDMI output whose display
 * takes Dolby Vision, or the output named in the settings. Nothing has to be looked at then.
 */
inline bool CanDoBetter(const DRMOutput& inUse, const std::string& asked)
{
  if (inUse.name.empty())
    return true;

  // (it is the output in use, whatever it reports of itself)
  DRMOutput used = inUse;
  used.usable = true;
  return RankOutput(used, asked) < BestRankOfAnother(inUse, asked);
}

/*!
 * \brief A display that was connected since the outputs were last looked at, and that Kodi
 * would show itself on rather than where it is
 * \param before the outputs as they were, and \param now as they are: looks at the same
 * devices (SameDevices(); else there is nothing to compare, and nothing is told)
 * \param inUse the output that Kodi shows itself on, named as the looks name it (LabelInUse());
 * one without a name when it shows itself on none
 * \param asked the output that the settings name now
 * \param declined the outputs (QualifiedOutputName()) for which the user said to stay
 * \return the output, as it will be once Kodi has started again (see WouldChooseAnother());
 * one without a name when there is none
 *
 * Only a display that was not there before, and only on an output that ranks above the one in
 * use. A display that was there when Kodi started and was not chosen is never a reason to move;
 * nor is one of the same rank as the output in use, whichever of the two comes first in the
 * order of the devices; nor is what happens to the output in use itself; nor is anything on a
 * device that could not be asked one of the two times. So a start of Kodi that follows this
 * cannot lead back here: by then the display is one that was there at the start.
 */
inline DRMOutput BetterNewOutput(const DRMLook& before,
                                 const DRMLook& now,
                                 const DRMOutput& inUse,
                                 const std::string& asked,
                                 const std::vector<std::string>& declined)
{
  DRMOutput best;
  if (!SameDevices(before, now))
    return best;

  int bestRank = OUTPUT_RANK_NONE;
  if (!inUse.name.empty())
  {
    // (it is the output in use, whatever it reports of itself)
    DRMOutput used = inUse;
    used.usable = true;
    bestRank = RankOutput(used, asked);
  }

  for (std::size_t i = 0; i < now.outputs.size(); ++i)
  {
    if (!before.read[i] || !now.read[i])
      continue;

    for (DRMOutput output : now.outputs[i])
    {
      if (!output.connected)
        continue;

      if (!inUse.name.empty() && QualifiedOutputName(output) == QualifiedOutputName(inUse))
        continue;

      if (std::ranges::any_of(before.outputs[i], [&output](const DRMOutput& old)
                              { return old.connected && old.name == output.name; }))
        continue;

      if (std::ranges::find(declined, QualifiedOutputName(output)) != declined.end())
        continue;

      output.usable = true;
      const int rank = RankOutput(output, asked);
      if (rank > bestRank)
      {
        bestRank = rank;
        best = output;
      }
    }
  }
  return best;
}

/*!
 * \brief How Kodi takes a display that the display watch offers (CDRMDisplayWatch)
 */
enum class DRMTake
{
  //! it moves there while it runs (CWinSystemGbm::MoveOutputTo(), as a change of the Monitor
  //! setting moves it), and is started again only where that cannot be done
  LIVE,
  RESTART, //!< a start of Kodi takes it
};

/*!
 * \brief Whether a display that the display watch offers is taken while Kodi runs, or by a start
 *        of Kodi
 * \param look the look at the outputs of every device in which the display is new
 * \param node the node of the device in use
 * \param inUse the output that Kodi shows itself on, named as the look names it (LabelInUse());
 *        one without a name when it shows itself on none
 * \param offered the display that is offered (BetterNewOutput() of that look)
 * \param asked the output that the settings name now
 * \param[out] why what keeps it from being taken while Kodi runs, for the log; nullptr for LIVE
 *
 * Only where it ends as a start would end it: on an output of the device in use (what Kodi draws
 * with lives in that device: its EGL display and OpenGL context, the buffers of its window, every
 * texture of the interface, the decoders that hand it their pictures; none of it can be made anew
 * on another device while Kodi runs), and where a start would take that very output (MoveFor(),
 * with every display that is connected counting as one that can be used). Kodi on no output has
 * no CRTC and no plane to move: a start takes the display then.
 */
inline DRMTake HowToTake(const DRMLook& look,
                         const std::string& node,
                         const DRMOutput& inUse,
                         const DRMOutput& offered,
                         const std::string& asked,
                         const char*& why)
{
  why = nullptr;
  if (inUse.name.empty())
  {
    why = "Kodi shows itself on no output, and has none to move from";
    return DRMTake::RESTART;
  }

  // The device in use, the output in use and the one offered, in the look
  int device = -1;
  for (std::size_t i = 0; i < look.nodes.size() && i < look.outputs.size(); ++i)
  {
    if (look.nodes[i] == node)
      device = static_cast<int>(i);
  }
  if (device < 0 || static_cast<std::size_t>(device) >= look.read.size() || !look.read[device])
  {
    why = "the graphics device in use is not in the look at the outputs";
    return DRMTake::RESTART;
  }
  const std::vector<DRMOutput>& own = look.outputs[device];
  int current = -1;
  int target = -1;
  for (std::size_t i = 0; i < own.size(); ++i)
  {
    if (own[i].name == inUse.name)
      current = static_cast<int>(i);
    if (QualifiedOutputName(own[i]) == QualifiedOutputName(offered))
      target = static_cast<int>(i);
  }
  if (current < 0)
  {
    why = "the output in use is not in the look at the outputs";
    return DRMTake::RESTART;
  }
  if (target < 0)
  {
    why = "the display is on another graphics device, whose output only a start of Kodi takes";
    return DRMTake::RESTART;
  }
  if (!own[target].connected)
  {
    why = "nothing is connected to the output any more";
    return DRMTake::RESTART;
  }

  // Where a start would take Kodi now: that output, and none other
  const DRMMove move = MoveFor(look.outputs, device, current, asked);
  if (move.kind != DRMMove::Kind::HERE || move.device != device || move.output != target)
  {
    why = move.kind == DRMMove::Kind::ELSEWHERE ? "a start would take an output of another device"
          : move.kind == DRMMove::Kind::STAY    ? "a start would leave Kodi on the output in use"
                                                : "a start would take another output of the device";
    return DRMTake::RESTART;
  }
  return DRMTake::LIVE;
}

/*!
 * \brief What came of a move to a display while Kodi runs (CWinSystemGbm::MoveForDisplayWatch())
 */
enum class DRMLiveMove
{
  MOVED, //!< Kodi shows itself there now
  NOT_NOW, //!< it was not tried: Kodi cannot move now (its display sleeps, a video plays...)
  REFUSED, //!< the driver would not take it, or did not: Kodi is on the output it was on
  LOST, //!< neither the move nor the way back was taken
};

/*!
 * \brief Whether Kodi is started again to take the display, after a move while it runs was tried
 *        or not (HowToTake())
 *
 * The start is what Kodi always did, and it takes the display whatever happened here: Kodi moves
 * where it was to move, in one way or the other. Only a move that was made spares it.
 */
inline bool RestartAfterLiveMove(DRMTake take, DRMLiveMove result)
{
  return take != DRMTake::LIVE || result != DRMLiveMove::MOVED;
}

/*!
 * \brief Forgets the outputs for which the user said to stay and whose display has gone since
 *
 * Staying is said of the display that was offered. One that is unplugged and plugged in again
 * is plugged in on purpose, and is offered again.
 */
inline void ForgetGone(std::vector<std::string>& declined, const DRMLook& now)
{
  std::erase_if(declined, [&now](const std::string& name)
  {
    for (std::size_t i = 0; i < now.outputs.size() && i < now.read.size(); ++i)
    {
      if (!now.read[i])
        continue;
      for (const DRMOutput& output : now.outputs[i])
      {
        if (!output.connected && QualifiedOutputName(output) == name)
          return true;
      }
    }
    return false;
  });
}

/*!
 * \brief A look in which the display of one output counts as not seen yet
 * \param output that output, as the look names it (QualifiedOutputName())
 *
 * For a display that was offered and of which nothing came: at the next look it is new again
 * when it is still there, and only then is it offered again. The other displays of the look
 * stay seen: one that was settled is not offered again because another one waits.
 */
inline DRMLook AsNotSeen(DRMLook look, const DRMOutput& output)
{
  for (auto& outputs : look.outputs)
  {
    for (DRMOutput& one : outputs)
    {
      if (QualifiedOutputName(one) == QualifiedOutputName(output))
      {
        one.connected = false;
        one.usable = false;
      }
    }
  }
  return look;
}

/*!
 * \brief What came back from the question whether to move to a display
 */
enum class DRMAnswer
{
  NONE, //!< no answer to the question: nobody is taken to have said anything
  STAY,
  MOVE,
  NOBODY, //!< the question was shown for all of its time and nobody answered
};

/*!
 * \brief Reads what came back from the question
 * \param closedOnce its dialog was closed once, and only once, since the question was put
 * \param ownTexts the dialog showed the question when it closed (it is one dialog for all of
 * Kodi, and another caller can write its own question over one that is open)
 * \param tooSoon it closed sooner than a person answers
 * \param yes the button that moves was pressed
 * \param no the button that stays was pressed, or the user went back
 * \param timedOut the dialog closed itself when its time ran out
 *
 * Only what the user did is an answer. A dialog that something else closed (what closes every
 * dialog, a skin that is loaded again) was answered by nobody, and is not taken for "stay".
 */
inline DRMAnswer ReadAnswer(
    bool closedOnce, bool ownTexts, bool tooSoon, bool yes, bool no, bool timedOut)
{
  if (!closedOnce || !ownTexts || tooSoon)
    return DRMAnswer::NONE;
  if (yes)
    return DRMAnswer::MOVE;
  if (no)
    return DRMAnswer::STAY;
  return timedOut ? DRMAnswer::NOBODY : DRMAnswer::NONE;
}

/*!
 * \brief What is done when nobody answered the question
 */
enum class DRMUnasked
{
  MOVE, //!< Kodi is started again without anyone having said so
  LATER, //!< not now: the display is offered again later
  SPENT, //!< not any more: Kodi stays
};

/*!
 * \param saidItWould the question said that Kodi would move by itself (it could, when it was
 * put: nothing played, and Kodi may be started again unasked)
 * \param mayStill Kodi may still be started again unasked for this output
 * \param busy something plays, a dialog waits for the user, or Kodi does what it would not be
 * turned off under (a library that is being updated, a recording), now
 * \param late the question came back long after its time: it sat under another dialog, which
 * the user was busy with
 */
inline DRMUnasked WhenNobodyAnswers(bool saidItWould, bool mayStill, bool busy, bool late)
{
  if (!mayStill)
    return DRMUnasked::SPENT;
  if (!saidItWould || busy || late)
    return DRMUnasked::LATER;
  return DRMUnasked::MOVE;
}

/*!
 * \brief How long to wait before the outputs are looked at again after looks that failed
 * \param failed how many have failed in a row (1 or more)
 * \return seconds: 10, then twice as long each time, up to 300
 */
inline unsigned int LookAgainSeconds(unsigned int failed)
{
  const unsigned int doubled = failed > 0 ? failed - 1 : 0;
  const unsigned int seconds = 10u << (doubled < 5 ? doubled : 5);
  return seconds < 300 ? seconds : 300;
}

/*!
 * \brief The outputs for a TV or a monitor that have nothing connected, when none of them has
 * \return their names, each with its device where two of them have the same name; empty when
 * a display is connected to one of them, or when there is no such output
 *
 * For a machine that shows Kodi on its own panel: whether that is because nothing else is seen.
 * The panel of the machine itself, a head-mounted display and outputs that are not sockets
 * (writeback, virtual) are not outputs for a TV.
 */
inline std::vector<std::string> EmptyDisplayOutputs(
    const std::vector<std::vector<DRMOutput>>& devices)
{
  const auto forDisplay = [](const DRMOutput& output)
  {
    return !output.nonDesktop &&
           (output.type == "HDMI-A" || output.type == "HDMI-B" || output.type == "DP" ||
            output.type == "DVI-I" || output.type == "DVI-D" || output.type == "DVI-A" ||
            output.type == "VGA");
  };

  std::vector<std::string> names;
  for (std::size_t i = 0; i < devices.size(); ++i)
  {
    for (const DRMOutput& output : devices[i])
    {
      if (!forDisplay(output))
        continue;
      if (output.connected)
        return {};

      bool shared = false;
      for (std::size_t j = 0; j < devices.size() && !shared; ++j)
      {
        if (j == i)
          continue;
        for (const DRMOutput& other : devices[j])
          shared = shared || (forDisplay(other) && other.name == output.name);
      }
      names.emplace_back(shared ? QualifiedOutputName(output) : output.name);
    }
  }
  return names;
}

/*!
 * \brief What tells each device from the others: its driver, and where two of them have the
 * same driver, the driver and the place of the device (its address on the bus)
 * \param drivers the driver of each device
 * \param places the place of each device
 */
inline std::vector<std::string> DeviceNames(const std::vector<std::string>& drivers,
                                            const std::vector<std::string>& places)
{
  std::vector<std::string> names;
  for (std::size_t i = 0; i < drivers.size(); ++i)
  {
    bool shared = false;
    for (std::size_t j = 0; j < drivers.size(); ++j)
      shared = shared || (j != i && drivers[j] == drivers[i]);
    names.emplace_back(shared && i < places.size() && !places[i].empty()
                           ? drivers[i] + " " + places[i]
                           : drivers[i]);
  }
  return names;
}

/*!
 * \brief The names under which the connected outputs of all the devices are offered in the
 * settings: the name of each and, where another device has a connected output of that name
 * too, the name with its device
 */
inline std::vector<std::string> OfferedOutputNames(
    const std::vector<std::vector<DRMOutput>>& devices)
{
  std::vector<std::string> names;
  for (std::size_t i = 0; i < devices.size(); ++i)
  {
    for (const DRMOutput& output : devices[i])
    {
      if (!output.connected)
        continue;
      bool shared = false;
      for (std::size_t j = 0; j < devices.size() && !shared; ++j)
      {
        if (j == i)
          continue;
        for (const DRMOutput& other : devices[j])
          shared = shared || (other.connected && other.name == output.name);
      }
      names.emplace_back(shared ? QualifiedOutputName(output) : output.name);
    }
  }
  return names;
}

/*!
 * \brief The name that a display gives itself: the text of the display product name descriptor
 *        (tag 0xFC) of the base block of its EDID (VESA E-EDID 1.4, 3.10.3), without the line
 *        feed that ends it and the spaces that pad it
 *
 * libdisplay-info reads the same text for the model of a display (di_info_get_model(), which
 * Kodi logs as the "model" of the display in use). It is read here on its own, without the rest
 * of the EDID: the settings ask for it each time they list the monitors, and the parser of
 * libdisplay-info writes its warnings about an EDID to the log each time it reads one.
 *
 * \return empty for an EDID without one; for a base block that is not valid (its header or its
 *         checksum), which says nothing that can be trusted; for a text that is not printable
 *         ASCII
 */
inline std::string EdidDisplayName(const std::vector<uint8_t>& edid)
{
  constexpr std::size_t BLOCK = 128;
  constexpr uint8_t HEADER[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  if (edid.size() < BLOCK || !std::equal(std::begin(HEADER), std::end(HEADER), edid.begin()))
    return {};

  unsigned int sum = 0;
  for (std::size_t i = 0; i < BLOCK; ++i)
    sum += edid[i];
  if (sum % 256 != 0)
    return {};

  // The four 18-byte descriptors of the base block; a display descriptor, not a detailed
  // timing, begins with three zero bytes and has its tag in the fourth
  for (const std::size_t at : {std::size_t{54}, std::size_t{72}, std::size_t{90}, std::size_t{108}})
  {
    if (edid[at] != 0 || edid[at + 1] != 0 || edid[at + 2] != 0 || edid[at + 3] != 0xFC)
      continue;

    std::string name;
    for (std::size_t i = at + 5; i < at + 18 && edid[i] != 0x0A; ++i)
    {
      if (edid[i] < 0x20 || edid[i] > 0x7E)
        return {};
      name += static_cast<char>(edid[i]);
    }
    while (!name.empty() && name.back() == ' ')
      name.pop_back();
    while (!name.empty() && name.front() == ' ')
      name.erase(name.begin());
    return name;
  }
  return {};
}

/*!
 * \brief Hades: a sum of an EDID (64-bit FNV-1a, in hexadecimal): what tells one display from
 *        another where the name of its model does not (two of one model; a display that declares
 *        something else after a change of its own, as AR glasses switched to 3D)
 * \return empty for an empty EDID
 */
inline std::string EdidSum(const std::vector<uint8_t>& edid)
{
  if (edid.empty())
    return {};
  uint64_t sum = 0xcbf29ce484222325ULL;
  for (const uint8_t byte : edid)
  {
    sum ^= byte;
    sum *= 0x100000001b3ULL;
  }
  static constexpr char DIGITS[] = "0123456789abcdef";
  std::string text(16, '0');
  for (int i = 15; i >= 0; --i, sum >>= 4)
    text[i] = DIGITS[sum & 0xF];
  return text;
}

/*!
 * \brief How a graphics device is shown to the user: the maker for its driver ("nvidia-drm":
 *        NVIDIA; "amdgpu": AMD; "i915", "xe": Intel), with the place of the device on its bus
 *        where two devices have the same driver (DeviceNames()); the driver itself for another
 */
inline std::string DeviceLabel(const std::string& device)
{
  const std::size_t space = device.find(' ');
  const std::string driver = device.substr(0, space);
  const std::string place = space == std::string::npos ? std::string() : device.substr(space);
  if (driver == "nvidia-drm" || driver == "nouveau")
    return "NVIDIA" + place;
  if (driver == "amdgpu" || driver == "radeon")
    return "AMD" + place;
  if (driver == "i915" || driver == "xe")
    return "Intel" + place;
  return device;
}

/*!
 * \brief How an output is shown to the user: the name that its display gives itself, with the
 *        name of the output ("LG TV SSCR2 (HDMI-A-2)"), and with its graphics device where
 *        \p withDevice ("Odyssey G60SD (DP-2, NVIDIA)"); without a name of its display, the name
 *        of the output, alone or with its device ("HDMI-A-1 (AMD)")
 */
inline std::string OutputLabel(const DRMOutput& output, bool withDevice)
{
  const bool device = withDevice && !output.device.empty();
  if (output.model.empty())
    return device ? output.name + " (" + DeviceLabel(output.device) + ")" : output.name;
  return output.model + " (" + output.name + (device ? ", " + DeviceLabel(output.device) : "") +
         ")";
}

/*!
 * \brief An output as the settings offer it: what is kept in the settings when it is chosen,
 *        and what is shown for it
 */
struct DRMOutputOption
{
  std::string value; //!< as OfferedOutputNames() names it
  std::string label; //!< as OutputLabel() shows it
};

/*!
 * \brief The connected outputs of all the devices as the settings offer them: under the names
 *        of OfferedOutputNames(), in its order, each shown by OutputLabel(), with its graphics
 *        device where connected outputs of more than one device are offered
 *
 * The names that are kept do not change: a choice saved by an earlier build still names its
 * output.
 */
inline std::vector<DRMOutputOption> OfferedOutputs(
    const std::vector<std::vector<DRMOutput>>& devices)
{
  const std::vector<std::string> names = OfferedOutputNames(devices);

  const auto withConnected = std::ranges::count_if(
      devices, [](const std::vector<DRMOutput>& outputs)
      { return std::ranges::any_of(outputs, [](const DRMOutput& o) { return o.connected; }); });

  std::vector<DRMOutputOption> options;
  std::size_t next = 0;
  for (const auto& outputs : devices)
  {
    for (const DRMOutput& output : outputs)
    {
      if (!output.connected || next >= names.size())
        continue;
      options.push_back({names[next++], OutputLabel(output, withConnected > 1)});
    }
  }
  return options;
}

/*!
 * \brief How a value of the Monitor setting is shown: by the output that it names (OutputLabel(),
 *        with its graphics device where connected outputs of more than one device are offered, as
 *        the settings list them); the value itself where it names none (Default, a display that is
 *        not connected)
 */
inline std::string ValueLabel(const std::vector<std::vector<DRMOutput>>& devices,
                              const std::string& value)
{
  const auto withConnected = std::ranges::count_if(
      devices, [](const std::vector<DRMOutput>& outputs)
      { return std::ranges::any_of(outputs, [](const DRMOutput& o) { return o.connected; }); });
  for (const auto& outputs : devices)
  {
    for (const DRMOutput& output : outputs)
    {
      if (IsAskedOutput(output, value))
        return OutputLabel(output, withConnected > 1);
    }
  }
  return value;
}

/*!
 * \brief The outputs of every device, those that refused names counting as ones that cannot be
 *        used (Hades: displays that were not kept, DRMMonitorConfirm.h); as they are where that
 *        would leave none that can be used: a start never shows Kodi on no output for it
 * \param refused names of outputs, with or without their device (IsAskedOutput())
 */
inline std::vector<std::vector<DRMOutput>> WithoutRefused(
    const std::vector<std::vector<DRMOutput>>& devices, const std::vector<std::string>& refused)
{
  if (refused.empty())
    return devices;
  std::vector<std::vector<DRMOutput>> without = devices;
  bool usable = false;
  for (auto& outputs : without)
  {
    for (DRMOutput& output : outputs)
    {
      if (std::ranges::any_of(refused, [&output](const std::string& name)
                              { return IsAskedOutput(output, name); }))
        output.usable = false;
      usable = usable || output.usable;
    }
  }
  return usable ? without : devices;
}

// ---- Hades: Kodi on the panel of the machine while the display of its output is away

/*!
 * \brief Hades: the lid of the machine
 */
enum class DRMLid
{
  OPEN,
  CLOSED,
  UNKNOWN, //!< nothing tells it: it counts as open
};

/*!
 * \brief Hades: the lid as /proc/acpi/button/lid/<name>/state tells it ("state:      open")
 * \return UNKNOWN for anything else ("unsupported": the firmware does not say)
 */
inline DRMLid LidOfAcpiState(const std::string& text)
{
  const std::size_t at = text.find("state:");
  if (at == std::string::npos)
    return DRMLid::UNKNOWN;
  const std::size_t word = text.find_first_not_of(" \t", at + 6);
  if (word == std::string::npos)
    return DRMLid::UNKNOWN;
  const std::string value = text.substr(word, text.find_first_of(" \t\r\n", word) - word);
  if (value == "open")
    return DRMLid::OPEN;
  if (value == "closed")
    return DRMLid::CLOSED;
  return DRMLid::UNKNOWN;
}

/*!
 * \brief Hades: the driver of a device as DeviceNames() names it ("i915", "i915 0000:00:02.0")
 */
inline std::string DriverOfDevice(const std::string& device)
{
  return device.substr(0, device.find(' '));
}

/*!
 * \brief Hades: whether the output of a name, on the device of a node, is connected in a look
 * \return 1 or 0; -1 where that device could not be asked, or has no output of that name
 */
inline int ConnectedInLook(const DRMLook& look, const std::string& node, const std::string& name)
{
  for (std::size_t i = 0; i < look.nodes.size() && i < look.outputs.size() && i < look.read.size();
       ++i)
  {
    if (look.nodes[i] != node || !look.read[i])
      continue;
    for (const DRMOutput& output : look.outputs[i])
    {
      if (output.name == name)
        return output.connected ? 1 : 0;
    }
  }
  return -1;
}

/*!
 * \brief Hades: the panel of the machine, with its display connected, on the device of a node
 * \return it, or one without a name where there is none (or that device could not be asked)
 */
inline DRMOutput PanelOfDevice(const DRMLook& look, const std::string& node)
{
  for (std::size_t i = 0; i < look.nodes.size() && i < look.outputs.size() && i < look.read.size();
       ++i)
  {
    if (look.nodes[i] != node || !look.read[i])
      continue;
    for (const DRMOutput& output : look.outputs[i])
    {
      if (output.connected && !output.nonDesktop &&
          (output.type == "eDP" || output.type == "LVDS" || output.type == "DSI" ||
           output.type == "DPI"))
        return output;
    }
  }
  return {};
}

/*!
 * \brief Hades: how long the display of the output in use stays away before Kodi shows itself on
 *        the panel of the machine (WhenInUseGone())
 */
inline constexpr int64_t GONE_PANEL_MS = 10000;
//! ... and while a dialog is open, which nobody sees by then: longer, as it may be the one of
//! something that goes on by itself (a stream that is being opened)
inline constexpr int64_t GONE_PANEL_DIALOG_MS = 30000;

/*!
 * \brief Hades: what decides whether Kodi shows itself on the panel of the machine while the
 *        display of its output is away (WhenInUseGone())
 */
struct DRMGoneFacts
{
  std::string driver; //!< of the device in use (DriverOfDevice())
  std::string type; //!< of the output in use
  bool knownDisplay{false}; //!< what tells the display that went from another is known (EdidSum())
  bool playing{false}; //!< something plays, or a video is being set up
  bool asleep{false}; //!< Kodi has put its display to sleep
  //! the interface is not up, a library is being updated, a recording runs or is about to
  bool busy{false};
  bool dialog{false}; //!< a dialog is open that waits for the user
  DRMLid lid{DRMLid::UNKNOWN};
  //! how long the display has been away with nothing played and Kodi's display awake
  int64_t quietMs{0};
  //! nobody asked for as many moves already, with no use of Kodi since, that the way to the panel and
  //! back would not both be left (UsedSince())
  bool spent{false};
  bool looked{false}; //!< the outputs were looked at for this: what follows is known
  bool gone{false}; //!< nothing is connected to the output in use
  bool panel{false}; //!< a panel of the machine with its display, on the device in use
  bool budget{false}; //!< RoomToPanelAndBack()
};

/*!
 * \brief Hades: what is done while the display of the output in use is away
 */
enum class DRMGoneStep
{
  WAIT, //!< not now: asked again later
  LOOK, //!< the outputs are to be looked at, and this asked again with what they show
  PANEL, //!< Kodi is started again, which shows it on the panel of the machine
  STAY, //!< Kodi stays on its output, off, until the display is back
};

/*!
 * \brief Hades: whether Kodi shows itself on the panel of the machine while the display of its
 *        output is away
 * \param[out] why why not, or not yet, for the log
 *
 * On a DisplayPort output of i915 or xe, the output of a display that went is turned off
 * (CWinSystemGbm::ReleaseGoneOutput()), and nothing shows until that display is back: AR glasses
 * unplugged from a laptop left its panel dark, which Kodi had turned off for them (issue #61).
 * Where the display stays away, Kodi is started again, which takes the panel of the machine; where
 * the same display comes back, Kodi goes back to it by itself (ReturnsUnasked()), so that a monitor
 * turned off for the night lights the panel, and has Kodi back once it is turned on.
 *
 * Only where nothing is lost by it:
 * - i915 or xe, a DisplayPort output, and a panel with its display on the same device;
 * - the lid of the machine open: closed, nobody sees the panel (where nothing tells, it counts as
 *   open);
 * - away for GONE_PANEL_MS with nothing played: never while something plays, the time counting
 *   from its end and from the waking of a display that Kodi put to sleep; never while Kodi is busy
 *   (a library that is updated, a recording). A dialog that is open only makes it longer
 *   (GONE_PANEL_DIALOG_MS): it waits for an answer on a display that is not there, and would keep
 *   every display dark for good;
 * - the display that went is known by its EDID, which tells its way back from another display,
 *   and Kodi may still be started again unasked twice, for neither of the two outputs yet: to the
 *   panel, and back (RoomToPanelAndBack()). Where it may not, a key is enough: whoever finds every
 *   display dark presses one, and the count starts anew (UsedSince()).
 */
inline DRMGoneStep WhenInUseGone(const DRMGoneFacts& f, const char*& why)
{
  why = nullptr;
  if (f.driver != "i915" && f.driver != "xe")
  {
    why = "the graphics device is not one of i915 or xe";
    return DRMGoneStep::STAY;
  }
  if (f.type != "DP")
  {
    why = "the output is not a DisplayPort output";
    return DRMGoneStep::STAY;
  }
  if (!f.knownDisplay)
  {
    why = "the EDID of the display that went is not known: its way back could not be told from "
          "another display";
    return DRMGoneStep::STAY;
  }
  if (f.playing)
  {
    why = "something plays: the time counts from its end";
    return DRMGoneStep::WAIT;
  }
  if (f.asleep)
  {
    why = "Kodi has put its display to sleep: the time counts from its waking";
    return DRMGoneStep::WAIT;
  }
  if (f.busy)
  {
    why = "Kodi is busy (a library is being updated, a recording, or the interface is not up)";
    return DRMGoneStep::WAIT;
  }
  if (f.lid == DRMLid::CLOSED)
  {
    why = "the lid of the machine is closed";
    return DRMGoneStep::WAIT;
  }
  if (f.quietMs < (f.dialog ? GONE_PANEL_DIALOG_MS : GONE_PANEL_MS))
  {
    why = f.dialog ? "not away for long enough yet, with a dialog open"
                   : "not away for long enough yet";
    return DRMGoneStep::WAIT;
  }
  if (f.spent)
  {
    why = "Kodi was started again or moved unasked already (twice at most, once for an output) and "
          "nobody has used it since: the way to the panel and back would not both be left; a key "
          "takes it there";
    return DRMGoneStep::WAIT;
  }
  if (!f.looked)
    return DRMGoneStep::LOOK;
  if (!f.gone)
  {
    why = "the display is there again";
    return DRMGoneStep::WAIT;
  }
  if (!f.panel)
  {
    why = "the graphics device has no panel of the machine with its display";
    return DRMGoneStep::STAY;
  }
  if (!f.budget)
  {
    why = "Kodi was started again or moved unasked already in this run of the system (twice at "
          "most, once for an output): the way to the panel and back would not both be left";
    return DRMGoneStep::STAY;
  }
  return DRMGoneStep::PANEL;
}

//! Hades: how long after Kodi started, or moved, a key counts as a use of it (UsedSince())
inline constexpr int64_t USED_AFTER_MS = 5000;

/*!
 * \brief Hades: whether someone has used Kodi since the last move that nobody asked for
 * \param now, \param idle the time, and how long ago the last key was pressed (in ms)
 * \param since the last of those moves, or the start of Kodi where that was later
 *
 * Kodi is started again, or moves, unasked twice at most, and once for an output, so that a display
 * that comes and goes does not move it without end where nobody is. That was counted for the whole
 * run of the system: AR glasses unplugged from a laptop for a second time left every display dark
 * until they were plugged in again (issue #61). Whoever presses a key is there, and the count is of
 * the moves since.
 */
inline bool UsedSince(int64_t now, int64_t idle, int64_t since)
{
  return now - idle > since + USED_AFTER_MS;
}

//! Hades: how long after a USB device came or went the display in use is looked at (CUsbLook), and how
//! long after such a look the next one is taken at the earliest
inline constexpr int64_t USB_LOOK_MS = 4000;
inline constexpr int64_t USB_LOOK_AGAIN_MS = 15000;

/*!
 * \brief Hades: when the display in use is looked at although its driver told of nothing
 *
 * Kodi looks at a display again after a hot-plug event of the graphics driver, and only then: where
 * the event of a USB-C port does not come, a display that went leaves every display dark, and nobody
 * can be asked anything (issue #61). AR glasses, and many monitors on such a port, are USB devices on
 * the same plug: one that comes or goes is a second word of it. The driver's own event, heard shortly
 * before it or until the look is due, makes the look needless.
 */
class CUsbLook
{
public:
  //! Where it is done: what the panel of the machine takes over for (WhenInUseGone())
  static bool Applies(const std::string& driver, const std::string& type)
  {
    return (driver == "i915" || driver == "xe") && type == "DP";
  }
  //! A USB device came or went (times in ms, never 0)
  void Usb(int64_t now)
  {
    if (m_heard != 0 && now - m_heard < USB_LOOK_MS)
      return;
    m_due = std::max(now + USB_LOOK_MS, m_looked != 0 ? m_looked + USB_LOOK_AGAIN_MS : 0);
  }
  //! A hot-plug event of the graphics device in use was heard
  void Heard(int64_t now)
  {
    m_heard = now;
    m_due = 0;
  }
  bool Due(int64_t now) const { return m_due != 0 && now >= m_due; }
  //! It cannot be taken now
  void Later(int64_t at) { m_due = at; }
  void Looked(int64_t now)
  {
    m_looked = now;
    m_due = 0;
  }

private:
  int64_t m_heard{0};
  int64_t m_due{0};
  int64_t m_looked{0};
};

/*!
 * \return Hades: what tells the display of an output from another one, as a look found it; empty
 *         where that look does not have it
 */
inline std::string EdidInLook(const DRMLook& look, const std::string& node, const std::string& name)
{
  for (std::size_t i = 0; i < look.nodes.size() && i < look.outputs.size() && i < look.read.size();
       ++i)
  {
    if (look.nodes[i] != node || !look.read[i])
      continue;
    for (const DRMOutput& output : look.outputs[i])
    {
      if (output.name == name)
        return output.connected ? output.edid : "";
    }
  }
  return "";
}

/*!
 * \brief Hades: whether a look at the display in use (CUsbLook) finds it other than Kodi knows it
 * \param connected as ConnectedInLook() gives it, \param gone its output was turned off because it
 *        went (CDRMDisplayWatch::InUseGone())
 * \param edid as the look found it, and \param last as last seen (EdidSum())
 */
inline bool OtherThanKnown(int connected,
                           bool gone,
                           const std::string& edid,
                           const std::string& last)
{
  if (connected < 0)
    return false;
  if ((connected == 0) != gone)
    return true;
  return connected == 1 && !edid.empty() && !last.empty() && edid != last;
}

/*!
 * \brief Hades: whether Kodi may still be started again unasked to the panel and back
 * \param made the outputs that Kodi was started again or moved for unasked in this run of the
 *        system, \param most how many that may be
 * \param panel the panel, and \param gone the output whose display went (QualifiedOutputName())
 */
inline bool RoomToPanelAndBack(const std::vector<std::string>& made,
                               std::size_t most,
                               const std::string& panel,
                               const std::string& gone)
{
  return made.size() + 2 <= most && std::ranges::find(made, panel) == made.end() &&
         std::ranges::find(made, gone) == made.end();
}

/*!
 * \brief Hades: what a start of Kodi on the panel for a display that went knows of that display,
 *        for its way back (ReturnsUnasked())
 */
struct DRMGoneNote
{
  std::string panel; //!< the panel that Kodi is started on (QualifiedOutputName())
  std::string gone; //!< the output whose display went (QualifiedOutputName())
  std::string edid; //!< what tells that display from another (EdidSum())
};

inline std::string GoneNoteText(const DRMGoneNote& note)
{
  return "panel " + note.panel + "\ngone " + note.gone + "\nedid " + note.edid + "\n";
}

/*!
 * \return the note, or an empty one where a line of it is missing
 */
inline DRMGoneNote ParseGoneNote(const std::string& text)
{
  DRMGoneNote note;
  std::size_t at = 0;
  while (at < text.size())
  {
    std::size_t end = text.find('\n', at);
    if (end == std::string::npos)
      end = text.size();
    const std::string line = text.substr(at, end - at);
    at = end + 1;
    if (line.starts_with("panel "))
      note.panel = line.substr(6);
    else if (line.starts_with("gone "))
      note.gone = line.substr(5);
    else if (line.starts_with("edid "))
      note.edid = line.substr(5);
  }
  if (note.panel.empty() || note.gone.empty() || note.edid.empty())
    return {};
  return note;
}

/*!
 * \brief Hades: whether Kodi goes back without a question to a display that the display watch
 *        offers: the one that it was started on the panel for, on its output, the same display
 * \param inUse the output in use, \param offered the display offered, as the look names them
 *
 * Another display, or the same output with another EDID, has the question of any other display.
 */
inline bool ReturnsUnasked(const DRMGoneNote& note, const DRMOutput& inUse, const DRMOutput& offered)
{
  if (note.gone.empty() || note.edid.empty() || inUse.name.empty())
    return false;
  if (QualifiedOutputName(inUse) != note.panel)
    return false;
  if (QualifiedOutputName(offered) != note.gone)
    return false;
  return offered.edid == note.edid;
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
