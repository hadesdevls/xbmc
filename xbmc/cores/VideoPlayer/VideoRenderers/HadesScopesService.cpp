/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesScopesService.h"

#include "BaseRenderer.h"
#include "HadesScopesBars.h"
#include "HadesScopesGL.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "filesystem/File.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/RenderSystemTypes.h"
#include "rendering/capture/CaptureMetadata.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "system_gl.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

extern "C"
{
#include <libavutil/pixfmt.h>
}

#ifdef HAVE_DVBRIDGE
#include "HadesScopesInput.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "settings/HadesProfilesKodi.h"
#include "utils/DisplayInfo.h"
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"
#endif

namespace HADES_SCOPES
{
std::atomic<bool> g_active{false};

namespace
{
using Clock = std::chrono::steady_clock;

int64_t NowUs()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}

//! What a pass was of, for the thread that draws it
struct Context
{
  uint64_t serial = 0;
  bool clippingPending = false;
  double seconds = -1.0;
  bool lightAsked = false; //!< the light of each picture is kept, and the curve does not say it
  Signal output;
  Signal input;
  unsigned int video = 0;
  double limitNits = 0.0;
  int triangle = -1;
  double masteringNits = 0.0;
  bool displayMaps = false;
  bool lowLatency = false;
  bool dolbyVisionMapped = false;
  bool inputComposed = false;
  Compare compare = Compare::NONE;
  Signal compareSignal;
  bool compareSceneKept = false;
  float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f;
  std::array<double, 4> place{};
  bool profilesOn = false;
  std::string profile;
  size_t profileSettings = 0;
  int intervalMs = 250;
  int density = MAX_DENSITY;
};

//! Who has the analyser open
enum Holder : unsigned
{
  DIALOG = 1,
  AFAR = 2
};
//! Only somebody afar looks: as many pictures as are taken there, and no more than so often. Where none is taken for a
//! while, one now and then
constexpr int64_t AFAR_LEAST_US = 38000;
constexpr int64_t AFAR_EVERY_US = 480000;
constexpr unsigned AFAR_AHEAD = 3; //!< passes on their way that nobody took yet: what a picture takes to get there
constexpr int64_t PICTURE_ASKED_US = 3000000;

//! The thread that makes the numbers and the pictures (alive while the analyser is open)
class CDrawer
{
public:
  ~CDrawer() { Stop(); }
  void Start()
  {
    std::unique_lock lock(m_mutex);
    if (m_thread.joinable())
      return;
    m_stop = false;
    m_late = false;
    m_last.reset();
    m_thread = std::thread([this] { Run(); });
  }
  void Stop()
  {
    {
      std::unique_lock lock(m_mutex);
      m_stop = true;
      m_queue.reset();
      m_redraw = false;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
      m_thread.join();
    std::unique_lock lock(m_mutex);
    m_last.reset();
    m_shown = Shown{};
    m_afar = Afar{};
    m_picture = AfarPicture{};
    m_late = false;
    m_ahead = 0;
  }
  //! The pass before is not drawn yet
  bool Behind()
  {
    std::unique_lock lock(m_mutex);
    return m_queue != nullptr;
  }
  //! For somebody afar: a pass is started, and whether there are not enough of them on their way
  void AfarStarted() { m_ahead++; }
  bool AfarWants() const { return m_ahead < AFAR_AHEAD; }
  void Post(std::unique_ptr<std::pair<Pass, Context>> pass)
  {
    {
      std::unique_lock lock(m_mutex);
      m_queue = std::move(pass); // (an older one not drawn yet is left: only the newest matters)
    }
    m_wake.notify_all();
  }
  void Redraw()
  {
    {
      std::unique_lock lock(m_mutex);
      m_redraw = true;
    }
    m_wake.notify_all();
  }
  void Show(const Want& want)
  {
    {
      std::unique_lock lock(m_mutex);
      if (want == m_want)
        return;
      m_want = want;
      m_redraw = true;
    }
    m_wake.notify_all();
  }
  std::vector<FilmSecond> FilmSeen(int from)
  {
    std::unique_lock lock(m_mutex);
    const auto& all = m_film.Seconds();
    return {std::ranges::lower_bound(all, from, {}, &FilmSecond::at), all.end()};
  }
  //! A state without a pass (nothing to read, no compute)
  void Say(State state, const std::string& why)
  {
    std::unique_lock lock(m_mutex);
    // A queued pass, a redraw of the last pass and a drawing already in progress
    // belong to the old picture, even if this reason was already on screen.
    ++m_epoch;
    m_queue.reset();
    m_redraw = false;
    if (m_afar.shown.state != state || m_afar.shown.why != why)
    {
      Afar unavailable;
      unavailable.shown.state = state;
      unavailable.shown.why = why;
      unavailable.generation = m_afar.generation + 1;
      m_afar = std::move(unavailable);
      AfarPicture none;
      none.generation = m_afar.generation;
      m_picture = std::move(none);
    }
    if (m_shown.state == state && m_shown.why == why)
      return;
    Shown unavailable;
    unavailable.state = state;
    unavailable.why = why;
    unavailable.generation = m_shown.generation + 1;
    m_shown = std::move(unavailable);
  }
  //! Frames late for more than a second (Cadence::Late()), or no longer: what is shown is said to be
  //! from before them, until a pass is drawn
  void Late(bool late)
  {
    std::unique_lock lock(m_mutex);
    m_late = late;
    if (m_afar.shown.late != late)
    {
      m_afar.shown.late = late;
      m_afar.generation++;
    }
    if (m_shown.late == late)
      return;
    m_shown.late = late;
    m_shown.generation++;
  }
  bool Take(Shown& shown, uint64_t generation)
  {
    std::unique_lock lock(m_mutex);
    if (m_shown.generation == generation)
      return false;
    shown = m_shown;
    return true;
  }
  bool TakeAfar(Afar& afar, uint64_t generation)
  {
    std::unique_lock lock(m_mutex);
    if (m_afar.generation == generation)
      return false;
    afar = m_afar;
    m_ahead = 0;
    return true;
  }
  bool TakePicture(AfarPicture& picture, uint64_t generation)
  {
    std::unique_lock lock(m_mutex);
    if (m_picture.generation == generation || m_picture.now.pixels.empty())
      return false;
    picture = m_picture;
    m_ahead = 0;
    return true;
  }
  //! The light of a picture, for those who look at them one by one (CLastPictures)
  std::function<void(double seconds, const CurveLight& light)> m_light;
  std::atomic<unsigned> m_for{0}; //!< who looks (Holder): what is made is only what one of them needs

private:
  void Run()
  {
    uint64_t lastEpoch = 0;
    while (true)
    {
      uint64_t epoch;
      std::unique_ptr<std::pair<Pass, Context>> pass;
      {
        std::unique_lock lock(m_mutex);
        m_wake.wait(lock, [this] { return m_stop || m_queue || m_redraw; });
        if (m_stop)
          return;
        epoch = m_epoch;
        pass = std::move(m_queue);
        m_redraw = false;
      }
      if (epoch != lastEpoch)
      {
        // Only the worker touches the raw counters and what it made of them while running.
        m_last.reset();
        m_scale.Clear();
        m_verdict.Clear();
        lastEpoch = epoch;
      }
      if (pass)
      {
        Add(*pass);
        m_last = std::move(pass);
      }
      if (m_last)
        Draw(*m_last, epoch);
    }
  }

  //! What a pass says, once: another view, or another size of it, only draws it again
  void Add(const std::pair<Pass, Context>& item)
  {
    const auto& [p, c] = item;
    const uint32_t* out = p.outputCounts.data();
    const uint32_t* in = p.hasInput ? p.inputCounts.data() : nullptr;
    Shown s;
    s.state = State::MEASURED;
    s.output = c.output;
    s.input = c.input;
    s.hasInput = p.hasInput;
    s.displayMaps = c.displayMaps;
    s.lowLatency = c.lowLatency;
    s.dolbyVisionMapped = c.dolbyVisionMapped;
    s.inputComposed = p.hasInput && c.inputComposed;
    s.limitNits = c.limitNits;
    s.triangle = c.triangle;
    s.masteringNits = c.masteringNits;
    // Read each histogram once.
    s.outStats = StatsOf(out, c.output);
    s.inStats = in ? StatsOf(in, c.input) : Stats{};
    // (a comparison drawn aside counts only where it came back with the pass)
    s.compare = c.compare == Compare::MEASURED && !p.hasCompare ? Compare::NONE : c.compare;
    if (s.compare == Compare::MEASURED)
    {
      s.compareSignal = c.compareSignal;
      s.compareStats = StatsOf(p.compareCounts.data(), c.compareSignal);
      s.compareSceneKept = c.compareSceneKept;
    }
    s.gpuMs = p.gpuUs >= 0.0 ? p.gpuUs / 1000.0 : -1.0;
    s.cpuMs = p.cpuUs / 1000.0;
    s.intervalMs = c.intervalMs;
    s.density = c.density;
    s.samples = static_cast<int>(s.outStats.samples);
    s.profilesOn = c.profilesOn;
    s.profile = c.profile;
    s.profileSettings = c.profileSettings;
    s.clippingPending = c.clippingPending;
    s.videoX1 = c.x1;
    s.videoY1 = c.y1;
    s.videoX2 = c.x2;
    s.videoY2 = c.y2;
    s.place = c.place;
    // Never join different signals. A picture that is held is measured again, and is the same one.
    const Context* old = m_last ? &m_last->second : nullptr;
    const bool same = old && old->output == c.output && old->displayMaps == c.displayMaps &&
                      old->lowLatency == c.lowLatency && old->input == c.input && m_last->first.hasInput == p.hasInput;
    const bool held = same && c.serial != 0 && c.serial == old->serial && !old->clippingPending;
    if (!same)
    {
      m_scale.Clear();
      m_verdict.Clear();
    }
    // (another film starts with nothing seen, though its own first pictures are not kept yet)
    if (c.video != m_filmOf)
    {
      std::unique_lock lock(m_mutex);
      m_film.Clear();
      m_filmOf = c.video;
    }
    if (s.outStats.valid)
    {
      const double most = std::max(s.outStats.peakNits, s.inStats.valid ? s.inStats.peakNits : 0.0);
      if (!held)
        m_seconds += c.intervalMs / 1000.0;
      s.scale.percent = !c.output.Hdr() && (!in || !c.input.Hdr());
      s.scale.topNits = m_scale.Take(most, c.limitNits, m_seconds);
      // the light that each light of the film has become. The display maps native Dolby Vision itself: what goes to it
      // is the film, and what it makes of it nobody here sees
      if (in && s.inStats.valid)
      {
        m_curve = CurveNumbers(in, c.input, out, c.output);
        s.lines = LinesOf(m_curve, in, c.input, c.output, s.scale);
        Verdict now = VerdictOf(m_curve);
        if (s.scale.percent)
          now.from = s.scale.At(s.scale.Of(c.input, now.from));
        if (now.told == Told::SAME && c.input.Hdr() == c.output.Hdr())
          Settle(s.inStats, s.outStats);
        // (HDR10 as it comes: what the display does with what it cannot show is its own)
        if (now.told == Told::SAME && c.output.Hdr() && c.limitNits > 0.0 && s.outStats.peakNits > 1.05 * c.limitNits)
          now = {Told::BEYOND, c.limitNits};
        s.verdict = m_verdict.Take(now, m_seconds);
      }
      else
        m_curve.clear();
      const bool film = in && s.inStats.valid;
      s.shares = SharesOf(film ? in : out, film ? c.input : c.output, c.masteringNits);
      constexpr std::array<Primaries, 3> GAMUTS{Primaries::BT709, Primaries::P3D65, Primaries::BT2020};
      for (size_t i = 0; i < GAMUTS.size(); ++i)
      {
        s.outInside[i] = InsidePercent(out, GAMUTS[i]);
        if (film)
          s.inInside[i] = InsidePercent(in, GAMUTS[i]);
      }
      m_detail = c.clippingPending ? Detail{} : DetailOf(out, p.output, film ? in : nullptr, c.input);
      if (m_detail.compared)
        s.lostPercent = m_detail.lostPercent;
      s.anyMarks = m_detail.any;
      // (bars seen and not yet sure: the averages have them in)
      if (c.lightAsked && !held && m_light)
      {
        CurveLight light;
        light.film = static_cast<float>(film ? s.inStats.peakNits : c.displayMaps && !c.lowLatency ? s.outStats.peakNits : -1.0);
        light.shown = c.displayMaps && !c.lowLatency ? -1.0f : static_cast<float>(s.outStats.peakNits);
        light.counted = -1.0f;
        m_light(c.seconds, light);
      }
      if (!c.clippingPending && !held)
      {
        HistoryPoint point;
        point.outPeak = static_cast<float>(s.outStats.peakNits);
        point.outAverage = static_cast<float>(AverageOf(c.output, s.outStats));
        if (film)
        {
          point.inPeak = static_cast<float>(s.inStats.peakNits);
          point.inAverage = static_cast<float>(AverageOf(c.input, s.inStats));
        }
        point.second = c.seconds;
        std::unique_lock lock(m_mutex);
        // (in percent, where nothing of it is in HDR: the past stays where it was drawn)
        if (s.scale.percent && !m_filmOut.Hdr() && m_filmOut != c.output)
          m_film.Rescale(m_filmOut, c.output);
        m_filmOut = c.output;
        m_film.Add(point);
      }
    }
    if (!m_film.Seconds().empty())
    {
      s.filmPeak = m_film.Peak(true) > 0.0 ? m_film.Peak(true) : -1.0;
      s.filmAverage = m_film.Average(true, c.input);
      s.shownPeak = m_film.Peak(false);
      s.shownAverage = m_film.Average(false, c.output);
      s.seenSeconds = static_cast<int>(m_film.Seconds().size());
      s.lastSecond = m_film.Seconds().back().at;
    }
    s.filmScale.percent = s.scale.percent;
    s.filmScale.topNits = AutoScale::StepFor(std::max(s.filmPeak, s.shownPeak), c.limitNits);
    m_made = std::move(s);
  }

  void Draw(const std::pair<Pass, Context>& item, uint64_t epoch)
  {
    const Pass& p = item.first;
    const Context& c = item.second;
    if (m_for & AFAR)
      TellAfar(p, m_made, c.seconds, epoch);
    if (!(m_for & DIALOG))
      return;
    Shown s = m_made;
    Want want;
    {
      std::unique_lock lock(m_mutex);
      want = m_want;
    }
    if (want.fixedScale)
    {
      s.scale.topNits = s.filmScale.topNits = AutoScale::STEPS.back();
      if (p.hasInput && !m_curve.empty())
        s.lines = LinesOf(m_curve, p.inputCounts.data(), c.input, c.output, s.scale);
    }
    const uint32_t* out = p.outputCounts.data();
    const uint32_t* in = p.hasInput && s.inStats.valid ? p.inputCounts.data() : nullptr;
    auto made = std::make_shared<Drawn>();
    if (s.outStats.valid)
    {
      if (const auto [w, h] = want.Of(Graph::LIGHT); w > 0 && h > 0)
      {
        const LightRows rows = RowsOfLight(h, in != nullptr);
        if (in)
        {
          made->film.Reset(w, rows.side);
          DrawShape(made->film, ShapeOf(in, c.input, s.scale, w), true, 0.8);
          made->moved.Reset(w, rows.between);
          made->stay.Reset(w, 1);
          DrawLines(made->moved, made->stay, s.lines, want.wide);
        }
        else if (s.displayMaps && !s.lowLatency)
        {
          // what goes to a display that maps it is the film
          made->film.Reset(w, rows.side);
          DrawShape(made->film, ShapeOf(out, c.output, s.scale, w), true, 0.8);
        }
        if (in || !s.displayMaps || s.lowLatency)
        {
          made->display.Reset(w, rows.side);
          const double reach = ReachOf(c.output, c.limitNits, s.scale);
          DrawShape(made->display, ShapeOf(out, c.output, s.scale, w), !in, 1.0,
                    reach > 0.0 ? s.scale.Of(c.output, reach) : 1.0);
        }
      }
      made->mode = want.mode;
      if (const auto [w, h] = want.Of(Graph::WAVE); w > 0 && h > 0)
        DrawWave(made->wave, out, c.output, s.scale, want.mode, h);
      if (want.Of(Graph::COLOURS).first > 0)
        DrawCells(made->cells, out, in);
      if (const auto [w, h] = want.Of(Graph::FILM); w > 0 && h > 0)
      {
        const FilmKey key{m_filmOf,
                          {w, h},
                          s.filmPeak >= 0.0,
                          s.filmScale.percent,
                          s.filmScale.topNits,
                          std::max(want.length, s.lastSecond + 1.0),
                          m_film.Seconds().size(),
                          c.input,
                          c.output};
        const auto now = std::chrono::steady_clock::now();
        if (!m_whole || !(key == m_wholeOf) || (m_film.Changes() != m_wholeChanges && now - m_wholeAt >= WHOLE_EVERY))
        {
          auto whole = std::make_shared<WholeFilm>();
          whole->serial = ++m_wholeSerial;
          if (key.film)
            whole->filmPeak.Reset(w, h);
          whole->displayPeak.Reset(w, h);
          whole->average.Reset(w, h);
          DrawFilm(whole->filmPeak, whole->displayPeak, whole->average, m_film.Seconds(), c.input, c.output, s.filmScale,
                   key.length);
          m_whole = std::move(whole);
          m_wholeOf = key;
          m_wholeChanges = m_film.Changes();
          m_wholeAt = now;
        }
        made->whole = m_whole;
      }
      else
        m_whole.reset();
      if (const auto [w, h] = want.Of(Graph::MARKS); w > 0 && h > 0 && m_detail.any)
      {
        made->marks.Reset(w, h);
        DrawMarks(made->marks, m_detail, 6);
      }
    }
    s.drawn = std::move(made);
    std::unique_lock lock(m_mutex);
    if (m_stop || epoch != m_epoch)
      return;
    s.late = m_late;
    s.generation = m_shown.generation + 1;
    m_shown = std::move(s);
  }

  //! What somebody afar looks at: numbers, and the picture where this pass brought it
  void TellAfar(const Pass& p, const Shown& s, double seconds, uint64_t epoch)
  {
    Afar afar;
    afar.shown = s;
    afar.seconds = seconds;
    const uint32_t* out = p.outputCounts.data();
    afar.numbers.wave = WaveNumbers(out, WAVE_PLANES);
    afar.numbers.histogram = HistogramNumbers(out);
    if (p.hasInput)
    {
      afar.numbers.histogramIn = HistogramNumbers(p.inputCounts.data());
      afar.numbers.curve = m_curve;
    }
    afar.numbers.chart = ChartNumbers(out);
    std::vector<uint8_t> clipped;
    if (!p.small[0].pixels.empty() && !s.clippingPending && (!s.displayMaps || s.lowLatency))
    {
      clipped = ClipNumbers(out, p.output);
      if (s.lostPercent > 0.0)
        AddLost(clipped, m_detail);
    }
    const std::array rows{static_cast<float>(p.output.clipFirst) / static_cast<float>(std::max(p.output.height, 1)),
                          static_cast<float>(p.output.clipEnd) / static_cast<float>(std::max(p.output.height, 1))};
    std::unique_lock lock(m_mutex);
    if (m_stop || epoch != m_epoch)
      return;
    afar.shown.late = m_late;
    afar.generation = m_afar.generation + 1;
    m_afar = std::move(afar);
    if (p.small[0].pixels.empty())
      return;
    // (the number of its numbers: who stops at a picture stops at what was measured in it)
    m_picture = {m_afar.generation, p.small[0], p.small[1], std::move(clipped), rows};
  }

  std::mutex m_mutex;
  std::condition_variable m_wake;
  std::thread m_thread;
  bool m_stop = false;
  bool m_redraw = false;
  uint64_t m_epoch = 0; //!< Protected by m_mutex, independent of display notifications.
  bool m_late = false; //!< Late()
  std::atomic<unsigned> m_ahead{0}; //!< passes started for somebody afar since one was taken
  std::unique_ptr<std::pair<Pass, Context>> m_queue;
  std::unique_ptr<std::pair<Pass, Context>> m_last; //!< (the drawing thread's own)
  // only the worker's: what was made of m_last
  Shown m_made;
  std::vector<std::array<float, 2>> m_curve;
  Detail m_detail;
  AutoScale m_scale;
  SteadyVerdict m_verdict;
  double m_seconds = 0.0; //!< measured, of a picture that moves: the clock of m_scale
  FilmLight m_film; //!< written with m_mutex, by the worker alone. It outlives a window that closes
  unsigned int m_filmOf = 0; //!< the video of m_film
  Signal m_filmOut; //!< the output of its last second
  //! What the graph of m_film was drawn for: it is drawn again at once where this changes (a second more of the film too),
  //! and otherwise, while its last second grows, every so often
  struct FilmKey
  {
    unsigned int video = 0;
    std::pair<int, int> size{};
    bool film = false;
    bool percent = false;
    double topNits = 0.0;
    double length = 0.0;
    size_t seconds = 0;
    Signal input;
    Signal output;
    bool operator==(const FilmKey&) const = default;
  };
  static constexpr std::chrono::milliseconds WHOLE_EVERY{250};
  std::shared_ptr<const WholeFilm> m_whole; //!< (the drawing thread's own, as the rest of these)
  FilmKey m_wholeOf;
  uint64_t m_wholeChanges = 0;
  uint64_t m_wholeSerial = 0; //!< (never again the same while the program runs)
  std::chrono::steady_clock::time_point m_wholeAt;
  Want m_want;
  Shown m_shown;
  Afar m_afar;
  AfarPicture m_picture;
};

//! What the frames of the film leave (render thread): known before anybody looks
FilmRoom g_room;

//! The render thread's side
struct Service
{
  std::atomic<bool> open{false}; //!< for anybody (drawer.m_for)
  std::atomic<bool> used{false}; //!< since Kodi started
  int64_t passAt = 0; //!< of the last pass that was started
  std::mutex sizeLock;
  CSmallSize size; //!< of the small picture: AskPicture() (sizeLock)
  size_t sizeNow = 0; //!< ... of the last pass that gave it
  uint64_t strained = 0; //!< the frames late that the cadence knew of when it was made
  bool pictureNow = false; //!< this frame's does
  uint64_t serial = 0; //!< the picture of this frame (Drawing())
  std::atomic<int64_t> lastAsked{INT64_MIN / 2}; //!< AskLastPictures(): when
  std::mutex lastLock;
  CLastPictures last; //!< (lastLock)
  uint64_t lastSerial = 0; //!< of the last picture that went into it
  bool lastOfCurve = false; //!< ... from the curve
  std::unique_ptr<CEngine> engine; //!< made on the render thread, at its first frame open
  bool failed = false;
  std::string why;
  Cadence cadence;
  std::optional<unsigned int> stoppedIn; //!< the video where a late frame stopped it for somebody afar alone
  bool decided = false; //!< this frame asked the cadence
  bool saidLate = false; //!< the drawer was told that frames are late (CDrawer::Late())
  bool due = false;
  bool inputMeasured = false;
  int64_t frameStart = 0; //!< the time of the render thread spent on this frame's pass
  double inputUs = 0.0;
  Signal inputSignal;
  //! PictureShown() of the last frame shown: the input is measured before its own frame says it
  std::pair<double, double> picture{0.0, 1.0};
  //! of this frame (TapAside()): the input is the picture of Dolby Vision as composed; the comparison;
  //! Low-Latency
  bool inputComposed = false;
  Compare compare = Compare::NONE;
  Signal compareSignal;
  bool compareSceneKept = false;
  bool lowLatency = false;
  //! lets go of what the window system keeps for TapAside() (its pictures drawn aside), with the engine
  std::function<void()> asideRelease;
  std::map<uint64_t, Context> contexts;
  //! What this frame's pass is of, from TapOutput() to Delivered()
  struct Taken
  {
    Context context;
    double cpuUs = 0.0;
  };
  std::optional<Taken> taken;
  CDrawer drawer;
  double gpuSum = 0.0;
  double withFrameSum = 0.0;
  double cpuSum = 0.0;
  uint64_t timed = 0;
  uint64_t back = 0;
#ifdef HAVE_DVBRIDGE
  //! its own notice of the periods whose GPU time was lost (CGpuDisjoint, of the window system)
  KODI::WINDOWING::GBM::CGpuDisjoint::Reader disjoint;
#endif

  void Unavailable(State state, const std::string& reason)
  {
    // Fences can still return. Keep collecting their costs, but no picture
    // from before this transition can supply a matching context.
    contexts.clear();
    taken.reset();
    drawer.Say(state, reason);
    // (the light of the last pictures is not measured: it goes on while the measuring rests for the film's sake)
    if (state == State::STOPPED)
      return;
    const std::lock_guard lock(lastLock);
    last.Clear();
  }

  // A seek can leave the last picture on screen until a new frame is ready. Clear the
  // counters before collecting, then wait for a picture actually added after the flush.
  unsigned int videoNumber = 0;
  uint64_t discardedThrough = 0;
  bool Current(unsigned int video, uint64_t serial, uint64_t boundary)
  {
    if (video != videoNumber || boundary != discardedThrough)
    {
      if (cadence.Cut(video != videoNumber, decided))
        stoppedIn.reset();
      if (video != videoNumber)
        g_room.Another();
      videoNumber = video;
      discardedThrough = boundary;
      Unavailable(State::WAITING, "");
    }
    return serial > boundary;
  }

  Service()
  {
    drawer.m_light = [this](double seconds, const CurveLight& light)
    {
      const std::lock_guard lock(lastLock);
      last.Add(seconds, light);
    };
  }
  ~Service()
  {
    // (at exit there may be no GL context: whatever is left is the process's to free)
    (void)engine.release();
  }
};

Service& Get()
{
  static Service service;
  return service;
}


double PeriodUs()
{
  const float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  return fps > 1.0f ? 1e6 / static_cast<double>(fps) : 1e6 / 60.0;
}

//! What a frame of the film takes of the GPU; less than 0: not known
double FilmUs()
{
  return g_room.Film() * 1000.0;
}

//! The number of the video that plays
unsigned int VideoNow()
{
#ifdef HAVE_DVBRIDGE
  return DVBRIDGE::VideoNumber();
#else
  return 0;
#endif
}

bool Paused()
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto player = components.GetComponent<CApplicationPlayer>();
  return player && player->IsPausedPlayback();
}

//! Asks the cadence once a frame: true where this frame measures
bool Decide(Service& s)
{
  if (s.decided)
    return s.due;
  s.decided = true;
  s.due = false;
  if (!s.engine || s.failed)
    return false;
  const bool afar = s.drawer.m_for == AFAR;
  if (afar && s.stoppedIn == VideoNow())
    s.cadence.Wary();
  Cadence::Tick tick;
  tick.now = NowUs();
  tick.periodUs = PeriodUs();
  tick.paused = Paused();
  if (s.drawer.m_for & AFAR)
    s.engine->WantSmall();
  tick.ready = s.engine->Ready();
  tick.busy = s.engine->Busy() || s.drawer.Behind();
  tick.picture = s.serial;
  tick.wanted = !afar || tick.now - s.passAt >= (s.drawer.AfarWants() ? AFAR_LEAST_US : AFAR_EVERY_US);
  tick.afar = afar;
  tick.filmUs = FilmUs();
  tick.ahead = g_room.Ahead();
  const Cadence::Skip skip = s.cadence.Frame(tick);
  if (!s.engine->Initialised())
  {
    // (a program that did not link: Ready() let everything go)
    s.failed = true;
    s.why = "a compute shader did not link";
    CLog::Log(LOGWARNING, "Hades: the video analyser cannot measure on this GPU: {}", s.why);
    s.Unavailable(State::NO_COMPUTE, s.why);
    return false;
  }
  if (skip == Cadence::Skip::STOPPED)
  {
    s.Unavailable(State::STOPPED, "");
    if (afar && s.cadence.StoppedNow())
      s.stoppedIn = VideoNow();
  }
  // frames late for more than a second: the dialog says that what it shows is from before them
  if (s.cadence.Late(tick.now) != s.saidLate)
  {
    s.saidLate = !s.saidLate;
    s.drawer.Late(s.saidLate);
  }
  s.due = skip == Cadence::Skip::NONE;
  if (s.due)
  {
    const std::lock_guard lock(s.sizeLock);
    // (a frame that came late since the last one that was large: the film goes first)
    if (s.sizeNow && s.cadence.Lates() != s.strained)
      s.size.Costly(s.sizeNow, tick.now);
    const auto size = s.drawer.m_for & AFAR ? s.size.Now(tick.now) : std::nullopt;
    s.strained = s.cadence.Lates();
    s.sizeNow = size.value_or(0);
    s.pictureNow = size.has_value() && (s.drawer.AfarWants() || tick.now - s.passAt >= AFAR_EVERY_US);
    if (s.pictureNow || afar)
    {
      s.passAt = tick.now;
      s.drawer.AfarStarted();
    }
  }
  return s.due;
}

void EndFrame(Service& s)
{
  s.decided = false;
  s.due = false;
  s.inputMeasured = false;
  s.inputUs = 0.0;
  s.inputComposed = false;
  s.compare = Compare::NONE;
  s.compareSceneKept = false;
  s.lowLatency = false;
  s.pictureNow = false;
}

//! The engine and everything of the analyser on the GPU let go (the render thread, with the context)
void LetGo(Service& s)
{
  if (s.engine)
    s.engine->Release();
  s.engine.reset();
  s.contexts.clear();
  s.taken.reset();
  if (s.asideRelease)
  {
    s.asideRelease();
    s.asideRelease = nullptr;
  }
  g_active = false;
}

//! The input of this frame from its planes (or a picture drawn aside: compare, into the comparison's
//! counters), in the part of it shown, without the black bars that the output of the frame before had;
//! false: nothing measured
bool MeasureIn(Service& s, const InputSource& in, const Signal& signal, bool compare)
{
  const int density = std::min(s.cadence.Density(), MaxDensityFor(in.x1 - in.x0));
  Params p = ParamsOf(signal, density, RowsFor(density, in.x1 - in.x0, in.y1 - in.y0), 0.0);
  ClipShown(p, s.picture.first, s.picture.second);
  return s.engine->MeasureInput(in, p, compare);
}

//! Where the picture is between its black bars, from 0 to 1 of the rows of it that are shown
std::pair<double, double> PictureShown(CBaseRenderer& renderer, CGraphicContext& gfx)
{
  CRect source, dest, view;
  renderer.GetVideoRect(source, dest, view);
  const float y0 = std::max(0.0f, std::floor(dest.y1 + 0.5f));
  const float y1 = std::min(static_cast<float>(gfx.GetHeight()), std::floor(dest.y2 + 0.5f));
  if (!(y1 > y0) || !renderer.BarsMeasured() || renderer.GetOrientation() != 0 ||
      gfx.GetStereoView() != RenderStereoView::OFF)
    return {0.0, 1.0};
  Params p;
  p.height = static_cast<int>(y1 - y0);
  float first = y0, end = y1;
  ClipPicture(p, first, end, {source.x1, source.y1, source.x2, source.y2}, {dest.x1, dest.y1, dest.x2, dest.y2},
              renderer.SubtitleBarsTop(), renderer.SubtitleBars());
  const auto shown = [&](float y) { return static_cast<double>((y - y0) / (y1 - y0)); };
  return {shown(first), shown(end)};
}

//! The light of the picture that was just drawn, once each, while somebody looks at them one by one
//! \return whether it is asked for and the curve does not say it: what is measured does then
bool KeepLight(Service& s, CWinSystemBase& ws, uint64_t serial, double seconds)
{
#ifdef HAVE_DVBRIDGE
  if (NowUs() - s.lastAsked > PICTURE_ASKED_US || seconds < 0.0)
    return false;
  if (serial == s.lastSerial)
    return !s.lastOfCurve;
  s.lastSerial = serial;
  s.lastOfCurve = false;
  if (auto* gbm = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(&ws))
    if (const auto light = gbm->LightOfCurve())
    {
      s.lastOfCurve = true;
      const std::lock_guard lock(s.lastLock);
      s.last.Add(seconds, *light);
    }
  return !s.lastOfCurve;
#else
  return false;
#endif
}

Signal OutputSignal(CWinSystemBase& ws, double& limitNits)
{
  const ImageColorMetadata color = KODI::RENDERING::CAPTURE::GetOutputColorMetadata(ws);
  Signal s;
  s.primaries = color.primaries == AVCOL_PRI_BT2020 ? Primaries::BT2020 : Primaries::BT709;
  s.limited = color.range == AVCOL_RANGE_MPEG;
  s.limitedBits = color.rangeBits;
  s.transfer = color.transfer == AVCOL_TRC_SMPTE2084      ? Transfer::PQ
               : color.transfer == AVCOL_TRC_ARIB_STD_B67 ? Transfer::HLG
                                                          : Transfer::SDR;
  limitNits = 0.0;
#ifdef HAVE_DVBRIDGE
  // SDR figures in IRE use the codes as before. A history shared with HDR and a profile
  // comparison also need the light those codes represent, from this picture's conversion.
  if (s.transfer == Transfer::SDR)
  {
    if (ws.GetColorimetry() == KODI::UTILS::Colorimetry::DCI_P3_RGB_D65)
      s.primaries = Primaries::P3D65;
    if (const auto* gbm = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(&ws))
      if (const auto target = gbm->DrawnSdrTarget())
        s.SetSdrTarget(target->first, target->second);
  }
  // the peak the display declares (its HDR static metadata), as the player information has it
  if (s.transfer == Transfer::PQ)
    if (const auto* gbm = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbm*>(&ws))
      if (const auto info = gbm->DeclaredDisplay())
        limitNits = static_cast<double>(info->DesiredContentMaxLuminance());
#endif
  return s;
}

//! Which colours the display has, where it says: a TV with Dolby Vision declares its primaries for who maps to it
int DisplayTriangle([[maybe_unused]] const CWinSystemBase& ws)
{
#ifdef HAVE_DVBRIDGE
  if (const auto* gbm = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbm*>(&ws))
    if (const auto info = gbm->DeclaredDisplay())
    {
      const auto& dv = info->GetDolbyVideoBlock();
      return dv.valid ? TriangleOf({dv.redX, dv.redY, dv.greenX, dv.greenY, dv.blueX, dv.blueY}) : -1;
    }
#endif
  return -1;
}

void Log(Service& s, const char* when)
{
  const Cadence& c = s.cadence;
  CLog::Log(LOGINFO,
            "Hades: the video analyser {}: {} frames, {} passes ({} back), skipped: {} waiting, {} after "
            "a late frame, {} busy, {} not ready, {} stopped, {} without time; {} late frames; a pass "
            "{:.2f} ms on the GPU ({} timed), {:.2f} of them with its frame, {:.2f} ms on the render thread; a frame of the "
            "film {:.2f} ms; {} columns a waveform column, one of {} pictures, one every {} ms",
            when, c.Frames(), c.Passes(), s.back, c.Skipped(Cadence::Skip::WAIT),
            c.Skipped(Cadence::Skip::LATE), c.Skipped(Cadence::Skip::BUSY),
            c.Skipped(Cadence::Skip::NOT_READY), c.Skipped(Cadence::Skip::STOPPED),
            c.Skipped(Cadence::Skip::NO_ROOM), c.Lates(),
            s.timed ? s.gpuSum / s.timed / 1000.0 : -1.0, s.timed, s.timed ? s.withFrameSum / s.timed / 1000.0 : -1.0,
            s.back ? s.cpuSum / s.back / 1000.0 : 0.0, g_room.Film(), c.Density(), Cadence::STEPS[c.StepNow()].every,
            c.Interval() / 1000);
}
} // namespace

//! There where the analyser was opened once: who never looks at it waits for nothing of it (Prepare())
constexpr const char* USED_FILE = "special://masterprofile/hades-analyser-used";

static void OpenFor(Holder who)
{
  Service& s = Get();
  if (s.drawer.m_for & who)
    return;
  if (!s.used.exchange(true) && !XFILE::CFile::Exists(USED_FILE))
    if (XFILE::CFile file; file.OpenForWrite(USED_FILE, true))
      file.Close();
  s.drawer.m_for |= who;
  if (s.open)
  {
    // (somebody has it open already: what was measured last is made for this one too)
    s.drawer.Redraw();
    return;
  }
  s.cadence = Cadence();
  s.saidLate = false;
  s.failed = false;
  s.why.clear();
  s.contexts.clear();
  s.gpuSum = s.withFrameSum = s.cpuSum = 0.0;
  s.passAt = 0;
  s.timed = s.back = 0;
  EndFrame(s);
  s.drawer.Start();
  s.open = true;
  g_active = true;
  CLog::Log(LOGINFO, "Hades: the video analyser is open{}", who == AFAR ? " for a phone" : "");
}

static void CloseFor(Holder who)
{
  Service& s = Get();
  if (!(s.drawer.m_for & who))
    return;
  s.drawer.m_for &= ~static_cast<unsigned>(who);
  if (s.drawer.m_for)
    return;
  s.open = false;
  Log(s, "is closed");
  s.drawer.Stop();
  // its GL objects are let go here where this is the render thread, else at its next frame
  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
    LetGo(s);
}

void Open()
{
  OpenFor(DIALOG);
}

void Close()
{
  CloseFor(DIALOG);
}

void OpenAfar()
{
  OpenFor(AFAR);
}

void CloseAfar()
{
  CloseFor(AFAR);
}

bool IsOpenAfar()
{
  return (Get().drawer.m_for & AFAR) != 0;
}

void AskPicture(size_t size)
{
  Service& s = Get();
  const std::lock_guard lock(s.sizeLock);
  s.size.Ask(size, NowUs());
}

void AskLastPictures()
{
  Get().lastAsked = NowUs();
}

bool TakeLastPictures(double last, double& from, std::vector<uint8_t>& coded)
{
  Service& s = Get();
  const std::lock_guard lock(s.lastLock);
  from = s.last.From(last);
  coded = s.last.Coded(last);
  return !coded.empty();
}

bool TakeAfar(Afar& afar, uint64_t generation)
{
  return Get().drawer.TakeAfar(afar, generation);
}

bool TakePicture(AfarPicture& picture, uint64_t generation)
{
  return Get().drawer.TakePicture(picture, generation);
}

std::vector<FilmSecond> FilmSeen(int from)
{
  return Get().drawer.FilmSeen(from);
}

void Show(const Want& want)
{
  Get().drawer.Show(want);
}

bool Take(Shown& shown, uint64_t generation)
{
  return Get().drawer.Take(shown, generation);
}

void Prepare()
{
  Service& s = Get();
  if (s.open || s.engine || CEngine::HasPrograms())
    return;
  if (!s.used && !XFILE::CFile::Exists(USED_FILE))
    return;
  const int64_t start = NowUs();
  CEngine engine;
  std::string why;
  if (!engine.Init(why))
    return;
  engine.WantSmall();
  constexpr int64_t MOST_US = 1000000;
  while (engine.Initialised() && !engine.Ready() && NowUs() - start < MOST_US)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  // a pass of a picture of its own, so that nothing is left for the first one of the film
  constexpr int WIDTH = 512, HEIGHT = 288;
  GLint read = 0, draw = 0, texture = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  GLuint picture = 0, framebuffer = 0;
  glGenTextures(1, &picture);
  glBindTexture(GL_TEXTURE_2D, picture);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB10_A2, WIDTH, HEIGHT);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture, 0);
  if (engine.Initialised() && engine.Ready() && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
  {
    OutputSource out;
    out.framebuffer = framebuffer;
    out.x1 = WIDTH;
    out.y1 = HEIGHT;
    const Signal signal;
    engine.AskSmall(SmallOf(signal, WIDTH, HEIGHT, 0.0), false);
    if (engine.Take(out, ParamsOf(signal, 1, RowsFor(1, WIDTH, HEIGHT), 0.0)) && engine.Count(0.0))
      glFinish();
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
  glDeleteFramebuffers(1, &framebuffer);
  glDeleteTextures(1, &picture);
  CLog::Log(LOGINFO, "Hades: the programs of the video analyser were made before the video, in {} ms",
            (NowUs() - start) / 1000);
}

void TapOutput(CBaseRenderer& renderer, uint64_t serial, uint64_t boundary, double seconds)
{
  Service& s = Get();
  if (!s.open)
  {
    // closed elsewhere than on the render thread: let go of what is left, here
    LetGo(s);
    return;
  }
  CWinSystemBase* ws = CServiceBroker::GetWinSystem();
  if (!ws)
    return;
  CGraphicContext& gfx = ws->GetGfxContext();
  // (3D drawn a view at a time: the left one)
  if (gfx.GetStereoView() == RenderStereoView::RIGHT)
    return;
  const int64_t start = NowUs();
  if (!s.engine && !s.failed)
  {
    s.engine = std::make_unique<CEngine>();
    if (!s.engine->Init(s.why))
    {
      s.failed = true;
      s.engine.reset();
      CLog::Log(LOGWARNING, "Hades: the video analyser cannot measure on this GPU: {}", s.why);
      s.Unavailable(State::NO_COMPUTE, s.why);
      return;
    }
    CLog::Log(LOGINFO, "Hades: the video analyser measures with OpenGL ES 3.1 compute ({}timed)",
              s.engine->Timed() ? "" : "not ");
    if (!s.engine->Timed())
      s.cadence.Untimed();
#ifdef HAVE_DVBRIDGE
    // (no period before its first timers is its own)
    if (const auto* gbm = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(ws))
      gbm->GpuDisjointJoin(s.disjoint);
#endif
  }
  if (s.failed)
    return;
  // a period whose time the GPU lost makes the times in flight useless: the state is read once a frame
  // by the window system for every reader of GPU times, so that none takes another's notice
  if (s.engine->Timed())
  {
    bool lost = true;
#ifdef HAVE_DVBRIDGE
    if (auto* gbm = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(ws))
      lost = gbm->GpuDisjointLost(s.disjoint);
#endif
    if (lost)
      s.engine->TimesLost();
  }
  const unsigned int video = VideoNow();
  const bool ownPlane = renderer.VideoBypassesFramebuffer();
  const bool current = !ownPlane && s.Current(video, serial, boundary);
  if (ownPlane)
    s.Unavailable(State::OWN_PLANE, "");
  // the passes back (never waited for)
  Pass pass;
  while (s.engine->Collect(pass))
  {
    s.back++;
    s.cpuSum += pass.cpuUs;
    // (a large picture that takes long is made smaller, before anything of what is measured is)
    bool forSize = false;
    if (pass.gpuUs >= 0.0)
    {
      s.gpuSum += pass.gpuUs;
      s.withFrameSum += pass.withFrameUs;
      s.timed++;
      // (what the first one takes is not what a pass does: the driver finishes the programs and their buffers in it)
      const bool first = s.back == 1;
      if (!first && pass.small[0].width > SMALL_WIDTHS.front() && pass.gpuUs > Cadence::RoomUs(PeriodUs(), FilmUs()))
      {
        const std::lock_guard lock(s.sizeLock);
        forSize = s.size.Costly(pass.small[0].width > SMALL_WIDTHS[1] ? 2 : 1, NowUs());
      }
      if (!forSize && !first)
        s.cadence.Cost(pass.output.density, pass.gpuUs, pass.withFrameUs);
    }
    const auto it = s.contexts.find(pass.id);
    if (it == s.contexts.end())
      continue;
    auto item = std::make_unique<std::pair<Pass, Context>>(std::move(pass), it->second);
    s.contexts.erase(s.contexts.begin(), std::next(it));
    s.drawer.Post(std::move(item));
    pass = Pass{};
  }
  if (!current)
  {
    s.engine->Abandon();
    EndFrame(s);
    return;
  }
  s.serial = serial;
  const bool lightAsked = KeepLight(s, *ws, serial, seconds);
  // bars found or gone in this very frame: its input was measured with those of the one before
  const auto picture = PictureShown(renderer, gfx);
  const bool moved = picture != std::exchange(s.picture, picture);
  if (moved && (s.inputMeasured || s.compare == Compare::MEASURED))
  {
    s.engine->Abandon();
    EndFrame(s);
    return;
  }
  if (!Decide(s))
  {
    s.engine->Abandon();
    EndFrame(s);
    return;
  }
  // the picture on the screen, kept to the output (zoom can push it past it)
  CRect source, dest, view;
  renderer.GetVideoRect(source, dest, view);
  const int fbWidth = gfx.GetWidth();
  const int fbHeight = gfx.GetHeight();
  const int x0 = std::max(0, static_cast<int>(dest.x1 + 0.5f));
  const int y0 = std::max(0, static_cast<int>(dest.y1 + 0.5f));
  const int x1 = std::min(fbWidth, static_cast<int>(dest.x2 + 0.5f));
  const int y1 = std::min(fbHeight, static_cast<int>(dest.y2 + 0.5f));
  if (x1 <= x0 || y1 <= y0)
  {
    s.engine->Abandon();
    EndFrame(s);
    return;
  }
  s.cadence.SetMaxDensity(MaxDensityFor(x1 - x0));
  Context c;
  c.serial = serial;
  c.lightAsked = lightAsked;
  c.video = video;
  c.seconds = seconds;
  c.masteringNits = renderer.MasteringPeak();
  c.output = OutputSignal(*ws, c.limitNits);
  c.triangle = DisplayTriangle(*ws);
  c.displayMaps = ws->HasCaptureFramebuffer();
  const int density = std::min(s.cadence.Density(), MaxDensityFor(x1 - x0));
  Params params = ParamsOf(c.output, density, RowsFor(density, x1 - x0, y1 - y0), c.limitNits);
  // The marks belong to this pass, even if the picture changes before the counters come back.
  c.y1 = static_cast<float>(y0);
  c.y2 = static_cast<float>(y1);
  c.place = {static_cast<double>(x0) / fbWidth, static_cast<double>(y0) / fbHeight, static_cast<double>(x1) / fbWidth,
             static_cast<double>(y1) / fbHeight};
  if (renderer.BarsMeasured() && renderer.GetOrientation() == 0 &&
      gfx.GetStereoView() == RenderStereoView::OFF)
  {
    // Keep this decision with the sampled frame, including when it returns after confirmation.
    c.clippingPending = renderer.CheckingBars(c.y1, c.y2);
    ClipPicture(params, c.y1, c.y2, {source.x1, source.y1, source.x2, source.y2},
                {dest.x1, dest.y1, dest.x2, dest.y2}, renderer.SubtitleBarsTop(), renderer.SubtitleBars());
  }
  const bool displayMaps = c.displayMaps;
  std::optional<Small> small;
  if (s.pictureNow)
    small = SmallOf(c.output, x1 - x0, y1 - y0, SmallPeakOf(c.limitNits), s.sizeNow);
  const auto find = [&](OutputSource& out)
  {
    out.x0 = x0;
    out.x1 = x1;
#ifdef HAVE_DVBRIDGE
    if (displayMaps)
    {
      // native Dolby Vision (and HDR10 sent through it): the signal, or the picture that it is packed from
      out.y0 = y0;
      out.y1 = y1;
      const auto* gbm = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(ws);
      return gbm && gbm->SentPicture(out, fbWidth, fbHeight);
    }
#endif
    GLint draw = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    out.framebuffer = static_cast<unsigned int>(draw);
    out.y0 = fbHeight - y1;
    out.y1 = fbHeight - y0;
    return true;
  };
  if (small)
    s.engine->AskSmall(*small, false);
  if (!s.engine->Take(find, params))
  {
    s.engine->Abandon();
    EndFrame(s);
    return;
  }
  c.input = s.inputSignal;
  c.inputComposed = s.inputComposed;
  c.lowLatency = c.displayMaps && s.lowLatency;
  c.compare = s.compare;
  c.compareSignal = s.compareSignal;
  c.compareSceneKept = s.compareSceneKept;
  c.x1 = static_cast<float>(x0);
  c.x2 = static_cast<float>(x1);
  c.intervalMs = static_cast<int>(s.cadence.Interval() / 1000);
  c.density = density;
#ifdef HAVE_DVBRIDGE
  const auto& components = CServiceBroker::GetAppComponents();
  const auto player = components.GetComponent<CApplicationPlayer>();
  // (the time that the person sees, where that of the stream starts elsewhere)
  if (player)
    if (const double now = static_cast<double>(player->GetTime()) / 1000.0; !(std::abs(now - c.seconds) < 2.0))
      c.seconds = now;
  if (player && !c.displayMaps)
  {
    VideoStreamInfo info;
    player->GetVideoStreamInfo(CURRENT_STREAM, info);
    c.dolbyVisionMapped = info.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION && !s.inputMeasured;
  }
  if (const auto decision = KODI::SETTINGS::PROFILES::DecisionOf(video))
  {
    c.profilesOn = decision->on;
    if (decision->profile >= 0)
    {
      c.profile = decision->name;
      c.profileSettings = decision->applied.size();
    }
  }
#endif
  // (counted once the frame is on its way: Delivered())
  s.taken = Service::Taken{std::move(c), static_cast<double>(NowUs() - start) + s.inputUs};
  EndFrame(s);
}

void Drawing(uint64_t serial)
{
  Service& s = Get();
  if (!s.open || CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView() == RenderStereoView::RIGHT)
    return;
  s.serial = serial;
  // (a frame that was taken and never went out)
  if (s.taken && s.taken->context.serial != serial)
  {
    s.taken.reset();
    if (s.engine)
      s.engine->Abandon();
  }
}

static void Keep(bool over)
{
  if (!IsActive())
    return;
  Service& s = Get();
  if (s.taken && s.engine && !s.engine->Keep(over))
    s.taken.reset();
}

void DrawnOver()
{
  Keep(true);
}

void Leaves()
{
  Keep(false);
}

void Delivered()
{
  if (!IsActive())
    return;
  Service& s = Get();
  const auto taken = std::exchange(s.taken, std::nullopt);
  if (!taken || !s.engine)
    return;
  const int64_t start = NowUs();
  const uint64_t id = s.engine->Id();
  if (s.engine->Count(taken->cpuUs))
    s.contexts[id] = taken->context;
  s.cpuSum += static_cast<double>(NowUs() - start);
}

#ifdef HAVE_DVBRIDGE
void TapInput(const CDVBridgeGLES::Layer& layer,
              const dvbridge_plain& plain,
              double x0,
              double y0,
              double x1,
              double y1)
{
  if (!IsActive())
    return;
  Service& s = Get();
  if (!s.open || !s.engine || s.failed || s.inputMeasured || layer.stereo != 0)
    return;
  // (a picture drawn in each eye: measured in the left one, as TapOutput() measures it)
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView() == RenderStereoView::RIGHT)
    return;
  const int64_t start = NowUs();
  // a frame that measured its input and never came to its output: dropped
  if (s.decided)
  {
    s.engine->Abandon();
    EndFrame(s);
  }
  if (!Decide(s))
    return;
  InputSource in;
  for (int i = 0; i < 3; ++i)
  {
    in.textures[i] = layer.planes[i].texture;
  }
  in.width = layer.width;
  in.height = layer.height;
  switch (layer.layout)
  {
    case DVBRIDGE_NV12:
      in.format.depth = in.storage = 8;
      break;
    case DVBRIDGE_P010:
      in.format.depth = 10;
      in.storage = 16;
      in.shift = 6;
      break;
    case DVBRIDGE_P012:
      in.format.depth = 12;
      in.storage = 16;
      in.shift = 4;
      break;
    case DVBRIDGE_P016:
      in.format.depth = in.storage = 16;
      break;
    case DVBRIDGE_YUV420P10:
      in.format.depth = 10;
      in.storage = 16;
      in.planar = true;
      break;
    case DVBRIDGE_YUV420P:
      in.format.depth = in.storage = 8;
      in.planar = true;
      break;
    case DVBRIDGE_YUV444P10:
      in.format.depth = 10;
      in.storage = 16;
      in.planar = true;
      in.subsampled = false;
      break;
    default:
      return;
  }
  in.format.fullRange = plain.full_range;
  Signal signal;
  if (plain.sdr == DVBRIDGE_PLAIN_HDR)
  {
    in.format.matrix = Matrix::BT2020;
    signal.transfer = plain.hlg ? Transfer::HLG : Transfer::PQ;
    signal.primaries = Primaries::BT2020;
  }
  else
  {
    in.format.matrix = plain.sdr == DVBRIDGE_PLAIN_SDR_BT601    ? Matrix::BT601
                       : plain.sdr == DVBRIDGE_PLAIN_SDR_BT2020 ? Matrix::BT2020
                                                                : Matrix::BT709;
    signal.transfer = Transfer::SDR;
    signal.primaries = plain.sdr_primaries == DVBRIDGE_PLAIN_PRIM_BT2020      ? Primaries::BT2020
                       : plain.sdr_primaries == DVBRIDGE_PLAIN_PRIM_BT601_625 ? Primaries::BT601_625
                       : plain.sdr_primaries == DVBRIDGE_PLAIN_PRIM_BT601_525 ? Primaries::BT601_525
                                                                              : Primaries::BT709;
  }
  in.x0 = x0;
  in.y0 = y0;
  in.x1 = x1;
  in.y1 = y1;
  if (!MeasureIn(s, in, signal, false))
    return;
  s.inputMeasured = true;
  s.inputSignal = signal;
  s.inputUs = static_cast<double>(NowUs() - start);
}

void FrameTimed(double ms, FilmFrame how, bool ahead)
{
  g_room.Frame(ms, how, ahead);
}

void FramesForgotten()
{
  g_room.Another();
}

bool Due()
{
  if (!IsActive())
    return false;
  Service& s = Get();
  return s.open && Decide(s);
}

bool TapAside(const AsideAsk& ask,
              const std::function<bool(bool composed, AsidePicture& picture)>& draw,
              const std::function<void()>& release)
{
  if (!IsActive())
    return false;
  Service& s = Get();
  if (!s.open || !s.engine || s.failed)
    return false;
  // (measured in the left eye, as TapOutput() measures it)
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView() == RenderStereoView::RIGHT)
    return false;
  if (!s.asideRelease && release)
    s.asideRelease = release;
  const int64_t start = NowUs();
  // a frame that measured and never came to its output: dropped (this frame was asked before: TapInput(), Due())
  if (s.decided && !ask.afterInput)
  {
    s.engine->Abandon();
    EndFrame(s);
  }
  if (!Decide(s))
    return false;
  s.lowLatency = ask.lowLatency;
  // (what is said without drawing anything; a comparison drawn aside once it is measured)
  s.compare = ask.compare == Compare::MEASURED ? Compare::NONE : ask.compare;
  const auto measure = [&](bool composed, const Signal& signal)
  {
    s.engine->TimeFrom(!composed);
    AsidePicture picture;
    InputSource in;
    const bool drawn = draw(composed, picture) && picture.texture && picture.width > 0 && picture.height > 0;
    in.rgb = true;
    in.textures = {picture.texture, 0, 0};
    in.width = picture.width;
    in.height = picture.height;
    in.x1 = picture.width;
    in.y1 = picture.height;
    if (drawn && !composed && s.pictureNow)
      s.engine->AskSmall(SmallOf(signal, picture.width, picture.height, SmallPeakOf(0.0), s.sizeNow), true);
    if (!drawn || !MeasureIn(s, in, signal, !composed))
    {
      s.engine->TimeDrop();
      return false;
    }
    return true;
  };
  bool asked = false;
  // the picture of Dolby Vision as composed: BT.2020, PQ, full range (dvbridge_render_aside())
  if (ask.composed && !s.inputMeasured)
  {
    asked = true;
    Signal composed;
    composed.transfer = Transfer::PQ;
    composed.primaries = Primaries::BT2020;
    if (measure(true, composed))
    {
      s.inputMeasured = true;
      s.inputSignal = composed;
      s.inputComposed = true;
    }
  }
  if (ask.compare == Compare::MEASURED)
  {
    asked = true;
    if (measure(false, ask.compareSignal))
    {
      s.compare = Compare::MEASURED;
      s.compareSignal = ask.compareSignal;
      s.compareSceneKept = ask.compareSceneKept;
    }
  }
  s.inputUs += static_cast<double>(NowUs() - start);
  return asked;
}
#endif

void TapKodiInput(const InputSource& source, int colorSpace, int primaries, int transfer)
{
  if (!IsActive())
    return;
  Service& s = Get();
  if (!s.open || !s.engine || s.failed || s.inputMeasured)
    return;
  // (a picture drawn in each eye: measured in the left one, as TapOutput() measures it)
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView() == RenderStereoView::RIGHT)
    return;
  const int64_t start = NowUs();
  // a frame that measured its input and never came to its output: dropped
  if (s.decided)
  {
    s.engine->Abandon();
    EndFrame(s);
  }
  if (!Decide(s))
    return;
  // its colour as Kodi's shaders take it (CLinuxRendererGLES, as for a picture that the bridge maps:
  // an unspecified matrix by the size of the picture, unspecified primaries BT.709)
  InputSource in = source;
  Signal signal;
  const bool large = source.width > 1024 || source.height >= 600;
  in.format.matrix = colorSpace == AVCOL_SPC_BT2020_NCL || colorSpace == AVCOL_SPC_BT2020_CL ? Matrix::BT2020
                     : colorSpace == AVCOL_SPC_BT709                                         ? Matrix::BT709
                     : colorSpace == AVCOL_SPC_UNSPECIFIED ? (large ? Matrix::BT709 : Matrix::BT601)
                                                           : Matrix::BT601;
  signal.transfer = transfer == AVCOL_TRC_SMPTE2084      ? Transfer::PQ
                    : transfer == AVCOL_TRC_ARIB_STD_B67 ? Transfer::HLG
                                                         : Transfer::SDR;
  signal.primaries = primaries == AVCOL_PRI_BT2020      ? Primaries::BT2020
                     : primaries == AVCOL_PRI_BT470BG   ? Primaries::BT601_625
                     : primaries == AVCOL_PRI_SMPTE170M ? Primaries::BT601_525
                     : primaries == AVCOL_PRI_SMPTE240M ? Primaries::BT601_525
                                                        : Primaries::BT709;
  if (!MeasureIn(s, in, signal, false))
    return;
  s.inputMeasured = true;
  s.inputSignal = signal;
  s.inputUs = static_cast<double>(NowUs() - start);
}

} // namespace HADES_SCOPES
