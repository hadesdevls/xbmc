/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

/*
 * Hades: an HDR10 or HDR10+ video adapted to the display by the player (videoscreen.hadeshdr10adapt):
 * its picture mapped to the peak of the display by the bridge, as an HDR picture that is not
 * reconstructed is mapped to SDR (dvbridge_render_plain(): the BT.2390 curve guided by the static
 * HDR10 metadata of the stream, the perceptual gamut mapping), and sent as HDR10 told that peak. For a
 * projector, or a display that maps less well than the player does. This decides, once per video,
 * from what the first picture asked says of itself and what the display is: no GL here, so that a
 * test runs it on the host.
 *
 * Automatic decides by the peak of the source: its MaxCLL where the stream gives one that can be
 * used, else the peak of its mastering display. MaxCLL is the brightest pixel of the content, the
 * mastering display only what it could show: a film mastered on a monitor of 4000 cd/m2 may have
 * nothing above 1000, and on a display of 1000 it is left as it is. The curve itself takes the peak
 * of the mastering display first and MaxCLL only where that is missing (libplacebo,
 * pl_color_space_nominal_luma_ex(), read in the libplacebo of this build): it never maps from a
 * MaxCLL that a stream gives too low, which would clip what is above it. The 99.98th percentile that
 * Hades measures of a picture exists only where native Dolby Vision is drawn, not on this way: not
 * used. Without either peak nothing is mapped (the curve would have to guess, as for the mapping to
 * SDR: PlainMappingEligible()).
 */
namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace HDR10_ADAPT
{

//! The values of videoscreen.hadeshdr10adapt
enum class Mode
{
  OFF = 0, //!< as the video is: the display maps it (the default)
  ALWAYS = 1, //!< every HDR10 and HDR10+ video that can be
  AUTOMATIC = 2, //!< only a video whose peak is above that of the display
};

enum class Verdict
{
  ADAPTED, //!< mapped to the display
  OFF, //!< the setting is off
  NOT_HDR10, //!< not a PQ picture (SDR, HLG)
  DOLBY_VISION, //!< a Dolby Vision picture (its own, or HDR10 sent as Dolby Vision): not this way
  NO_HDR10_OUTPUT, //!< the output takes no HDR10 (an SDR one maps it to SDR, as before)
  NOT_TAKEN, //!< not a picture the bridge maps: BT.2020 with its matrix, progressive, 2D
  NO_SOURCE_PEAK, //!< the stream gives neither MaxCLL nor the peak of its mastering display
  NO_DISPLAY_PEAK, //!< the display gives no peak (its EDID), and none is set for the mapping
  NOT_BRIGHTER, //!< automatic: the peak of the source is not above that of the display
  //! automatic: the video's peak is above that of the display, but the one the curve maps from (its
  //! mastering display, MaxCLL where that is missing) is not: nothing would be compressed
  NOTHING_TO_MAP,
};

//! What a picture says of itself
struct Picture
{
  bool pq = false;
  bool bt2020 = false; //!< BT.2020 primaries
  bool ncl = false; //!< ... and the BT.2020 matrix for non-constant luminance
  bool dolbyVision = false;
  bool interlaced = false;
  bool stereo = false;
  double mdl = 0; //!< the peak of its mastering display, cd/m2 (0 not given)
  double maxCll = 0; //!< its MaxCLL, cd/m2 (0 not given)
};

//! What the display is
struct Display
{
  bool hdr10Output = false; //!< the output takes HDR10 (Kodi's HDR output on, the display takes PQ)
  double peak = 0; //!< cd/m2: the one set for the mapping to the display, else its EDID's (0 none)
  bool peakSet = false; //!< ... the one set in the settings (videoscreen.hadesdvhdr10peak)
};

struct Decision
{
  Verdict verdict = Verdict::OFF;
  double sourcePeak = 0; //!< cd/m2, where one is known
  bool fromMaxCll = false; //!< ... it is the MaxCLL of the stream (else its mastering display)
  double displayPeak = 0;
};

//! A peak that the curve can take: above 0, at most the 10000 cd/m2 of PQ
constexpr bool Usable(double nits)
{
  return nits > 0 && nits <= 10000;
}

constexpr Decision Decide(Mode mode, const Picture& picture, const Display& display)
{
  Decision d;
  d.displayPeak = display.peak;
  if (Usable(picture.maxCll))
  {
    d.sourcePeak = picture.maxCll;
    d.fromMaxCll = true;
  }
  else if (Usable(picture.mdl))
    d.sourcePeak = picture.mdl;
  if (mode != Mode::ALWAYS && mode != Mode::AUTOMATIC)
    d.verdict = Verdict::OFF;
  else if (picture.dolbyVision)
    d.verdict = Verdict::DOLBY_VISION;
  else if (!picture.pq)
    d.verdict = Verdict::NOT_HDR10;
  else if (!display.hdr10Output)
    d.verdict = Verdict::NO_HDR10_OUTPUT;
  else if (!picture.bt2020 || !picture.ncl || picture.interlaced || picture.stereo)
    d.verdict = Verdict::NOT_TAKEN;
  else if (d.sourcePeak <= 0)
    d.verdict = Verdict::NO_SOURCE_PEAK;
  else if (!Usable(display.peak))
    d.verdict = Verdict::NO_DISPLAY_PEAK;
  else if (mode == Mode::AUTOMATIC && !(d.sourcePeak > display.peak))
    d.verdict = Verdict::NOT_BRIGHTER;
  // (the peak the curve maps from, as libplacebo takes it and as CDVBridgeGLES::
  // ConversionOutputAdapted() tells it: the mastering display's, else MaxCLL; at or under the
  // display's, the picture and what the display is told would be those of the video, for the GPU
  // time of drawing it, as the second independent review of 1.0 RC6 found. libplacebo clamps
  // it at 10000, which changes no verdict here: the video's peak is at most 10000 and above the
  // display's.)
  else if (mode == Mode::AUTOMATIC && !((picture.mdl > 0 ? picture.mdl : picture.maxCll) > display.peak))
    d.verdict = Verdict::NOTHING_TO_MAP;
  else
    d.verdict = Verdict::ADAPTED;
  return d;
}

/*!
 * \brief The decision of a video, decided once and read from any thread
 *
 * The renderer asks it from VideoPlayer's thread (DVBridgeConfigChanged()) and from the render thread
 * (Configure()), and the player information reads it from the GUI. The first caller of a video decides:
 * it computes the decision in local, with make(), and publishes it with release; one that comes while it
 * is being decided computes its own in local and uses it without publishing it; once it is published,
 * every caller and reader takes the published one (acquire). A new video (Reset(), any thread) makes the
 * next caller decide again, and a decision begun before it is not published for the new video.
 *
 * Everything the readers take is in one atomic word, with the state and the video it is of (a
 * generation): there is no data beside it to be read half written. The word holds what the readers use:
 * the verdict, the mode, whether the video's peak is its MaxCLL, the video's peak in cd/m2 (rounded: it
 * is shown so) and the display's as a float (the mapping takes it as one). (Hades: until the second
 * independent review of 1.0 RC6, the decision was marked decided before it was written, and read
 * with no synchronisation.)
 */
class CState
{
public:
  struct Snapshot
  {
    bool ready = false; //!< (Read()) a decision is published for this video
    Mode mode = Mode::OFF;
    Decision decision{};
  };

  //! A new video (any thread)
  void Reset()
  {
    uint64_t word = m_word.load(std::memory_order_relaxed);
    while (!m_word.compare_exchange_weak(word, Generation(Next(word)) | NONE,
                                         std::memory_order_acq_rel, std::memory_order_relaxed))
      ;
  }

  /*!
   * \brief The decision for this caller (see the class)
   * \param make Snapshot(): the decision made in local
   * \param published (may be nullptr) set where this caller's decision is the one published, to tell
   *        it once
   */
  template<typename Make>
  Snapshot Get(Make make, bool* published = nullptr)
  {
    if (published)
      *published = false;
    uint64_t word = m_word.load(std::memory_order_acquire);
    if ((word & PHASE) == READY)
      return Unpack(word);
    if ((word & PHASE) == NONE)
    {
      const uint64_t deciding = Generation(word) | DECIDING;
      if (m_word.compare_exchange_strong(word, deciding, std::memory_order_acquire,
                                         std::memory_order_acquire))
      {
        Snapshot made = make();
        made.ready = true;
        uint64_t expected = deciding;
        // (not where a new video came meanwhile: the decision is of the one before)
        if (m_word.compare_exchange_strong(expected, Pack(deciding, made), std::memory_order_release,
                                           std::memory_order_relaxed) &&
            published)
          *published = true;
        return made;
      }
      if ((word & PHASE) == READY)
        return Unpack(word);
    }
    // (another caller decides now: this one's own, not published)
    Snapshot made = make();
    made.ready = true;
    return made;
  }

  //! What is published for this video (acquire); ready false where nothing is yet
  Snapshot Read() const
  {
    const uint64_t word = m_word.load(std::memory_order_acquire);
    return (word & PHASE) == READY ? Unpack(word) : Snapshot{};
  }

  //! The video it is of (a number that changes with each Reset(); for what a thread keeps of a video)
  uint32_t Video() const
  {
    return static_cast<uint32_t>((m_word.load(std::memory_order_acquire) >> GEN_SHIFT) & GEN_MASK);
  }

  //! (for the tests) the word of a snapshot, and back
  static uint64_t PackForTest(const Snapshot& s) { return Pack(READY, s); }
  static Snapshot UnpackForTest(uint64_t word) { return Unpack(word); }

private:
  // bits 0-1 the state, 2-8 the video, 9-12 the verdict, 13-14 the mode, 15 from MaxCLL, 16-31 the
  // video's peak (cd/m2, rounded), 32-63 the display's peak (the bits of a float)
  static constexpr uint64_t PHASE = 3, NONE = 0, DECIDING = 1, READY = 2;
  static constexpr int GEN_SHIFT = 2;
  static constexpr uint64_t GEN_MASK = 127;
  static uint64_t Generation(uint64_t word) { return word & (GEN_MASK << GEN_SHIFT); }
  static uint64_t Next(uint64_t word)
  {
    return (((word >> GEN_SHIFT) + 1) & GEN_MASK) << GEN_SHIFT;
  }
  static uint64_t Pack(uint64_t generation, const Snapshot& s)
  {
    const double source = std::isfinite(s.decision.sourcePeak) && s.decision.sourcePeak > 0
                              ? std::fmin(std::round(s.decision.sourcePeak), 65535.0)
                              : 0.0;
    const float display = static_cast<float>(s.decision.displayPeak);
    uint32_t displayBits = 0;
    std::memcpy(&displayBits, &display, sizeof(displayBits));
    return Generation(generation) | READY |
           (static_cast<uint64_t>(static_cast<unsigned>(s.decision.verdict) & 15) << 9) |
           (static_cast<uint64_t>(static_cast<unsigned>(s.mode) & 3) << 13) |
           (static_cast<uint64_t>(s.decision.fromMaxCll ? 1 : 0) << 15) |
           (static_cast<uint64_t>(source) << 16) | (static_cast<uint64_t>(displayBits) << 32);
  }
  static Snapshot Unpack(uint64_t word)
  {
    Snapshot s;
    s.ready = (word & PHASE) == READY;
    s.decision.verdict = static_cast<Verdict>((word >> 9) & 15);
    s.mode = static_cast<Mode>((word >> 13) & 3);
    s.decision.fromMaxCll = ((word >> 15) & 1) != 0;
    s.decision.sourcePeak = static_cast<double>((word >> 16) & 0xFFFF);
    const uint32_t displayBits = static_cast<uint32_t>(word >> 32);
    float display = 0;
    std::memcpy(&display, &displayBits, sizeof(display));
    s.decision.displayPeak = display;
    return s;
  }
  std::atomic<uint64_t> m_word{0};
};

//! For the log: why a video is adapted or not (a fixed text)
constexpr const char* Why(Verdict verdict)
{
  switch (verdict)
  {
    case Verdict::ADAPTED:
      return "it is adapted to the display, where its renderer can draw it so (VAAPI)";
    case Verdict::OFF:
      return "the setting is off";
    case Verdict::NOT_HDR10:
      return "it is not an HDR10 (PQ) picture";
    case Verdict::DOLBY_VISION:
      return "it goes out as Dolby Vision";
    case Verdict::NO_HDR10_OUTPUT:
      return "the output takes no HDR10 (an SDR output maps HDR10 to SDR, as before)";
    case Verdict::NOT_TAKEN:
      return "it is not a picture the bridge maps (BT.2020 with its matrix, progressive, 2D)";
    case Verdict::NO_SOURCE_PEAK:
      return "the video gives neither its MaxCLL nor the peak of its mastering display";
    case Verdict::NO_DISPLAY_PEAK:
      return "the display gives no peak in its EDID, and none is set for the mapping to the display";
    case Verdict::NOT_BRIGHTER:
      return "its peak is not above that of the display";
    case Verdict::NOTHING_TO_MAP:
      return "its peak is above that of the display, but the curve maps from the peak of its "
             "mastering display, which is not: nothing would be compressed";
  }
  return "";
}

//! For the player information (hades.out.adapt): "" where nothing is to be said of it (the setting off,
//! a video that is not HDR10, an output that takes no HDR10, a picture the bridge does not map)
constexpr const char* Code(Verdict verdict, Mode mode)
{
  switch (verdict)
  {
    case Verdict::ADAPTED:
      return mode == Mode::ALWAYS ? "always" : "brighter";
    case Verdict::NOT_BRIGHTER:
      return "notbrighter";
    case Verdict::NO_SOURCE_PEAK:
    case Verdict::NO_DISPLAY_PEAK:
    case Verdict::NOTHING_TO_MAP:
      return "no";
    default:
      return "";
  }
}

} // namespace HDR10_ADAPT
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
