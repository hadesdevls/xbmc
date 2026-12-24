/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesScopesNumbers.h"
#include "HadesScopesSent.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace HADES_SCOPES
{

/*!
 * \brief The picture as it goes out: a region of a framebuffer (GL rows, the first at the bottom)
 *
 * Or, for native Dolby Vision, the signal itself, whose region is of the raster (the first row the top):
 * - PACKED: in the framebuffer until it is swapped (Keep()), as HDMI carries it in RGB888, black_lift and brighter in it
 *   already;
 * - PLANES: the planes that it is packed from, which are read as they are when the pass counts (Count()).
 */
struct OutputSource
{
  enum class Kind
  {
    PICTURE,
    PACKED,
    PLANES
  };
  Kind kind = Kind::PICTURE;
  unsigned int framebuffer = 0;
  //! (PICTURE) the texture of the framebuffer, where it stays as it is until the pass counts, or until something is drawn
  //! over it (Keep()); 0: it is copied at once
  unsigned int texture = 0;
  int x0 = 0;
  int y0 = 0;
  int x1 = 0;
  int y1 = 0;
  //! (PICTURE) the framebuffer's first row is the top of the picture (the capture framebuffer of native
  //! Dolby Vision); else the bottom, as a window's
  bool topFirst = false;
  int height = 0; //!< (PACKED) of the framebuffer, whose first row is the bottom of the raster
  unsigned int luma = 0; //!< (PLANES) GL_TEXTURE_2D: h / 4096
  unsigned int rows = 0; //!< (PLANES) GL_RGBA16UI: Cb and Cr of the pairs of rows 2 i (rg) and 2 i + 1 (ba)
  int planeX = 0; //!< (PLANES) where on the raster their first texel is
  int planeY = 0;
  SentFormat sent; //!< (PACKED, PLANES)
};

//! The picture as it comes in: the planes of Y'CbCr that the bridge (or Kodi's own renderer) draws from;
//! or a picture of RGB that the bridge drew aside for the analyser (rgb)
struct InputSource
{
  std::array<unsigned int, 3> textures{}; //!< GL_TEXTURE_2D: Y, then CbCr (semi-planar) or Cb and Cr
  //! one texture of RGB (textures[0]) whose channels are 10-bit codes, read as [0, 1] (the picture of
  //! Dolby Vision as composed, or as the settings saved map it: CDVBridgeGLES::DrawAside()), its first
  //! row the top; nothing of storage, shift or format is read
  bool rgb = false;
  //! Cr in the alpha of its texture: Kodi's own planes of 8 bits (V in GL_ALPHA; NV12's CbCr in
  //! GL_LUMINANCE_ALPHA, Cb in its luminance)
  bool crAlpha = false;
  bool planar = false; //!< three planes; else Y and CbCr
  bool subsampled = true; //!< 4:2:0 (chroma planes half each way); else 4:4:4
  int width = 0; //!< of the luma plane
  int height = 0;
  int storage = 8; //!< bits of a texel (8: R8/RG8, 16: R16/RG16)
  int shift = 0; //!< of the sample in the texel (P010: 6)
  YcbcrFormat format;
  //! the part of the picture shown, in luma samples
  double x0 = 0.0;
  double y0 = 0.0;
  double x1 = 0.0;
  double y1 = 0.0;
};

//! A pass come back: the counters of the output, and of the input where it was measured, and of the
//! comparison (the picture as the settings saved map it, where a picture profile changed them)
struct Pass
{
  uint64_t id = 0;
  Params output;
  std::vector<uint32_t> outputCounts;
  bool hasInput = false;
  Params input;
  std::vector<uint32_t> inputCounts;
  bool hasCompare = false;
  Params compare;
  std::vector<uint32_t> compareCounts;
  SmallPicture small[2]; //!< the picture small, and the comparison's, where they were asked for (AskSmall())
  double gpuUs = -1.0; //!< its time on the GPU (-1: not known)
  double withFrameUs = -1.0; //!< ... of it, what the frame that it is of waited for: all but what was counted after it
  double cpuUs = 0.0; //!< its time on the render thread
};

/*!
 * \brief The GPU side of the video analyser: OpenGL ES 3.1 compute, nothing of Kodi
 *
 * Render thread only, with the context current. Nothing exists before Init() and after Release():
 * LiveObjects() and ReservedBytes() say so (the host test holds them to 0 while it is closed).
 * A frame measures its input (optional, first) and takes its output (Take()): the least that has to be
 * done before the frame goes on, a copy of the rows that are read. What it costs to count them comes with
 * Count(), once the frame is on its way to the display and the GPU has nothing else to do; Collect() hands
 * back a pass whose fence has passed, never waiting for one. The programs never touch the video's: a
 * pass reads the picture after it is drawn (or the planes it is drawn from) and writes only its own
 * buffers.
 */
class CEngine
{
public:
  CEngine() = default;
  ~CEngine();
  CEngine(const CEngine&) = delete;
  CEngine& operator=(const CEngine&) = delete;

  //! What a pass needs; false and why where this GL cannot (no ES 3.1 compute)
  bool Init(std::string& why);
  void Release();
  bool Initialised() const { return m_init; }
  //! The programs are linked: asked once a frame, it makes one of them for each frame that asks, without waiting for
  //! them where the driver can say whether they are there. Where one cannot be made, everything is let go (Initialised())
  bool Ready();
  //! Somebody looks from elsewhere: the program of the small picture is one of those of Ready() too
  void WantSmall() { m_wantSmall = true; }
  //! No pass can start: all of them in flight
  bool Busy() const;

  //! The input of this frame (before MeasureOutput()); false: nothing measured. compare: into the
  //! comparison's counters instead (Pass::compareCounts)
  bool MeasureInput(const InputSource& source, const Params& params, bool compare = false);
  //! The time of the input (or of the comparison) on the GPU begins now, before the picture that it
  //! measures is drawn aside (the bridge's work for the analyser is its cost too); MeasureInput() ends
  //! it. TimeDrop(): nothing came to measure
  void TimeFrom(bool compare);
  void TimeDrop() { m_timing = false; }
  //! This frame gives its picture small too, and the comparison's (compare), made as `small` says: asked for before each
  //! of them is measured
  void AskSmall(const Small& small, bool compare) { m_ask[compare] = small; }
  //! The output of this frame, from a source that is found; false: nothing to read
  bool Take(const std::function<bool(OutputSource&)>& source, const Params& params);
  bool Take(const OutputSource& source, const Params& params);
  //! What was taken and will be gone when it is counted, copied now: a picture that is about to be drawn over (over), or
  //! the signal in a framebuffer that is about to be swapped. False: it could not, and nothing of this frame is kept
  bool Keep(bool over);
  //! An output was taken and is not counted yet
  bool Taken() const { return m_taken.has_value(); }
  //! Drops what this frame measured (its output could not be)
  void Abandon()
  {
    m_building = -1;
    m_taken.reset();
    m_ask[0].reset();
    m_ask[1].reset();
  }
  //! The number of the pass that Count() ends (Pass::id), once an output was taken
  uint64_t Id() const { return m_building >= 0 ? m_slots[m_building].id : 0; }
  //! Counts what was taken and ends the pass. \param cpuUs the time that the render thread spent on it before this.
  //! \return false where nothing was taken, or nothing will come back
  bool Count(double cpuUs);
  //! A pass that has come back, if any
  bool Collect(Pass& pass);
  //! The GPU lost its time (a disjoint period, which the window system reads for every reader of
  //! GPU times: CGpuDisjoint): the passes in flight and this frame's come back untimed
  void TimesLost();

  bool Timed() const { return m_timer; }
  //! The programs that are kept from one time to the next, let go (Kept() in HadesScopesGL.cpp)
  static void ForgetPrograms();
  //! They are all there for this context
  static bool HasPrograms();
  //! GL objects and bytes of GPU memory that exist now, of all engines
  static int LiveObjects();
  static size_t ReservedBytes();

private:
  //! A buffer that is made again where it has to hold more
  struct Room
  {
    unsigned int buffer = 0;
    size_t bytes = 0;
    void Hold(unsigned int target, size_t size, unsigned int usage);
    void Release();
  };
  struct Slot
  {
    unsigned int output = 0; //!< readback buffers
    unsigned int input = 0;
    unsigned int compare = 0;
    //! timestamps: the input's start and end, those of what was taken, the comparison's, and those of the count
    unsigned int queries[8]{};
    bool queried[4]{};
    bool timesLost = false; //!< a disjoint period while its queries were in flight
    void* fence = nullptr;
    bool pending = false;
    bool hasInput = false;
    bool hasCompare = false;
    Room small[2]; //!< readback buffers of the small pictures
    int smallWidth[2]{}; //!< 0: this pass has none
    int smallHeight[2]{};
    uint64_t id = 0;
    Params outputParams;
    Params inputParams;
    Params compareParams;
    double cpuUs = 0.0;
  };

  //! What the programs read (READ in HadesScopesGL.cpp)
  struct Reading
  {
    OutputSource::Kind kind = OutputSource::Kind::PICTURE;
    unsigned int texture = 0; //!< the picture, or the codes, or the luma
    unsigned int rows = 0;
    std::array<int, 2> place{}; //!< where its first sample is in it; (PLANES) where on the raster their first texel is
    std::array<int, 2> samples{}; //!< of the picture, each way
    std::array<int, 2> at{}; //!< (PACKED, PLANES) the first of them on the raster
    const SentFormat* sent = nullptr;
  };
  //! What was taken of the output of this frame
  struct TakenOutput
  {
    OutputSource source;
    Params params;
    std::optional<Small> small;
    int width = 0; //!< of the copy; 0: none was made
    int height = 0;
  };
  struct Copy
  {
    unsigned int texture = 0;
    unsigned int framebuffer = 0;
    int width = 0;
    int height = 0;
  };

  bool Accumulate(unsigned int program, unsigned int counters, unsigned int readback, const Params& params);
  void SetCommon(unsigned int program, const Params& params);
  void SetReading(unsigned int program, const Reading& reading);
  bool EnsureCopy(Copy& copy, unsigned int format, int width, int height);
  void DropCopy(Copy& copy);
  bool CopyTaken(TakenOutput& taken);
  //! The picture small, if it was asked for
  void MakeSmall(const std::optional<Small>& small, const Reading& reading, bool compare);
  Slot* Current();
  void BeginTime(int which);
  void EndTime(int which);

  bool m_init = false;
  bool m_linked = false; //!< (Ready())
  bool m_polls = false; //!< the driver says whether a program is there without waiting for it
  bool m_timer = false;
  using QueryCounter = void (*)(unsigned int id, unsigned int target);
  using QueryResult = void (*)(unsigned int id, unsigned int pname, uint64_t* params);
  QueryCounter m_queryCounter = nullptr; //!< glQueryCounterEXT
  QueryResult m_queryResult = nullptr; //!< glGetQueryObjectui64vEXT
  unsigned int m_clear = 0;
  unsigned int m_rgb = 0;
  unsigned int m_planes = 0;
  unsigned int m_small = 0; //!< the program of the small picture and its buffer: from when one is asked for first
  Room m_smallPixels;
  bool m_smallFailed = false;
  bool m_wantSmall = false;
  bool m_smallReady = false; //!< ... and it was asked whether it is there
  std::optional<Small> m_ask[2];
  unsigned int m_table = 0; //!< uniform buffer: the table of the codes
  unsigned int m_counters[3]{}; //!< SSBOs: output, input, comparison
  Copy m_picture; //!< the picture copied, RGB10_A2
  Copy m_codes; //!< the signal copied, RGBA8: all of its columns
  std::optional<TakenOutput> m_taken;
  unsigned int m_sampler = 0; //!< nearest, clamped: every texture read complete, whatever its own filter
  std::array<Slot, 3> m_slots{};
  int m_building = -1; //!< the slot of this frame's pass, or -1
  uint64_t m_nextId = 1;
  bool m_timing = false;
  int m_timingWhich = -1; //!< (of BeginTime())
};

} // namespace HADES_SCOPES
