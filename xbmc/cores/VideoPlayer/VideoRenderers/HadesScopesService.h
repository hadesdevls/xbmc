/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesScopesDraw.h"
#include "HadesScopesFrames.h"
#include "HadesScopesNumbers.h"
#include "HadesScopesRoom.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class CBaseRenderer;

/*!
 * \brief The video analyser of Hades in Kodi (videoplayer.hadesscopes, GUIDialogHadesScopes)
 *
 * Closed, nothing of it exists: CRenderManager::Render() asks IsActive(), one load of an atomic,
 * and goes on. Open (the dialog), the render thread measures the video after it is drawn and before
 * anything is drawn over it (TapOutput(), where the captures of the video are served), and the
 * picture that the bridge maps, where it maps one (TapInput(), HadesScopesInput.h), or the picture of
 * Dolby Vision that it composes and the picture as the settings saved would map it where a picture
 * profile changed them (TapAside()), or the planes of Kodi's own renderer (TapKodiInput()), when Cadence
 * says so; a thread of its own, alive only while it is open, makes the numbers and the pictures of
 * the graphs that the dialog takes (Take()). Nothing here draws into the video or changes how it is
 * drawn.
 */
namespace HADES_SCOPES
{

//! The time that a frame of the film took on the GPU, once it is known, open or not (render thread): the passes take what
//! it leaves (Cadence). \param ahead it is presented a frame ahead
void FrameTimed(double ms, FilmFrame how, bool ahead);
//! ... what the frames took says nothing of those that come: another way out
void FramesForgotten();

//! Open, or closing with something of it still to let go on the render thread
extern std::atomic<bool> g_active;
inline bool IsActive()
{
  return g_active.load(std::memory_order_relaxed);
}

//! The graphs, and the part of the picture that is at a limit
enum class Graph
{
  LIGHT, //!< the light of the film, that of the display, and where each one goes
  WAVE,
  COLOURS,
  FILM, //!< the light of the whole film
  MARKS
};
constexpr size_t GRAPHS = 5;

//! What the window shows: only this is drawn, at the size that it has on the screen
struct Want
{
  std::array<std::pair<int, int>, GRAPHS> size{}; //!< pixels wide and high; 0: that graph is not shown
  WaveMode mode = WaveMode::RGB;
  bool fixedScale = false; //!< the whole of the scale (10,000 cd/m2), whatever the picture has
  double wide = 1.7; //!< pixels of a line
  double length = 0.0; //!< seconds of the film

  std::pair<int, int>& Of(Graph graph) { return size[static_cast<size_t>(graph)]; }
  const std::pair<int, int>& Of(Graph graph) const { return size[static_cast<size_t>(graph)]; }
  bool operator==(const Want&) const = default;
};

//! The light of the whole film (Graph::FILM), which a picture more hardly changes: drawn again a few times a second,
//! not with each picture, as it is as wide as the screen
struct WholeFilm
{
  uint64_t serial = 0; //!< another one is another drawing
  Mask filmPeak, displayPeak, average;
};

//! The graphs drawn. The window only gives them their place and their colour
struct Drawn
{
  WaveMode mode = WaveMode::RGB; //!< of the waveform
  Mask film, display; //!< Graph::LIGHT: the light of each
  Mask moved, stay; //!< ... and the lines between them (stay: a row)
  Image wave;
  Image cells; //!< Graph::COLOURS
  std::shared_ptr<const WholeFilm> whole; //!< Graph::FILM; none where it is not shown
  Mask marks; //!< Graph::MARKS; empty where nothing is at a limit
};

//! How the picture as the settings saved would map it compares, where a picture profile changed the
//! settings of the mapping of this picture (Shown::compare)
enum class Compare
{
  NONE, //!< nothing to compare: no profile changes how Hades maps this picture
  MEASURED, //!< drawn aside and measured: Shown::compareStats
  SAME, //!< the profile gives the values that are saved: the same picture
  SCENE //!< the profile changes only how the scenes are measured, which a picture drawn aside cannot undo
};

//! What the dialog shows
enum class State
{
  WAITING, //!< nothing measured yet
  MEASURED,
  NO_COMPUTE, //!< this GL cannot (why: Shown::why)
  OWN_PLANE, //!< the video is on a plane of its own: nothing to read
  STOPPED //!< measuring would cost frames on this GPU
};

struct Shown
{
  uint64_t generation = 0;
  State state = State::WAITING;
  std::string why;
  Signal output;
  Signal input;
  bool hasInput = false;
  bool displayMaps = false; //!< native Dolby Vision: the display maps the picture sent
  bool lowLatency = false; //!< ... but Dolby Vision Low-Latency, which Hades maps to the display
  bool dolbyVisionMapped = false; //!< Hades maps a Dolby Vision picture: its input is not measured here
  bool inputComposed = false; //!< the input is the picture of Dolby Vision as composed (TapAside())
  Compare compare = Compare::NONE;
  Signal compareSignal;
  Stats compareStats; //!< (Compare::MEASURED)
  bool compareSceneKept = false; //!< (Compare::MEASURED) the profile's measurement of the scenes kept
  Stats outStats;
  Stats inStats;
  double limitNits = 0.0; //!< the display's peak where it is known (PQ)
  int triangle = -1; //!< which of TRIANGLES the display is, by the primaries that it declares; -1: none, or not known
  double masteringNits = 0.0; //!< the peak of the display that the film was mastered on; 0: it does not say
  Scale scale; //!< of the graphs of the scene
  std::vector<Line> lines; //!< where each light goes: of what is measured, none where the film was not
  Verdict verdict; //!< ... in words
  Shares shares; //!< of the film, or of what goes out where the film was not measured
  //! how much of the colour is inside BT.709, P3 and BT.2020 in percent: as it goes out, and in the film
  std::array<double, 3> outInside{-1.0, -1.0, -1.0};
  std::array<double, 3> inInside{-1.0, -1.0, -1.0};
  double lostPercent = -1.0; //!< of the picture that loses detail; -1: the film was not measured
  bool anyMarks = false;
  // the whole film, as far as it was seen
  Scale filmScale;
  double filmPeak = -1.0, filmAverage = -1.0; //!< cd/m2 in the film (-1: never measured)
  double shownPeak = -1.0, shownAverage = -1.0; //!< ... and as it went out
  int seenSeconds = 0;
  int lastSecond = -1; //!< the furthest that was seen
  std::shared_ptr<const Drawn> drawn; //!< (never from afar)
  bool clippingPending = false; //!< Keep the plots but withhold the percentages and the marks.
  //! the picture on the screen (pixels of the output, the first row the top)
  float videoX1 = 0.0f, videoY1 = 0.0f, videoX2 = 0.0f, videoY2 = 0.0f;
  //! ... with the black bars that the video carries, in parts of the width and the height of the output: left, top, right,
  //! bottom. What the small picture shows
  std::array<double, 4> place{};
  double gpuMs = -1.0; //!< the last pass's time on the GPU (-1: not known)
  double cpuMs = 0.0; //!< ... and on the render thread
  int intervalMs = 250;
  int density = MAX_DENSITY;
  int samples = 0;
  bool profilesOn = false;
  std::string profile; //!< the picture profile that applies, or empty
  size_t profileSettings = 0; //!< the settings it sets
  //! frames late for more than a second held off every pass since (Cadence::Late()): what is shown is
  //! from before them
  bool late = false;
};

//! The dialog opens (GUI thread, the render thread in Kodi)
void Open();
//! ... and closes
void Close();

/*!
 * Somebody looks from elsewhere than the TV ("Hades in your browser"), with the dialog or without it: only the numbers
 * are made then, and the picture small where it is asked for. As many as are taken (TakeAfar(), TakePicture()), up to
 * one for each picture of the film. The same thread as Open().
 */
void OpenAfar();
void CloseAfar();
bool IsOpenAfar();
//! The next passes give the picture small too, for a few seconds, in that one of SMALL_WIDTHS: the largest that is asked
//! for, and a smaller one where that takes time from the film (CSmallSize)
void AskPicture(size_t size = 0);

//! The light of each picture (HadesScopesFrames.h) is kept from now on, for a few seconds
void AskLastPictures();
//! Those of the last so many seconds, as CLastPictures::Coded() has them, and the time of the first; false: none
bool TakeLastPictures(double last, double& from, std::vector<uint8_t>& coded);

//! What is seen from afar
struct Afar
{
  double seconds = -1.0; //!< the time in the video of the picture that was measured, or less than 0
  uint64_t generation = 0;
  Shown shown; //!< what it is of, without the graphs (Shown::drawn)
  Numbers numbers;
};
//! The newest, if newer than generation (any thread)
bool TakeAfar(Afar& afar, uint64_t generation);

struct AfarPicture
{
  uint64_t generation = 0;
  SmallPicture now; //!< as it goes out
  SmallPicture before; //!< as the settings saved, or the video without what is tried, would have it; or empty
  //! where `now` is at its limit (ClipNumbers()), of the same pass; empty where the display decides it (native Dolby
  //! Vision), or while the black bars of the video are being looked for
  std::vector<uint8_t> clipped;
  //! ... and the rows of it that those cells are of, without the bars: the first and the end, 0 its top and 1 its foot
  std::array<float, 2> rows{0.0f, 1.0f};
};
bool TakePicture(AfarPicture& picture, uint64_t generation);
//! What was seen of the film that plays, by the second, from this one on (any thread): as long as the analyser has been
//! open for anybody, and kept while the same video plays
std::vector<FilmSecond> FilmSeen(int from = 0);
//! What the window shows now (GUI thread); what was measured last is drawn again where it is not what it was
void Show(const Want& want);
//! The newest of what is shown, if newer than generation
bool Take(Shown& shown, uint64_t generation);

//! Before the first picture of a video (the render thread): what the GPU has to have ready for the analyser is made
//! here, where nothing waits for it, if the analyser was ever used on this system
void Prepare();

//! The render thread, after the video is drawn and nothing over it (CRenderManager::Render())
//! The number of the displayed picture, the last number before a flush and the video's time.
void TapOutput(CBaseRenderer& renderer, uint64_t serial, uint64_t boundary, double seconds);
/*
 * The frame around it (render thread; the first is asked where IsActive(), the others look at it themselves). What a pass
 * reads is counted when the frame does not wait for it any more:
 */
//! Its picture is about to be drawn: the number of it
void Drawing(uint64_t serial);
//! Something is about to be drawn over the picture that TapOutput() took
void DrawnOver();
//! It is ready, and its framebuffer is about to be swapped
void Leaves();
//! It is on its way to the display: the GPU has nothing else to do for it
void Delivered();

struct InputSource;
/*!
 * \brief The render thread, where Kodi's own renderer draws the picture (CLinuxRendererGLES, a picture
 *        that does not go through the bridge): its planes, before it draws them. Nothing where the
 *        analyser is closed (the caller asks IsActive() first); nothing of the planes changes.
 * \param colorSpace, primaries, transfer the colour of the picture as FFmpeg numbers it (AVColorSpace,
 *        AVColorPrimaries, AVColorTransferCharacteristic), as the renderer takes it
 */
void TapKodiInput(const InputSource& source, int colorSpace, int primaries, int transfer);

} // namespace HADES_SCOPES
