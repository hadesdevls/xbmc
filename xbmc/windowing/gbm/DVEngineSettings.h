/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/SettingTakeOver.h"

#include <algorithm>
#include <array>
#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief The expert settings of native Dolby Vision output (System > Display, "Dolby Vision
 *        engine"), with what advancedsettings.xml says, as one native output takes them
 *
 * Every setting is read when native output starts and holds until it ends: a video never changes
 * its way of drawing, its pace or its picture because a setting was changed while it played. Each
 * one is automatic by default, which is how native output worked before there were settings for
 * it. The overrides of advancedsettings.xml keep working as they did: <dvaheadalways> turns "when
 * needed" into "always" (not "never", which the user chose), <dvstepdown> sets the level whatever
 * the setting says, and <dvkeeprepeats>false and <dvccmcomposer>false turn those off.
 *
 * The automatic choices of the window system (the way of drawing, CDVPathChoice; the fidelity
 * step-down, CDVStepDown) keep what they find, in the session and for later ones. They are not to
 * keep what was found while a setting made the frames other work than they choose: with the way of
 * drawing set, CDVPathChoice measures nothing (CDVPathChoice::SetMode()), and CDVStepDown, whose
 * windows are of a way, measures on a copy that is dropped when the output ends; with a level set,
 * CDVStepDown is not asked at all, and CDVPathChoice measures on a copy; with libplacebo's
 * composition both do (see CDVLearned).
 */
struct CDVEngineSettings
{
  //! videoscreen.hadesdvpathmode: the way a frame without GUI elements is drawn
  enum class Path
  {
    AUTOMATIC = 0, //!< measured for each picture format (CDVPathChoice)
    DIRECT = 1,
    COMPOSED = 2,
  };
  //! videoscreen.hadesdvaheadmode: frames presented a frame ahead (CDVAhead)
  enum class Ahead
  {
    NEEDED = 0, //!< where the frames take a large part of the refresh period
    ALWAYS = 1,
    NEVER = 2,
  };
  //! videoscreen.hadesdvstepmode: the fidelity step-down (CDVStepDown)
  enum class Step
  {
    AUTOMATIC = 0, //!< where the GPU cannot keep up
    NEVER = 1, //!< the faithful picture always
    LEVEL_1 = 2, //!< that level for every frame
    LEVEL_2 = 3,
    LEVEL_3 = 4,
  };
  //! videoscreen.hadesdvcomposer: how the picture is composed from its layers
  enum class Composer
  {
    SPECIFICATION = 0, //!< as the composer of ETSI GS CCM 001 composes it
    LIBPLACEBO = 1, //!< libplacebo's own reshaping
  };
  //! videoscreen.hadesdvtransport: how the signal is sent (ETSI GS CCM 001 V1.1.1, clause 6)
  enum class Transport
  {
    LICENSED = 0, //!< an expert choice: the composer's picture in IPT-PQ-c2 with the matrices of a
                  //!< licensed core, every profile, as licensed players send it
                  //!< (dvbridge_render_use_ipt(), dvbridge_ipt.h).
                  //!< Measured in delta E ITP over I, P and T of every pixel, on pictures of films
                  //!< it is no closer to the picture than COMPOSED however a display fills in the
                  //!< right pixel of a 4:2:2 pair, and further where the light changes sharply
                  //!< inside a saturated colour: that pixel gets P and T worked out with the left
                  //!< pixel's luma
    BT2020 = 1, //!< reconstructed in RGB and converted to BT.2020 YCbCr
    COMPOSED = 2, //!< the default: the composer's picture as it is, in the representation of its
                  //!< RPU (its own codes, bit for bit)
  };
  //! videoscreen.hadesdvl5form: the level 5 block (the active area) of the metadata sent
  //! (DVBRIDGE_L5_* of dvbridge_core.h, CDVBridgeGLES::SetMetadataForm())
  enum class L5Form
  {
    PLACED = 0, //!< the default, Hades' own: the video's area where the picture is placed, the
                //!< edges taken in while something is drawn over the bars, and a block of the
                //!< place where Hades puts bars around the picture
    AS_GIVEN = 1, //!< the video's block as it is, none where it has none
    NONE = 2, //!< none, as licensed set-top boxes send Dolby Vision TV-led
    UNMADE = 3, //!< Hades' own, but none where the video has none (as the TV's own player)
  };

  static constexpr int STEP_LEVELS = 4; //!< CDVStepDown::LEVELS, DVBRIDGE_STEP_LEVELS

  //! What the settings hold (a value that is none of the options counts as the default)
  struct Read
  {
    int path = 0;
    int ahead = 0;
    int step = 0;
    int composer = 0;
    int transport = static_cast<int>(Transport::COMPOSED);
    bool keepRepeats = true;
    //! videoscreen.hadesdvnotrims, the other way round
    bool trims = true;
    //! videoscreen.hadesdvgamutfine
    bool fineGamut = false;
    //! videoscreen.hadesdvl5form, videoscreen.hadesdvlevelorder, videoscreen.hadesdvl254zero,
    //! videoscreen.hadesdvl3neutral, videoscreen.hadesdvavibt2020
    int l5Form = 0;
    bool levelOrder = false;
    bool l254Zero = false;
    bool l3Neutral = false;
    bool aviBt2020 = false;
    //! videoscreen.hadesdvblackstep
    int blackStep = 0;
    //! videoscreen.hadesdvblacklift
    int blackLift = 0;
    //! videoscreen.hadesdvbrighter
    int brighter = 0;
    //! videoscreen.hadesdvbrighterstart and videoscreen.hadesdvbrighteramount, as DVBrighterShape() reads them: where
    //! it starts (cd/m2; 0 at the default) and the percent of its rise held back (0 at the default)
    int brighterStart = 0;
    int brighterHeld = 0;
  };
  //! What advancedsettings.xml says (its defaults: nothing)
  struct Advanced
  {
    bool aheadAlways = false; //!< video/dvaheadalways
    int stepDown = -1; //!< video/dvstepdown, 0 to 3; -1: not given
    bool keepRepeats = true; //!< video/dvkeeprepeats
    bool ccmComposer = true; //!< video/dvccmcomposer
  };

  Path path = Path::AUTOMATIC;
  Ahead ahead = Ahead::NEEDED;
  //! the level that every frame is drawn at (-1: none), by the setting or by advancedsettings.xml
  int stepForced = -1;
  //! without a level set: whether Kodi lowers the fidelity where the GPU cannot keep up
  bool stepAutomatic = true;
  bool ccmComposer = true;
  //! the pictures that the source transport covers go out so (else all converted)
  bool sourceTransport = true;
  //! ... and in IPT-PQ-c2 with the matrices of a licensed core. (Hades: false, as the setting is
  //! by default; it was true, so that the settings as they are by default never read as
  //! "all automatic" in the log.)
  bool ipt = false;
  bool keepRepeats = true;
  //! the display is sent the trims of the metadata (levels 2 and 8, and 10, the targets of level
  //! 8): a setting of the Dolby Vision group (videoscreen.hadesdvnotrims), not of the engine, that
  //! a native output takes with them when it starts
  bool trims = true;
  //! the finer table of the gamut mapping, for a picture mapped to the display (Low-Latency):
  //! videoscreen.hadesdvgamutfine (CDVBridgeGLES::UseGamutTable())
  bool fineGamut = false;
  //! the form of the metadata sent, to compare with what licensed players send (Read)
  L5Form l5Form = L5Form::PLACED;
  bool levelOrder = false;
  bool l254Zero = false;
  bool l3Neutral = false;
  bool aviBt2020 = false;
  //! the black adjustment of standard output, in codes of the trim offset (CDVBridgeGLES::SetBlackStep())
  int blackStep = 0;
  //! the black lifted in the pixels of standard output, in luma codes at black, not the most faithful
  //! (CDVBridgeGLES::SetBlackLift())
  int blackLift = 0;
  //! brighter than mastered in standard output, in the pixels and the level 1 metadata, not the most faithful
  //! (CDVBridgeGLES::SetBrighter(): DVBRIDGE_BRIGHTER_*)
  int brighter = 0;
  //! ... where it starts (cd/m2) and the percent of its rise held back (CDVBridgeGLES::SetBrighterShape()); 0, 0 at
  //! their defaults, and where it is off
  int brighterStart = 0;
  int brighterHeld = 0;
  // what advancedsettings.xml decided, for the log
  bool aheadByAdvanced = false;
  bool stepByAdvanced = false;
  bool composerByAdvanced = false;
  bool keepRepeatsByAdvanced = false;

  bool operator==(const CDVEngineSettings&) const = default;

  static CDVEngineSettings Resolve(const Read& read, const Advanced& advanced)
  {
    CDVEngineSettings s;
    s.path = read.path == 1 ? Path::DIRECT : read.path == 2 ? Path::COMPOSED : Path::AUTOMATIC;
    // (as before: "never" is the user's, and <dvaheadalways> only makes "when needed" "always")
    if (read.ahead == static_cast<int>(Ahead::NEVER))
      s.ahead = Ahead::NEVER;
    else if (read.ahead == static_cast<int>(Ahead::ALWAYS))
      s.ahead = Ahead::ALWAYS;
    else if (advanced.aheadAlways)
    {
      s.ahead = Ahead::ALWAYS;
      s.aheadByAdvanced = true;
    }
    s.stepAutomatic = read.step != static_cast<int>(Step::NEVER);
    if (advanced.stepDown >= 0 && advanced.stepDown < STEP_LEVELS)
    {
      s.stepForced = advanced.stepDown;
      s.stepByAdvanced = true;
    }
    else if (read.step >= static_cast<int>(Step::LEVEL_1) &&
             read.step <= static_cast<int>(Step::LEVEL_3))
      s.stepForced = read.step - static_cast<int>(Step::LEVEL_1) + 1;
    s.ccmComposer = read.composer != static_cast<int>(Composer::LIBPLACEBO) && advanced.ccmComposer;
    s.composerByAdvanced = !advanced.ccmComposer;
    s.sourceTransport = read.transport != static_cast<int>(Transport::BT2020);
    // (IPT-PQ-c2 only when it is chosen: a value that is none of the options is the default)
    s.ipt = read.transport == static_cast<int>(Transport::LICENSED);
    s.keepRepeats = read.keepRepeats && advanced.keepRepeats;
    s.keepRepeatsByAdvanced = !advanced.keepRepeats;
    s.trims = read.trims;
    s.fineGamut = read.fineGamut;
    s.l5Form = read.l5Form >= 0 && read.l5Form <= static_cast<int>(L5Form::UNMADE)
                   ? static_cast<L5Form>(read.l5Form)
                   : L5Form::PLACED;
    s.levelOrder = read.levelOrder;
    s.l254Zero = read.l254Zero;
    s.l3Neutral = read.l3Neutral;
    s.blackStep = read.blackStep < -256 ? -256 : read.blackStep > 256 ? 256 : read.blackStep;
    s.blackLift = read.blackLift < 0 ? 0 : read.blackLift > 256 ? 256 : read.blackLift;
    s.brighter = read.brighter == 1 || read.brighter == 2 ? read.brighter : 0;
    s.brighterStart = s.brighter && read.brighterStart > 100 ? std::min(read.brighterStart, 1000) : 0;
    s.brighterHeld = s.brighter ? std::clamp(read.brighterHeld, 0, 100) : 0;
    s.aviBt2020 = read.aviBt2020;
    return s;
  }

  //! Nothing is set: native output as it works without these settings
  bool Automatic() const { return *this == CDVEngineSettings(); }

  //! What CDVPathChoice measures in this output is kept: not with a level set (other work at a
  //! level that the automatic step-down would not have chosen) or with libplacebo's composition.
  //! (With the way set it measures nothing: CDVPathChoice::SetMode().)
  bool PathKept() const { return stepForced < 0 && ccmComposer; }
  //! What CDVStepDown measures in this output is kept: not with the way of drawing set (its windows
  //! are of a way that the automatic choice might not take), with libplacebo's composition, or with
  //! the pictures converted to BT.2020 (the work of a frame is another than that of the transport
  //! that it finds levels for). What CDVPathChoice measures is of converted frames either way (a
  //! frame that goes out in the source transport is not one of the ways it compares).
  bool StepKept() const { return path == Path::AUTOMATIC && ccmComposer && sourceTransport; }

  //! For the log
  std::string Describe() const
  {
    std::string text = "drawing path ";
    text += path == Path::DIRECT     ? "always direct"
            : path == Path::COMPOSED ? "always composed"
                                     : "automatic";
    text += "; frames a frame ahead ";
    text += ahead == Ahead::ALWAYS  ? "always"
            : ahead == Ahead::NEVER ? "never"
                                    : "when needed";
    if (aheadByAdvanced)
      text += " (advancedsettings.xml: dvaheadalways)";
    text += "; fidelity step-down ";
    if (stepForced >= 0)
      text += "level " + std::to_string(stepForced) +
              (stepByAdvanced ? " (advancedsettings.xml: dvstepdown)" : "");
    else
      text += stepAutomatic ? "automatic" : "never";
    text += "; composition ";
    text += ccmComposer ? "as ETSI GS CCM 001 composes" : "libplacebo's reshaping";
    if (composerByAdvanced)
      text += " (advancedsettings.xml: dvccmcomposer)";
    text += "; transport ";
    text += !sourceTransport ? "converted to BT.2020"
            : ipt            ? "in IPT-PQ-c2 as licensed players send it (every profile, in the "
                               "matrices of a licensed core)"
                             : "as composed";
    text += "; repeated pictures ";
    text += keepRepeats ? "kept on the screen" : "drawn again";
    if (keepRepeatsByAdvanced)
      text += " (advancedsettings.xml: dvkeeprepeats)";
    if (!trims)
      text += "; the display is sent no trims (levels 2, 8 and 10 of the metadata left out)";
    if (fineGamut)
      text += "; the finer gamut mapping table where a picture is mapped (Low-Latency)";
    text += "; metadata: level 5 ";
    text += l5Form == L5Form::NONE       ? "not sent (as licensed set-top boxes)"
            : l5Form == L5Form::AS_GIVEN ? "as in the video"
            : l5Form == L5Form::UNMADE   ? "Hades' own, none made where the video has none"
                                         : "Hades' own";
    text += levelOrder ? ", the blocks in the order of their level"
                       : ", the blocks in the order of the video";
    if (l254Zero)
      text += ", level 254 with version 0";
    if (l3Neutral)
      text += ", a neutral level 3 for content mapping v2.9";
    if (blackStep)
      text += ", the black adjusted by " + std::string(blackStep > 0 ? "+" : "") +
              std::to_string(blackStep) + " codes of the trim offset";
    if (blackLift)
      text += ", the black lifted in the pixels by " + std::to_string(blackLift) +
              " codes (not the most faithful)";
    if (brighter)
      text += std::string(", brighter than mastered in the pixels and the level 1 metadata, ") +
              (brighter == 2 ? "highlights and mid-tones" : "highlights") + " (not the most faithful)" +
              (brighterStart ? ", from " + std::to_string(brighterStart) + " cd/m2" : std::string()) +
              (brighterHeld ? ", " + std::to_string(100 - brighterHeld) + " % of its rise" : std::string());
    if (aviBt2020)
      text += "; the AVI InfoFrame of the tunnel says BT.2020";
    if (!PathKept() || !StepKept())
      text += "; nothing that is measured in this video is kept";
    return text;
  }

  /*!
   * \brief The settings that were booleans before (videoscreen.hadesdvahead,
   *        videoscreen.hadesdvstepdown) and their place in the settings that took them over
   *        (videoscreen.hadesdvaheadmode, videoscreen.hadesdvstepmode)
   *
   * The boolean is kept, hidden, with the value that an earlier build would read from it: on
   * for every mode but "never". A boolean that is off while the new setting is at its default
   * (never set, or set back to it, which turns the boolean on again) was saved by a build
   * without the new setting: the new one becomes "never". So a user's choice survives the update
   * to this build, and the way back to an earlier one.
   */
  static int AheadFromOld(bool on) { return static_cast<int>(on ? Ahead::NEEDED : Ahead::NEVER); }
  static bool AheadToOld(int mode) { return mode != static_cast<int>(Ahead::NEVER); }
  static int StepFromOld(bool on) { return static_cast<int>(on ? Step::AUTOMATIC : Step::NEVER); }
  static bool StepToOld(int mode) { return mode != static_cast<int>(Step::NEVER); }

  //! (the rule of every setting of Hades that took over a boolean: settings/SettingTakeOver.h)
  using Migration = KODI::SETTINGS::HADES::TakeOver;
  //! When the settings are loaded: what the two are to be. \param deflt the default of the new one
  static Migration Migrate(int mode, int deflt, bool old, int (*fromOld)(bool), bool (*toOld)(int))
  {
    return KODI::SETTINGS::HADES::Migrate(mode, deflt, old, fromOld, toOld);
  }
};

/*!
 * \brief What an automatic choice of native output knows for frames without (0) and with (1) an
 *        enhancement layer, and the copy that a native output measures on when what it finds is
 *        not to be kept (CDVEngineSettings::PathKept(), StepKept())
 *
 * The copy starts as what is known when the output begins (Begin()), so that its frames are drawn
 * as they would be anyway, and is dropped when it ends (End()): what is kept never sees them.
 */
template<typename T>
class CDVLearned
{
public:
  //! A native output begins: on a copy of what is known, or on it
  void Begin(bool onCopy)
  {
    m_onCopy = onCopy;
    if (onCopy)
      m_copy = m_kept;
  }
  //! ... and ends: what was found on the copy is dropped
  void End()
  {
    m_onCopy = false;
    m_copy = {};
  }
  //! What the frames of this output are decided and measured with
  std::array<T, 2>& Now() { return m_onCopy ? m_copy : m_kept; }
  const std::array<T, 2>& Now() const { return m_onCopy ? m_copy : m_kept; }
  //! What is known for good (recalled from earlier sessions, and kept for later ones)
  std::array<T, 2>& Kept() { return m_kept; }
  const std::array<T, 2>& Kept() const { return m_kept; }
  bool OnCopy() const { return m_onCopy; }

private:
  std::array<T, 2> m_kept{};
  std::array<T, 2> m_copy{};
  bool m_onCopy = false;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
