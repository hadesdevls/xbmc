/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMKeepOutputs.h"
#include "utils/DisplayIdentity.h"
#include "utils/SoundOutputs.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace KEEP_OUTPUTS
{

//! Hades: an output of a graphics device, as OutputsForSound() needs to know it
struct GraphicsOutput
{
  std::string name; //!< as Kodi names it ("HDMI-A-1")
  //! An HDMI, DisplayPort or DVI output, which can carry sound (an eDP, LVDS or VGA one cannot)
  bool sound{false};
  bool connected{false};
  //! Its display can take sound at all, by its EDID (KODI::UTILS::EdidCarriesAudio(); true where
  //! that is not known): an output whose display cannot is never kept on for sound that is not
  //! certain to be its own, because no sound can be played to it
  bool audio{true};
  //! It drives a CRTC now (for whoever comes back to it; OutputsForSound() does not ask)
  bool lit{false};
  //! Its display, by its EDID (KODI::UTILS::IdentityOfEdid(), EdidDisplayName()); maker 0: none
  UTILS::DisplayIdentity identity;
  //! Hades: its EDID, while connected (for the speakers of a receiver on it: SpeakerPlan.h)
  std::vector<uint8_t> edid;
};

//! Hades: a graphics device, as OutputsForSound() needs to know it
struct GraphicsDevice
{
  std::string node; //!< "/dev/dri/card1"
  std::string pci; //!< its PCI address ("0000:01:00.0"); empty when it is not on PCI
  std::vector<GraphicsOutput> outputs;
};

//! Hades: whether a type of connector (drmModeGetConnectorTypeName()) can carry sound
inline bool CarriesSound(const std::string& type)
{
  return type == "HDMI-A" || type == "HDMI-B" || type == "DP" || type == "DVI-D" || type == "DVI-I";
}

//! Hades: a PCI address ("0000:01:00.1") as its domain, bus, device and function
struct PciAddress
{
  unsigned int domain{0};
  unsigned int bus{0};
  unsigned int device{0};
  unsigned int function{0};
};

inline std::optional<PciAddress> ParsePci(const std::string& text)
{
  PciAddress a;
  char end = 0;
  if (std::sscanf(text.c_str(), "%x:%x:%x.%x%c", &a.domain, &a.bus, &a.device, &a.function, &end) !=
      4)
    return std::nullopt;
  return a;
}

/*!
 * \brief Hades: whether a sound card is the one of a graphics device
 *
 * The HD Audio controller of an NVIDIA or AMD graphics card, and of the graphics of an AMD
 * processor, is another function of the same PCI device (01:00.1 beside the graphics at 01:00.0).
 * The one of Intel graphics is the controller of the chipset (00:1f.3), which the i915 audio
 * component links to the graphics (00:02.0) as a consumer of it (i915_audio_component_bind():
 * device_link_add(), visible in sysfs as "supplier:pci:0000:00:02.0").
 */
inline bool CardOfDevice(const UTILS::SoundOutput& sound, const GraphicsDevice& device)
{
  const std::optional<PciAddress> graphics = ParsePci(device.pci);
  if (!graphics)
    return false;
  const std::optional<PciAddress> card = ParsePci(sound.card);
  if (card && card->domain == graphics->domain && card->bus == graphics->bus &&
      card->device == graphics->device)
    return true;
  return std::ranges::any_of(sound.cardSuppliers,
                             [&graphics](const std::string& supplier)
                             {
                               const std::optional<PciAddress> s = ParsePci(supplier);
                               return s && s->domain == graphics->domain &&
                                      s->bus == graphics->bus && s->device == graphics->device &&
                                      s->function == graphics->function;
                             });
}

//! Hades: an output kept on for the sound of an audio output, and why, for the log
struct SoundKeep
{
  std::string node;
  std::string output;
  UTILS::DisplayIdentity display; //!< its display by its EDID; maker 0 when it has none
  std::vector<std::string> why; //!< one per audio output that keeps it: which, and how matched
};

//! Hades: what OutputsForSound() decided
struct SoundDecision
{
  std::vector<SoundKeep> keep;
  //! What was decided of the audio outputs that keep nothing, or that keep outputs because it is
  //! not certain which one carries their sound
  std::vector<std::string> notes;

  bool Keeps(const std::string& node, const std::string& output) const
  {
    return std::ranges::any_of(keep, [&](const SoundKeep& k)
                               { return k.node == node && k.output == output; });
  }
};

//! Hades: an output, as (node of its device, its name)
using OutputKey = std::pair<std::string, std::string>;

/*!
 * \brief Hades: the outputs of the graphics devices that carry the sound of the audio outputs in use
 * \param sound the audio outputs that the audio engine uses (KODI::UTILS::CSoundOutputsInUse)
 * \param published the audio engine has said them (its generation is not 0)
 * \param devices the graphics devices: the one that Kodi uses and the others that drive a display
 * \param picture the output that carries Kodi's picture (node of its device, its name), which is on
 *        anyway
 *
 * Exact where it can be: the sound card is of one graphics device (CardOfDevice()), and of the
 * outputs of that device one has the display that the ELD of the audio output names
 * (KODI::UTILS::SameDisplay(): maker, product, and name where both have one). Two outputs with
 * the same display (two displays of one model) are both kept. Wherever it is not certain which
 * output carries the sound, only the output with the picture is kept (it is on anyway): a monitor
 * kept on for a sound that is probably the TV's shows a black screen for nothing, and the final
 * 1.0 turns them off. What was in doubt goes to the log (SoundDecision::notes: the outputs that
 * could have carried it, and the display its ELD names), and the user can keep outputs on with
 * hades-keep-outputs. An audio output that no
 * graphics output carries (analog, S/PDIF, USB) keeps nothing.
 *
 * \param kept (Hades) the outputs that hades-keep-outputs keeps on, whatever lightOthers says: what
 *        they carry stays in the decision, and the audio engine keeps its sound on them
 *        (ActiveAE::CActiveAE::KeptOnByUser()); nullptr: none
 * \param lightOthers the Expert setting "Keep the display of the audio output on"
 *        (audiooutput.hadeslightforsound). Off, its default: only the display in use is lit, and
 *        nothing is kept on for any sound, not even the output with the picture, which is on
 *        anyway (so that a move of Kodi to another output leaves no output on behind it). The audio
 *        engine sends the sound to the output of the display in use
 *        (ActiveAE::INTERNAL::OutputForDisplayInUse()); what would have been kept goes to the log,
 *        with every output that could carry sound and its display, once for each change. A session
 *        with three displays on an RTX 4080 SUPER had the monitor whose number was in
 *        the settings lit again at each return from a video, its sound taken for a moment, and the
 *        notification "The sound of ... comes back" at every start. (Hades, issue #24) A sound
 *        output whose display is the device of an audio output that the user chose
 *        (SoundOutput::keepLit) keeps the output that is certain to carry it lit all the same:
 *        what the user chose wins while its device is there (an AV receiver on the Intel output
 *        while the picture is on the NVIDIA card).
 */
inline SoundDecision OutputsForSound(const std::vector<UTILS::SoundOutput>& sound,
                                     bool published,
                                     const std::vector<GraphicsDevice>& devices,
                                     const OutputKey& picture = {},
                                     bool lightOthers = true,
                                     const CKeepOutputs* kept = nullptr)
{
  SoundDecision decision;
  const auto keep = [&decision](const GraphicsDevice& device, const GraphicsOutput& output,
                                const std::string& why)
  {
    auto it = std::ranges::find_if(decision.keep, [&](const SoundKeep& k)
                                   { return k.node == device.node && k.output == output.name; });
    if (it == decision.keep.end())
    {
      decision.keep.push_back({device.node, output.name, output.identity, {}});
      it = decision.keep.end() - 1;
    }
    if (std::ranges::find(it->why, why) == it->why.end())
      it->why.push_back(why);
  };
  // What is not certain: the output that carries the picture (Kodi's own, on whichever device) is
  // the one that stays on, as it is on anyway, and the others are not kept on for a sound that may
  // not be theirs: a monitor kept on for it shows a black screen for nothing, and the sound is the
  // TV's more often than not. Which outputs could have carried it, and what is known of the sound's
  // display, go to the log, so that one line of it says what was in doubt.
  const auto describeOutput = [](const GraphicsOutput& output)
  {
    std::string text = output.name + " (" +
                       (output.identity.Known() ? output.identity.Describe()
                                                : std::string("a display that is not known")) +
                       (output.audio ? "" : ", its EDID has no audio descriptors") + ")";
    return text;
  };
  const auto candidates = [&](const std::vector<const GraphicsDevice*>& among)
  {
    std::string text;
    for (const GraphicsDevice* device : among)
    {
      for (const GraphicsOutput& output : device->outputs)
      {
        if (output.sound && output.connected)
          text += (text.empty() ? "" : "; ") + device->node + " " + describeOutput(output);
      }
    }
    return text.empty() ? std::string("none") : text;
  };
  const std::string pictureText =
      picture.second.empty() ? std::string("none known") : picture.first + " " + picture.second;
  const auto keepPicture =
      [&](const std::vector<const GraphicsDevice*>& among, const std::string& why)
  {
    unsigned int kept = 0;
    for (const GraphicsDevice* device : among)
    {
      for (const GraphicsOutput& output : device->outputs)
      {
        if (output.sound && device->node == picture.first && output.name == picture.second)
        {
          keep(*device, output, why + ": the output with the picture");
          ++kept;
        }
      }
    }
    return kept;
  };
  const auto uncertain = [&](const std::vector<const GraphicsDevice*>& among,
                             const std::string& named, const std::string& why,
                             const UTILS::DisplayIdentity& eld)
  {
    keepPicture(among, "the sound of " + named + ", not certain: " + why);
    decision.notes.push_back(
        named + ": not certain which output carries it (" + why +
        "): only the output with the picture (" + pictureText +
        ") stays on for it, and the others go off; the outputs that could carry it: " +
        candidates(among) + "; the display that its ELD names: " +
        (eld.Known() ? eld.Describe() : std::string("none")));
  };
  std::vector<const GraphicsDevice*> all;
  for (const GraphicsDevice& device : devices)
    all.push_back(&device);

  // (lightOthers off: nothing is kept on for its sound, and what would have been is said; but an
  // output that hades-keep-outputs keeps on is on anyway, and its sound stays on it; and so is the
  // output that is certain to carry the device of an audio output that the user chose, which wins
  // while it is there: SoundOutput::keepLit, issue #24)
  std::set<OutputKey> usersOutputs;
  const auto byFile = [kept, &usersOutputs](const SoundKeep& k)
  { return (kept && kept->Keeps(k.node, k.output)) || usersOutputs.contains({k.node, k.output}); };
  const auto finish = [&]()
  {
    if (lightOthers)
      return;
    for (const SoundKeep& k : decision.keep)
    {
      if ((k.node == picture.first && k.output == picture.second) || byFile(k))
        continue;
      std::string why;
      for (const std::string& w : k.why)
        why += (why.empty() ? "" : "; ") + w;
      decision.notes.push_back(
          k.node + ": " + k.output + " (" +
          (k.display.Known() ? k.display.Describe() : std::string("no display known")) +
          ") is not the display in use, and is not kept on for " + why +
          " (\"Keep the display of the audio output on\" is off: only the display in use is lit, "
          "and the sound goes to its own output)");
    }
    std::erase_if(decision.keep, [&byFile](const SoundKeep& k) { return !byFile(k); });
    std::string chosen;
    for (const auto& [node, output] : usersOutputs)
      chosen += (chosen.empty() ? "" : ", ") + node + " " + output;
    if (published)
      decision.notes.push_back(
          "only the display in use is lit (" + pictureText + ")" +
          (chosen.empty() ? std::string()
                          : ", and the output of the device of an audio output that the user "
                            "chose (" +
                                chosen + ")") +
          "; the outputs that could carry sound, each with its display: " + candidates(all));
  };

  if (!published)
  {
    keepPicture(all, "the audio engine has not said which output it uses: not certain");
    decision.notes.push_back(
        "the audio engine has not said which audio output it uses: only the output with the "
        "picture (" +
        pictureText +
        ") stays on until it has; the outputs that could carry its sound: " + candidates(all));
    finish();
    return decision;
  }

  for (const UTILS::SoundOutput& s : sound)
  {
    const std::string named = "'" + s.device + "' (" + s.role + ")";
    if (s.kind == UTILS::SoundOutput::Kind::OTHER)
    {
      decision.notes.push_back(named + " plays to no graphics output (" + s.why +
                               "): nothing is kept on for it");
      continue;
    }
    if (s.kind == UTILS::SoundOutput::Kind::UNKNOWN)
    {
      uncertain(all, named, s.why, s.identity);
      continue;
    }

    std::vector<const GraphicsDevice*> ofCard;
    for (const GraphicsDevice& device : devices)
    {
      if (CardOfDevice(s, device))
        ofCard.push_back(&device);
    }
    if (ofCard.empty())
    {
      const std::string why =
          s.card.empty() ? "where its sound card is is not known"
                         : "its sound card (" + s.card + ") is of none of the graphics devices";
      uncertain(all, named, why, s.identity);
      continue;
    }
    if (!s.identity.Known())
    {
      const std::string why =
          "its display is not known" + (s.why.empty() ? "" : " (" + s.why + ")");
      uncertain(ofCard, named, why, s.identity);
      continue;
    }

    std::vector<std::pair<const GraphicsDevice*, const GraphicsOutput*>> matches;
    for (const GraphicsDevice* device : ofCard)
    {
      for (const GraphicsOutput& output : device->outputs)
      {
        if (output.sound && UTILS::SameDisplay(s.identity, output.identity))
          matches.emplace_back(device, &output);
      }
    }
    const std::string of = s.identity.Describe() + (s.fromBefore ? ", as it was seen before" : "");
    if (matches.empty())
    {
      uncertain(ofCard, named, "no output of its graphics device has its display, " + of,
                s.identity);
      continue;
    }
    const std::string how =
        matches.size() == 1
            ? "the sound of " + named + ": its ELD names " + of + ", the display of this output"
            : "the sound of " + named + ": its ELD names " + of + ", and " +
                  std::to_string(matches.size()) +
                  " outputs have a display of that maker, product and name: all of them stay on";
    for (const auto& [device, output] : matches)
    {
      keep(*device, *output,
           s.keepLit ? how + "; the user chose that audio output, and it keeps its sound while its "
                             "device is there: it stays lit"
                     : how);
      if (s.keepLit)
        usersOutputs.insert({device->node, output->name});
    }
  }
  finish();
  return decision;
}

//! Hades: the outputs kept on for the sound in use after a decision, and what changed
struct SoundKeptChange
{
  std::set<OutputKey> kept; //!< what the decision keeps, and nothing else
  std::vector<OutputKey> added; //!< kept now, not before
  std::vector<OutputKey> dropped; //!< kept before, not now: they go off as unused outputs do
};

/*!
 * \brief Hades: the outputs kept on for the sound in use are what the decision says now, not what
 *        any decision said before: an output whose sound is no longer in use (the sound followed
 *        the display that Kodi moved to, the user chose another audio output) goes off as an
 *        output that Kodi does not use, as before this build kept outputs on for their sound.
 *        What is not certain is kept by the decision itself, as long as it is not certain.
 */
inline SoundKeptChange NextSoundKept(const std::set<OutputKey>& before,
                                     const SoundDecision& decision)
{
  SoundKeptChange change;
  for (const SoundKeep& keep : decision.keep)
    change.kept.insert({keep.node, keep.output});
  for (const OutputKey& key : change.kept)
  {
    if (!before.contains(key))
      change.added.push_back(key);
  }
  for (const OutputKey& key : before)
  {
    if (!change.kept.contains(key))
      change.dropped.push_back(key);
  }
  return change;
}

/*!
 * \brief Hades: in a move of Kodi to another output of its device, the CRTC to move to where the
 *        output that Kodi leaves is kept on for its sound: one that is off and is not the one in
 *        use, so that the output left keeps its own; -1 when there is none (the move then takes the
 *        CRTC it always took, and the output left goes off with it)
 * \param possible the CRTCs that can drive the output that Kodi moves to (a mask by index)
 * \param active the CRTCs that are on (a mask by index)
 * \param inUse the index of the CRTC in use
 * \param count how many CRTCs the device has
 */
inline int FreeCrtcForMove(uint32_t possible, uint32_t active, int inUse, int count)
{
  for (int i = 0; i < count && i < 32; ++i)
  {
    const uint32_t bit = uint32_t{1} << i;
    if (i != inUse && (possible & bit) && !(active & bit))
      return i;
  }
  return -1;
}

/*!
 * \brief Hades: whether the output that Kodi leaves in a move stays on, kept for its sound
 * \param kept it is kept on (hades-keep-outputs, or its sound is in use)
 * \param ownCrtc it keeps its own CRTC: Kodi moves to another one (FreeCrtcForMove())
 * \param mode how the outputs kept on are left by the commit of the move (KeepModes())
 *
 * Only black, with its planes detached. As it was, it would show the buffer that Kodi showed on
 * it last, which Kodi goes on drawing its next frames into: it goes off then, as where the driver
 * needs a plane on a CRTC that is on (amdgpu), and the log says so.
 */
inline bool LeftOutputStays(bool kept, bool ownCrtc, KeepMode mode)
{
  return kept && ownCrtc && mode == KeepMode::DETACHED;
}

/*!
 * \brief Hades: how an output of Kodi's own device that Kodi turned off, and whose sound is in use
 *        now, is lit again (CDRMAtomic::BringBack()), in the order in which the driver is asked:
 *        black with nothing on it where the driver keeps a CRTC on with no plane; then with a black
 *        picture of its own on a primary plane (amdgpu needs one, QUIRK_NEEDSPRIMARY)
 */
enum class BringBackWay
{
  BLACK, //!< its CRTC on in its mode, no plane on it
  BLACK_PICTURE, //!< ... with a black buffer that Kodi makes for it on a primary plane
};

inline std::vector<BringBackWay> BringBackWays(bool needsPrimary)
{
  if (needsPrimary)
    return {BringBackWay::BLACK_PICTURE};
  return {BringBackWay::BLACK, BringBackWay::BLACK_PICTURE};
}

/*!
 * \brief Hades: the CRTC to light such an output on: the one it had, where that is free (not the
 *        one in use, not on, not named by another output), else the first free one that can drive
 *        it; -1 when there is none
 * \param busy the CRTCs that are on or that an output names (a mask by index)
 * \param had the index of the CRTC it had when Kodi turned it off; -1 when not known
 */
inline int BringBackCrtc(uint32_t possible, uint32_t busy, int had, int inUse, int count)
{
  if (had >= 0 && had < count && had < 32 && had != inUse && ((possible >> had) & 1) &&
      !((busy >> had) & 1))
    return had;
  return FreeCrtcForMove(possible, busy, inUse, count);
}

//! Hades: what became of lighting such an output again in a commit that changes a mode
enum class BringBackResult
{
  TAKEN, //!< the driver takes the commit with it: it goes with the commit
  REFUSED, //!< the driver takes the commit without it only: it stays off, and is not asked again
  LATER, //!< the driver does not take the commit even without it: asked again with the next one
};

inline BringBackResult BringBackVerdict(bool takenWithIt, bool takenWithout)
{
  if (takenWithIt)
    return BringBackResult::TAKEN;
  return takenWithout ? BringBackResult::REFUSED : BringBackResult::LATER;
}

//! Hades: one output of a device as one read of it found it (OutputsChangedSince())
struct OutputRead
{
  std::string name;
  bool connected{false};
  std::vector<uint8_t> edid; //!< empty where nothing is connected or none could be read
};

/*!
 * \brief Hades: the outputs of a device whose display came, went or is another one between two
 *        reads of it (issue #43)
 *
 * Kodi reads every output of its device when it starts, and after a hot-plug event read again only
 * the one it shows itself on. An AV receiver plugged into a second output while Kodi ran stayed
 * "nothing connected" for it until Kodi started again: not lit for the sound that the user had
 * chosen with it, and not found by the looks at the outputs (CDRMDisplayWatch). The other outputs
 * are read again after such an event (CDRMUtils::RefreshOtherOutputs()), and what this names is
 * decided again. An output that is not in both reads is not compared.
 */
inline std::vector<std::string> OutputsChangedSince(const std::vector<OutputRead>& before,
                                                    const std::vector<OutputRead>& now)
{
  std::vector<std::string> changed;
  for (const OutputRead& read : now)
  {
    const auto was = std::ranges::find_if(before, [&read](const OutputRead& b)
                                          { return b.name == read.name; });
    if (was == before.end())
      continue;
    if (was->connected != read.connected || (read.connected && was->edid != read.edid))
      changed.push_back(read.name);
  }
  return changed;
}

/*!
 * \brief Hades: whether the outputs kept on for the sound in use are decided again at the next
 *        commit (CDRMUtils::SoundOutputsChanged())
 * \param decided they were decided once (the outputs that Kodi does not use were turned off)
 * \param generation, decidedWith the generation of KODI::UTILS::CSoundOutputsInUse now, and the one
 *        that the last decision was made with: the audio engine said other outputs since
 * \param outputsChanged (issue #43) an output of the device got, lost or changed its display since
 *        the last decision (OutputsChangedSince()): the sound chosen with a display that is
 *        connected now is lit for it, the one of a display that went is let go
 */
inline bool DecideSoundAgain(bool decided,
                             uint64_t generation,
                             uint64_t decidedWith,
                             bool outputsChanged)
{
  return decided && (generation != decidedWith || outputsChanged);
}

} // namespace KEEP_OUTPUTS
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
