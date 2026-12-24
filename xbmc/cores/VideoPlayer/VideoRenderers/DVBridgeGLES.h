/*
 *  From the Dolby Vision output of CroqueMr's Dolby Vision fork of LibreELEC (kodi-9990-native-dv),
 *  whose author offers his original contributions under GPL-2.0-or-later
 *  (CB1/docs/GPL2-MIGRATION.md and ADAPTER-MIGRATION.md of github.com/CroqueMr/libreelec-x86-DV).
 *  Changes: Copyright (C) 2026 Hades.
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#pragma once

#include "DVConversionWay.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVMetadataBuffer.h"
#include "utils/DVBridgeDiagnosticState.h"
#include "windowing/ScreenShape.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

extern "C"
{
#include "dvbridge_dmabuf.h"
#include "dvbridge_gl_frame.h"
#include "dvbridge_gl_pack.h"
#include "dvbridge_graphics.h"
#include "dvbridge_lut.h"
#include "dvbridge_placebo.h"
#include "dvbridge_render.h"
#include "dvbridge_upscale.h"
#include "dvbridge_verify.h"
}

struct VideoPicture;

class CDVBridgeGLES
{
public:
  struct Layer
  {
    dvbridge_gl_layout layout;
    int width;
    int height;
    dvbridge_gl_plane planes[3];
    double pts;
    //! Hades: the duration of a frame of the stream, in the units of pts; 0 when not known
    //! (dvbridge_set_frame_period())
    double duration;
    //! Hades: where the chroma samples of the picture are (dvbridge_gl_frame_import())
    AVChromaLocation chroma = AVCHROMA_LOC_UNSPECIFIED;
    //! Hades: the transfer of the base layer of the stream (VideoPicture::doviBaseTransfer,
    //! DVBRIDGE_BASE_*): SDR in BT.1886 composed as ETSI GS CCM 001 clause 5.5 says, HLG composed as
    //! one in SMPTE ST 2084 where its RPU declares that, or not at all
    //! (dvbridge_render_set_base_transfer())
    int baseTransfer = DVBRIDGE_BASE_PQ;
    //! Hades: the video the picture is of (VideoPicture::doviVideo); 0 not known (the video of now)
    unsigned int video = 0;
    //! Hades: the HDR10+ metadata of a picture of HDR10+ sent as Dolby Vision (VideoPicture::doviFromHdr10Plus), as
    //! the bridge maps them (dvbridge_hdr10plus_plain(): CLinuxRendererGLES::DVHdr10Plus()): in Low-Latency the
    //! picture is mapped by their tone curve, where they carry one that can be used
    //! (dvbridge_render_set_hdr10plus(), set with every picture drawn); none (present false) for any other picture
    dvbridge_plain_hdr10plus hdr10plus{};
    //! Hades: the Dolby Vision metadata of the picture are Hades' own, made from its HDR10+ or measured
    //! (VideoPicture::doviFromHdr10Plus, doviMeasured), not an RPU of the video: the maximum of their level 1
    //! block is sent at most at the source display's (dvbridge_render_set_own_metadata(), set with every picture)
    bool ownMetadata = false;
    //! Hades: a picture of a 3D video whose two views lie in it side by side (1) or one above the other (2)
    //! (KODI::UTILS::STEREO3D::Packing), which the window system draws a view at a time; 0 any other
    int stereo = 0;
    //! Hades: which view of a 3D picture this is, 1 the left one and 2 the right one; 0 a whole picture. The
    //! picture kept for a place is shown again only for the same view: with the eyes swapped while the video
    //! is paused, the place holds the picture of the other one
    int view = 0;
    //! Hades (3.0): where the film is with a shape of the user's screen set (windowing/ScreenShape.h)
    KODI::WINDOWING::SCREEN_SHAPE::NativeFit fit = KODI::WINDOWING::SCREEN_SHAPE::NativeFit::NONE;
  };

  CDVBridgeGLES() = default;
  ~CDVBridgeGLES();
  CDVBridgeGLES(const CDVBridgeGLES&) = delete;
  CDVBridgeGLES& operator=(const CDVBridgeGLES&) = delete;

  bool Initialize(bool allowSoftware = false);
  //! Hades: the output that a frame drawn directly goes into is the default framebuffer of the
  //! context, whose surface the window system makes anew with a change of mode or of the output
  //! format. Looked at again before native output starts with a bridge that was set up for
  //! another surface: the direct way is used only into an 8-bit one, as Initialize() checks.
  void UpdateScanout();
  void Reset();
  //! Hades: the base layer of the last picture prepared is not in PQ and its picture could not be
  //! composed: SDR (BT.1886, profile 8.2) not as ETSI GS CCM 001 clause 5.5 says ("sdrbase"), HLG
  //! (profile 8.4) not as a base layer in SMPTE ST 2084 ("hlgbase"); the code of that reason for the
  //! player information when native output is given up, or nullptr
  const char* RefusalCode() const;
  bool Prepare(const Layer& base, const Layer* enhancement,
               const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked = false);
  //! \param layerWithoutResidual the picture has an enhancement picture that is not given
  //!        (enhancement is nullptr) because its metadata reconstructs no residual with it (MEL,
  //!        or NLQ that changes nothing): libplacebo would not sample it. Said in the player
  //!        information and the log as a layer that carries no residual, as when it is imported.
  //! \param layerNotDecoded with layerWithoutResidual: that enhancement picture was not even
  //!        decoded (VideoPicture::doviLayerNotDecoded). Said so in the player information.
  /*!
   * \brief Hades: a frame of graphics alone, without a picture: the menus in Dolby Vision
   *        (videoscreen.hadesdvmenus, CDVMenus). The transport picture is made black, for the GUI to be drawn
   *        into it (GetPQFramebuffer()) as it is over a picture, and the frame is packed by Pack() in the
   *        converted transport (BT.2020 YCbCr) with the static metadata of a GUI whose white is whitePercent of
   *        203 cd/m2 (dvbridge_graphics.h). Then Presented(), as for a picture.
   * \param newScene the first frame of graphics with this white: its metadata start a scene
   * \param expand Hades: an SDR video drawn under the GUI is expanded to HDR (videoscreen.hadesdvsdrexpand):
   *        1 its highlights, 2 its highlights and mid-tones, by the curve of dvbridge_graphics_range_expanded()
   *        with the display's peak of UseContentMapping(), and the metadata describe that picture; 0 none.
   *        GraphicsRangeInUse() says what was taken: the caller expands the video by that curve, and only where
   *        its top is not 0.
   * \param expandStart, expandHeld Hades: ... where that curve starts (cd/m2) and the percent of its rise held back
   *        (videoscreen.hadesdvbrighterstart and videoscreen.hadesdvbrighteramount; 0, 0, the default: the curve as
   *        before)
   *
   * Hades: with Low-Latency (SetLowLatency()), which sends no metadata, the frame is the GUI as it is drawn,
   * packed as a picture of Low-Latency is (dvbridge_render_graphics() without metadata): the display shows it
   * as it is sent. An SDR video under it is expanded to the peak of the display's Low-Latency target, the
   * mapping's, instead of that of UseContentMapping(); the range says so the same way.
   */
  bool PrepareGraphics(int whitePercent, bool newScene, int expand = 0, int expandStart = 0, int expandHeld = 0);
  //! ... what the metadata of the last frame of graphics prepared say (for the log; the curve of an SDR video
  //! expanded under the GUI: top 0 where none), and why an expansion asked for was not taken (nullptr: it was)
  const dvbridge_graphics_range& GraphicsRangeInUse() const { return m_graphicsRange; }
  const char* GraphicsExpandRefused() const { return m_graphicsWhy; }
  //! Hades: enhancement, the enhancement layer of the picture; with layerWithoutResidual it is left
  //! aside (its RPU says that it carries no residual) and only told of in the log (ReportLayers())
  bool PrepareHardware(const Layer& base, const AVFrame* enhancement,
                       const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked = false,
                       bool layerWithoutResidual = false, bool layerNotDecoded = false);
  unsigned int GetPQTexture() const;
  unsigned int GetPQFramebuffer();
  //! Hades (3.0.1): where the prepared frame is as it leaves for the display (dvbridge_render_sent())
  bool Sent(dvbridge_sent& sent) const { return m_prepared && dvbridge_render_sent(m_renderer, &sent); }
  //! The prepared frame is in the PQ texture (full-precision path), so it can take overlays;
  //! a directly packed frame has no PQ picture to draw into.
  bool Composable() const { return m_prepared && !m_direct; }
  //! The prepared frame was drawn directly into the output
  bool Direct() const { return m_prepared && m_direct; }
  //! Hades: the prepared frame, with something drawn over it, took the picture of the frame before
  //! it as that one made it (the same picture drawn the same way: dvbridge_render_reused()). It
  //! costs less than a picture, and its time is not taken for one.
  bool Reused() const { return m_prepared && !m_direct && dvbridge_render_reused(m_renderer); }
  //! Hades: a frame of this geometry that is allowed to be drawn directly will be tried so
  //! (Prepare()): what a check of it before it is drawn takes it to be drawn as
  bool TriesDirect(const dvbridge_geometry& geometry) const
  {
    // (Hades: as Prepare() decides it: a picture that fills the raster, or, with the source
    // transport, one drawn at its own size anywhere on it, or one that it scales)
    return m_directUsable && m_scanout && dvbridge_render_direct_fits(m_renderer, geometry);
  }
  //! Hades: a picture of this geometry, not drawn at its own size, would go out in the source
  //! transport, scaled in the composer's representation (dvbridge_render_source_scales())
  bool SourceScales(const dvbridge_geometry& geometry) const
  {
    return m_renderer && dvbridge_render_source_scales(m_renderer, geometry);
  }
  //! The prepared frame was drawn with the residual of its enhancement layer
  bool PreparedResidual() const { return m_pendingDetail.fel; }
  //! Hades: these level 5 offsets of the video of the picture (Layer::video) are left aside while they come,
  //! also by a renderer made again within it (Cm40Video()); why: a fixed text; nullptr: taken again
  void IgnoreL5(unsigned int picture, const unsigned int offsets[4], const char* why);
  //! Hades: the level 5 offsets of the video (Layer::video, VideoPicture::doviVideo) as the RPU gives them are left
  //! aside by the last decision of IgnoreL5() (a measurement found picture across the bars they make): for the zoom
  //! to the active area (ActiveAreaZoom.h), which reads it on the player thread. Any thread.
  static bool L5LeftAside(unsigned int video, const unsigned int offsets[4]);
  //! Hades: the level 5 offsets of the video of the picture (Layer::video) are read as offsets of its picture from
  //! its next frame on (on), where they fit it, also by a renderer made again within it (Cm40Video()); or as before,
  //! the smaller of the two readings (off). A measurement decides (dvbridge_l5check.h, the band between the readings):
  //! dvbridge_l5_of_picture()
  void ReadL5OfPicture(unsigned int picture, bool on);
  //! Hades: the level 5 offsets of the video (Layer::video, VideoPicture::doviVideo, DVBRIDGE::VideoNumber()) are
  //! read as offsets of its picture by the last decision of ReadL5OfPicture(): for the zoom to the active area and the
  //! player information, which read the offsets as the serializer does (dvbridge_l5_area()). Any thread.
  static bool L5OfPicture(unsigned int video);
  //! Hades: the fidelity step-down level of the frames prepared from now on (see
  //! dvbridge_render_set_step()). 0, the faithful picture, until it is set; Reset() keeps it
  void SetStepLevel(int level) { dvbridge_render_set_step(m_renderer, level); }
  int StepLevel() const { return dvbridge_render_step(m_renderer); }
  //! Hades: the residual of an enhancement layer was drawn in the last picture prepared (see
  //! dvbridge_render_residual_drawn())
  bool ResidualDrawn() const { return m_renderer && dvbridge_render_residual_drawn(m_renderer); }
  //! Hades: the step-down levels that change anything in a frame prepared with, or without, the
  //! residual of an enhancement layer (see dvbridge_render_step_levels())
  unsigned int StepLevels(bool residual) const
  {
    return dvbridge_render_step_levels(m_renderer, residual);
  }
  //! Hades: the level of the conversion of the pixels drawn over a profile 5 picture for the
  //! frames prepared from now on (see dvbridge_render_gui_level()): 0, as it was; 1, the same bytes
  //! with the picture under each pixel taken from pass 3; 2, the simplified rounding, a code apart
  //! in values close to a half under what is drawn over only
  void SetGuiLevel(int level) { dvbridge_render_gui_level(m_renderer, level); }
  //! ... the highest the prepared frame can be drawn at (0: it is not one of those), the one the
  //! last frame packed was drawn at, and the targets of levels 1 and 2 freed
  int GuiTop() const { return dvbridge_render_gui_top(m_renderer); }
  //! Hades: ... the prepared frame's level 1 is that of a picture in YCbCr without an enhancement
  //! residual: a frame with GUI elements sent converted (not in the source transport)
  bool GuiConverts() const { return dvbridge_render_gui_converts(m_renderer); }
  int GuiDrawn() const { return dvbridge_render_gui_drawn(m_renderer); }
  void ReleaseGui() { dvbridge_render_gui_release(m_renderer); }
  //! Hades: the renderer composes the picture as ETSI GS CCM 001 does (its step-down levels are
  //! those of that composer: see dvbridge_render_set_step())
  bool CCMComposer() const { return dvbridge_render_ccm_composer(m_renderer); }
  //! Hades: the composition of the pictures that this bridge prepares from now on, as the settings
  //! say (videoscreen.hadesdvcomposer, with advancedsettings.xml: video/dvccmcomposer): as the
  //! composer of ETSI GS CCM 001 composes (true) or by libplacebo's own reshaping. Set when native
  //! output starts and when a bridge for output as HDR10 is made; a renderer made after it takes it
  //! too (UseComposerSetting())
  void UseComposer(bool ccm);
  //! Hades: the table of the gamut mapping of a picture mapped to a display or to SDR, as the
  //! settings say (videoscreen.hadesdvgamutfine): the finer one (true) or the standard one. Set
  //! when native output starts and when a bridge for output as HDR10 is made; a renderer made after
  //! it takes it too (UseGamutSetting()). The table that a mapping takes is logged when it changes
  //! (LogGamutTable()): where the finer one cannot be made the standard one is used.
  void UseGamutTable(bool fine);
  /*!
   * \brief What the work of preparing a frame depends on, from its metadata, before it is prepared
   * \param enhancement the frame comes with a picture of its enhancement layer
   * \param[out] l5 the level 5 offsets (left, right, top, bottom; -1 when the metadata has none)
   * \param[out] residual the residual of the enhancement layer is drawn, if that picture can be
   *             used (PreparedResidual() says whether it was)
   * \return false when the metadata cannot be used: the frame is not prepared with it either
   */
  static bool Foresee(const CDVMetadataBuffer& metadata,
                      bool enhancement,
                      int l5[4],
                      bool& residual);

  //! Hades: what the extension blocks of an RPU say, every level that a stream carries (L1 to L6,
  //! L8 to L11, L254, L255), for the page of the Dolby Vision metadata of the player information.
  //! Read from the RPU once for each frame (a loop over its blocks: nothing is formatted here).
  struct LevelDetail
  {
    static constexpr unsigned int MAX = 32; //!< AV_DOVI_MAX_EXT_BLOCKS
    unsigned int count = 0;
    uint8_t levels[MAX] = {}; //!< the level of each block, in the order of the RPU
    bool l3 = false;
    int l3Offsets[3] = {}; //!< min, avg, max: the codes of the block less 2048
    bool l4 = false;
    int l4Anchor = 0; //!< as a 12-bit PQ code
    int l4Power = 0;
    unsigned int l8Count = 0;
    uint8_t l8Ids[8] = {}; //!< target display indices of the trim blocks (L8 is L2 with more)
    bool l9 = false;
    int l9Index = 0;
    char l9Primaries[8] = {}; //!< BT.709, P3-D65, BT.2020 or custom
    unsigned int l10Count = 0;
    uint8_t l10Ids[8] = {};
    uint16_t l10MaxPq[8] = {}; //!< 12-bit PQ codes
    bool l11 = false;
    int l11Type = 0;
    int l11White = 0;
    int l11Reference = 0;
    bool l254 = false;
    int l254Mode = 0;
    int l254Version = 0;
    bool l255 = false;
    int l255Mode = 0;
    int l255Version = 0;
    //! the composer: the bit depths of the base layer, the enhancement layer and the result, how each
    //! component is mapped (a bit for polynomial pieces, another for MMR ones), and whether the
    //! residual of the enhancement layer is dequantised (NLQ); composer false where the RPU has none
    bool composer = false;
    int blBits = 0;
    int elBits = 0;
    int vdrBits = 0;
    unsigned int curve[3] = {};
    bool nlq = false;
    //! Reads the blocks of a validated RPU; nothing where it is null
    void Read(const AVDOVIMetadata* parsed);
  };

  //! What the last presented Dolby Vision frame carried, for the player information.
  struct PresentedDetail
  {
    bool valid = false;
    bool enhancement = false; //!< an enhancement layer was decoded (FEL or MEL), or not (MEL)
    bool layerNotDecoded = false; //!< Hades: that layer was not decoded: no residual (MEL)
    bool fel = false; //!< the enhancement layer reconstructs residuals (NLQ active)
    bool felWithoutLayer = false; //!< FEL drawn without its residual (layer resynchronizing)
    //! Hades: how the picture was composed (dvbridge_render_composed(): DVBRIDGE_COMPOSED_*)
    int composed = 0;
    bool cm4 = false; //!< content mapping v4.0 levels are present
    //! Hades: the v4.0 part of its content mapping was left out for a display of display
    //! management 2 or 3: that version (0: nothing was left out)
    unsigned int cm29For = 0;
    //! Hades: ... or because that part cannot be carried in this stream (a block of it that the
    //! conversion for the tunnel does not take, or a payload over 512 bytes with it): left out
    //! until the stream ends (dvbridge_dv::cm40_dropped)
    bool cm40Dropped = false;
    //! Hades: ... or because the setting asks for the v2.9 part only (videoscreen.hadesdvcm40)
    bool cm29Set = false;
    //! Hades: the default v4.0 part was added to this frame (videoscreen.hadesdvcm40), and by the
    //! automatic choice (the master brighter than the display)
    bool cm40Added = false;
    bool cm40Auto = false;
    //! ... by the automatic choice of a video without trims (DVBRIDGE_CM40_AUTO_NO_TRIMS)
    bool cm40AutoNoTrims = false;
    int l1[3] = {-1, -1, -1}; //!< L1 min, avg, max as 12-bit PQ codes; -1 when absent
    //! Hades: ... with the offsets of its level 3 block added, as PQ from 0 to 1, where they change it
    //! (dvbridge_level1_effective()); -1 where there are none, or nobody adds them
    float l1Trimmed[3] = {-1.0f, -1.0f, -1.0f};
    int l2Trims = 0;
    int l5[4] = {-1, -1, -1, -1}; //!< L5 left, right, top, bottom offsets
    int l6[2] = {-1, -1}; //!< L6 MaxCLL, MaxFALL in cd/m2
    // Hades: for the overview page of the player information
    static constexpr unsigned int MAX_BLOCKS = 32; //!< AV_DOVI_MAX_EXT_BLOCKS
    //! the source (mastering) display of the RPU: min, max as 12-bit PQ codes; -1 when absent
    int source[2] = {-1, -1};
    //! the levels of the extension blocks of the RPU, in its order
    uint8_t levels[MAX_BLOCKS] = {};
    unsigned int levelCount = 0;
    //! the target displays of its L2 trims (the first l2Trims), as 12-bit PQ codes
    uint16_t l2Targets[MAX_BLOCKS] = {};
    //! the levels of the extension blocks of the display management metadata that the display
    //! is sent, read back from it, in the order sent; sentCount -1 when it could not be read
    uint8_t sent[MAX_BLOCKS] = {};
    int sentCount = -1;
    //! ... and its level 5 block: the active area on the 3840x2160 raster (left, right, top,
    //! bottom), from the RPU's L5 or, when it has none, made from the picture's place
    int sentL5[4] = {-1, -1, -1, -1};
    //! Hades: ... taken out beyond the film's to what was drawn over the bars
    bool sentL5Drawn = false;
    //! Hades: how the frame was sent: 0 the composer's picture (in the colour representation of its
    //! RPU, or in IPT-PQ-c2: ipt), 1 converted to BT.2020 as the setting asks, 2
    //! converted although the other is asked for (a picture it does not cover), 3 as Dolby Vision
    //! Low-Latency (mapped to the display, no metadata: SetLowLatency()); -1 not known
    int transport = -1;
    int signalColorSpace = -1; //!< of the RPU: 0 YCbCr, 2 ICtCp (CCM 001 table 6)
    bool ipt = false; //!< Hades: transport 0 in IPT-PQ-c2 (dvbridge_render_ipt())
    //! Hades: transport 3 (Low-Latency), a picture of HDR10+ sent as Dolby Vision mapped by the tone curve of its
    //! HDR10+ metadata (dvbridge_render_hdr10plus_curve())
    bool hdr10PlusCurve = false;
    //! Hades: ... a curve that mapped nothing: the display holds the scene, whose brightness goes out as mastered
    //! (dvbridge_render_hdr10plus_fits())
    bool hdr10PlusFits = false;
    //! Hades: brighter than mastered took this frame's scene up (SetBrighter()): its brightest
    //! and the level 1 maximum sent in its place, as 12-bit PQ codes; -1 -1 where it did not
    int brighter[2] = {-1, -1};
    LevelDetail levelDetail; //!< Hades: what all its extension blocks say
  };
  const PresentedDetail& GetPresentedDetail() const { return m_presentedDetail; }
  //! Presented frames whose L1 differed from the previous presented frame, since the last call.
  unsigned int TakeL1Changes();
  //! Hades: the pictures of the enhancement layer that could not be imported (PrepareHardware(),
  //! drawn without the layer) since the last call
  unsigned int TakeLayerImportFailures()
  {
    return m_layerImportFailures.exchange(0, std::memory_order_relaxed);
  }
  //! Hades: the GPU time of each pass of the frames that were timed: one in PASS_SAMPLE_EVERY, or every
  //! one where advancedsettings.xml asks for it (<video><dvpasstimes>true</dvpasstimes></video>, read
  //! when the bridge is first initialized; PassSampleEvery()): the passes since the last call, the most
  //! time first, up to max (dvbridge_render_take_pass_times()); empty where the passes are not timed
  //! (a GL without GL_EXT_disjoint_timer_query)
  std::vector<dvbridge_pass_time> TakePassTimes(unsigned int max);
  //! ... the frames are timed one in so many (1: every one; 0: none)
  unsigned int PassSampleEvery() const { return m_passTimes ? m_passEvery : 0; }
  //! ... one frame in 8 by default: the times of the passes, which the player information and the log
  //! say, on any GPU without a setting, and nothing of it in the other seven frames
  static constexpr unsigned int PASS_SAMPLE_EVERY = 8;
  //! ... the times since the last call are not to be trusted (GL_GPU_DISJOINT_EXT): dropped
  void PassTimesLost();
  //! Hades: how the level 5 block that the display is sent describes what was drawn over the
  //! picture of the composed way (dvbridge_render_pack())
  enum class Cover
  {
    NONE, //!< nothing was drawn over it
    MEASURE, //!< something was: the edges it goes beyond measured (the GPU waited for)
    BARS, //!< something was: every edge that has bars (the GPU not waited for)
    //! something was, within the box of SetCoverBox(): the edges whose bars it reaches into, as
    //! measured or as supposed (the GPU not waited for)
    BOX,
  };
  //! Hades: the box of the raster that something is drawn in (x0, y0, x1, y1, rows from the top), for
  //! the next Pack() with Cover::BOX; supposed: not measured for this frame (dvbridge_render_set_cover_box())
  void SetCoverBox(const int box[4], bool supposed);
  //! Hades: the subtitles of the frame, for the next Pack(): the box of the raster they are drawn in
  //! (nullptr: none), and which subtitles are on (0: none), so that a bar that they keep coming over
  //! stays in the level 5 area sent (issue #40, dvbridge_render_set_subtitles())
  void SetSubtitles(const int box[4], unsigned int stream);
  //! Hades: the renderer's queue was emptied (a seek, a chapter, another stream), told before the frame
  //! after it is drawn: a bar held for subtitles that the seek lets go is armed again from the frame of
  //! the seek (dvbridge_render_seeked())
  void Seeked();
  bool Pack(unsigned int framebuffer, int width, int height, bool flipY, Cover cover = Cover::NONE);
  //! Hades: a transport frame that marks the end of the signal (video/dveos): black, with the
  //! packets of the last frame with EOS set (dvbridge_eos.h), into framebuffer as Pack() packs.
  //! packets: how many; false, with why, where there is no frame whose packets it can take.
  bool DrawEndOfStream(unsigned int framebuffer,
                       int width,
                       int height,
                       bool flipY,
                       unsigned int& packets,
                       const char*& why);
  //! Hades: a transport frame of black that sets the Dolby Vision signal up with the change of mode
  //! of a video that opens, before its first picture (CDVStartSignal): the metadata of a black
  //! picture of profile 8.1 (dvbridge_profile81_metadata(): identity mapping, BT.2020 PQ, level 1
  //! of black as dovi_tool clamps it for content mapping v2.9, a mastering display of 1000 to
  //! 0.005 cd/m2) prepared in the serializer of the renderer (dvbridge_render_signal()), and the
  //! codes of black that their DM header gives, into framebuffer as Pack() packs (the program of
  //! DrawEndOfStream(), with the packets as they are: EOS 0). packets: how many; false, with why,
  //! where it cannot be drawn (nothing is prepared then).
  bool DrawStartSignal(unsigned int framebuffer,
                       int width,
                       int height,
                       bool flipY,
                       unsigned int& packets,
                       const char*& why);
  //! Hades: ... it was presented (its metadata are committed: the first frame of the video takes
  //! another metadata id) or not; either way the renderer starts the video as a new stream
  //! (dvbridge_renderer_reset(): its first frame refreshes the scene), as after a native output
  void StartSignalPresented(bool presented);
  bool Presented(bool success);
  //! Hades: something was drawn into the PQ picture (GetPQFramebuffer()): the GUI, subtitles. Its
  //! area outside the place of the video is cleared again before the next picture; it is not
  //! otherwise (dvbridge_render_texture_drawn()).
  void PQTextureDrawn();
  //! Hades: what will be drawn over the picture of the next frame that is composed: Kodi's GUI,
  //! composited from this texture (width x height) as CWinSystemGbmGLESContext::CompositeGui()
  //! composites it, and nothing else; 0: not known. The picture that it is drawn over is then made
  //! only where it may reach (dvbridge_render_set_drawn()): the same bytes, less work.
  //! Hades: composite, the key of that composite (what decides the colours it draws from the
  //! texture's texels: its program and tables); a GUI drawn with the same key whose texels did not
  //! change keeps its packed bytes where it is opaque (the GUI cache: dvbridge_render_use_gui_cache()).
  //! 0: not known.
  //! Hades: inPlacePeak, the GUI white of that composite in units of 10000 cd/m2 where the packer is to
  //! composite the GUI itself from the texture, with the arithmetic of Kodi's composite into PQ
  //! (dvbridge_render_set_gui_in_place()); 0: the caller composites it (CompositeGui()), as before.
  //! Hades: inPlaceGamma, the tone curve of that composite (CGuiCompositeShaderGLES::GetGamma(): a pure
  //! power, or 0 for the sRGB EOTF), which the packer draws the same way.
  //! Hades: standardPeak, the same white where the packer of the converted transport is to composite
  //! the GUI as it packs a frame of standard Dolby Vision that goes out converted, in any frame, also
  //! one whose level 5 block is measured (dvbridge_render_set_gui_in_place_standard()); 0: not.
  void SetDrawnOver(unsigned int guiTexture,
                    int width,
                    int height,
                    uint64_t composite = 0,
                    float inPlacePeak = 0.0f,
                    float inPlaceGamma = 0.0f,
                    float standardPeak = 0.0f);
  //! Hades: the packer composites the GUI over the prepared frame itself (SetDrawnOver()): nothing is
  //! to be drawn into the PQ picture for it. False once the picture is made whole (CompletePicture()).
  bool GuiInPlace() const;
  //! Hades (3.0.1): what the GUI draws over the bars can be measured from its texture for a frame of the
  //! source transport whose packer composites it (inPlacePeak of SetDrawnOver() for any frame)
  bool CanCoverInPlace() const;
  //! Hades: the tile mask of what is drawn over the prepared frame, to the CPU without waiting
  //! (dvbridge_render_tiles_request(), _poll()): one byte a tile of 16 x 16 pixels, 240 x 135, row
  //! 0 the top of the raster. Request only after PrepareHardware() of a frame composed in the
  //! source transport with its GUI told (SetDrawnOver()); Poll: 1 where it is back (and serial that
  //! of its request), 0 where not yet, -1 where nothing waits.
  bool RequestDrawnTiles(unsigned int serial);
  int PollDrawnTiles(uint8_t* mask, unsigned int& serial);
  //! Hades: the picture of the prepared frame whole, for what else is drawn into it (PQ subtitles,
  //! a capture that reads it); false where that could not be done
  bool CompletePicture();
  //! Hades: how the Dolby Vision signal is sent from the next frame on: the composer's picture
  //! (true), or converted to BT.2020 (dvbridge_render_use_source_transport())
  void UseSourceTransport(bool use);
  //! Hades: ... and with it, a picture of profile 7 or 8 in IPT-PQ-c2 (dvbridge_render_use_ipt())
  void UseIpt(bool use);
  bool SourceTransportWanted() const { return m_sourceWanted; }
  //! Hades: Dolby Vision Low-Latency from the next frame on (dvbridge_render_set_low_latency()): the
  //! pictures mapped to the display as mapping says, packed without metadata; nullptr: as before.
  //! With <video><dvllpattern>true</dvllpattern> in advancedsettings.xml, a test pattern in place of
  //! the picture. False (and Low-Latency off) for a mapping the renderer does not take.
  bool SetLowLatency(const dvbridge_hdr10_mapping* mapping);
  bool LowLatency() const { return m_lowLatencyOn; }
  //! Hades: ... the peak of its target (cd/m2), 0 without it
  float LowLatencyPeak() const { return m_lowLatencyOn ? m_lowLatency.peak : 0.0f; }
  //! Hades: ... on, with this mapping (dvbridge_hdr10_mapping_same())
  bool LowLatencyMappingIs(const dvbridge_hdr10_mapping& mapping) const
  {
    return m_lowLatencyOn && dvbridge_hdr10_mapping_same(&m_lowLatency, &mapping);
  }
  //! Hades (since 3.0): the raster of the output, 3840x2160 or 1920x1080
  //! (dvbridge_render_set_raster()), with the packer of its size: asked for as the output is taken,
  //! and nothing is done where it is the one in use. False where it cannot be: native output does
  //! not start.
  bool SetRaster(int width, int height);
  int RasterWidth() const { return m_raster1080 ? 1920 : 3840; }
  int RasterHeight() const { return m_raster1080 ? 1080 : 2160; }
  //! Hades: HDR over the tunnel (dvbridge_render_set_tunnel()): the pictures of PrepareTunnel() are
  //! drawn as
  //! they are into the picture of the transport that the GUI is drawn over, and packed with no
  //! metadata
  //! (Pack()). False where the renderer cannot (nothing is changed); off by default.
  bool SetTunnel(bool on);
  bool Tunnel() const { return m_tunnelOn; }
  //! Hades: the picture (HDR10, HLG, HDR10+) drawn as it is, BT.2020 with its transfer, from the
  //! part of
  //! its source that `view` gives to the place that it gives in the 3840x2160 raster; false
  //! (nothing
  //! drawn, the reason in the log) where it cannot be: the frame is then not presented
  //! Hades (3.0): atOnce: packed as it is drawn, into the output (dvbridge_render_plain_packed()), where nothing is
  //! drawn over it: the same bytes. Where that cannot be, it is drawn the other way; after three failures of it,
  //! always
  bool PrepareTunnel(const Layer& base,
                     const dvbridge_plain& plain,
                     dvbridge_view view,
                     unsigned int tunnelSerial,
                     bool atOnce);
  //! Hades: the version of Dolby Vision display management that the display reads (from its
  //! Dolby VSVDB; 0 not known): with 2 or 3 the frames carry the content mapping v2.9 part of their
  //! metadata only. Logged when that starts or stops.
  void UseDisplayManagement(unsigned int version);
  //! Hades: the content mapping v4.0 setting (videoscreen.hadesdvcm40, DVBRIDGE_CM40_*), and the
  //! peak of the display as a 12-bit PQ level from its Dolby VSVDB (0 not known), from the next frame
  //! on; with <video><dvcm40default>true</dvcm40default></video> in advancedsettings.xml, as before,
  //! the default v4.0 part is added whatever the setting says. (Hades: declaredPeakPq, the peak that the
  //! Dolby VSVDB declares, also where displayPeakPq is one set by hand: for kodi.log, DVBlackStep.h)
  void UseContentMapping(int mode, unsigned int displayPeakPq, unsigned int declaredPeakPq = 0);
  //! Hades: a new video (DVBRIDGE::NewVideo(), any thread): the automatic choice of the content
  //! mapping v4.0 is made again for it, once (its decision lasts the video otherwise, also through
  //! the ends and starts of native output and a renderer made again)
  static void ContentMappingNewVideo();
  //! ... and the count of them: the video of now (DVBRIDGE::VideoNumber())
  static unsigned int ContentMappingVideo();
  //! Hades: whether the display is sent the trims of the metadata (levels 2 and 8, and 10) from
  //! the next frame on (dvbridge_render_send_trims()); true until said otherwise
  void SendTrims(bool send);
  //! Hades: the form of the metadata sent from the next frame on, to compare with what licensed
  //! players send (dvbridge_render_set_form(): the level 5 block, DVBRIDGE_L5_*; the blocks in the
  //! order of their level; level 254 with version 0; a neutral level 3 for content mapping v2.9);
  //! Hades' own (DVBRIDGE_L5_PLACED, the order of the video, nothing changed) until said otherwise
  void SetMetadataForm(int l5, bool levelOrder, bool l254Zero, bool l3Neutral);
  //! Hades: the black adjustment of standard (TV-led) output, in codes of the trim offset
  //! (videoscreen.hadesdvblackstep, dvbridge_render_set_black_step()); 0 by default
  void SetBlackStep(int step);
  //! Hades: the black lifted in the pixels of standard (TV-led) output, in luma codes of 12 bits at
  //! black, a choice that is not the most faithful (videoscreen.hadesdvblacklift,
  //! dvbridge_render_set_black_lift()); 0 by default, the picture's codes
  void SetBlackLift(int codes);
  //! Hades: brighter than mastered in standard (TV-led) output, in the pixels and the level 1 block
  //! sent, a choice that is not the most faithful (videoscreen.hadesdvbrighter,
  //! dvbridge_render_set_brighter(): DVBRIDGE_BRIGHTER_*); off by default
  void SetBrighter(int mode);
  //! Hades: ... where it starts (cd/m2) and the percent of its rise held back (videoscreen.hadesdvbrighterstart and
  //! videoscreen.hadesdvbrighteramount, dvbridge_render_set_brighter_shape()); 0, 0 by default: the curve as before
  void SetBrighterShape(int start, int held);
  //! The prepared frame goes out in the source transport
  bool SourceTransport() const { return m_prepared && m_pendingDetail.transport == 0; }

  // Hades: the check of the bytes of native output (<video><dvverify>, dvbridge_verify.h)
  //! What the check needs is made (about 200 MB of GPU memory); false when it cannot be
  bool VerifyBegin();
  //! ... and given back
  void VerifyEnd();
  bool Verifying() const { return m_verifier != nullptr; }
  /*!
   * \brief The reference of a frame: its picture drawn once more by a renderer of its own with
   *        every optimisation that must not change its bytes off (dvbridge_render_reference()), the
   *        way the frame was drawn, at its fidelity step-down level, from the transport state that
   *        it is drawn from. The enhancement picture is imported anew (not with the images kept of
   *        its surface), and also where its metadata reconstructs no residual with it (the frame
   *        leaves it out: the same bytes, it says).
   * \param direct drawn the way that writes the transport directly
   * \return false when it could not be drawn (nothing to compare)
   */
  bool VerifyDraw(const Layer& base,
                  const AVFrame* enhancement,
                  const CDVMetadataBuffer& metadata,
                  dvbridge_geometry geometry,
                  bool direct);
  //! The reference drew the residual of an enhancement layer
  bool VerifyResidual() const;
  //! The transport in the window, as it goes out, copied
  bool VerifyKeep();
  //! The last reference against the last copy, compared on the GPU (dvbridge_verify_compare())
  bool VerifyCompare(unsigned int tag);
  //! dvbridge_verify_take()
  int VerifyTake(dvbridge_verify_result& result, unsigned int timeoutMs);
  unsigned int VerifyWaiting() const { return dvbridge_verify_waiting(m_verifier); }

  /*!
   * \brief Hades: the GPU programs of the ways the frames of this stream can be drawn, made ready
   *        with its first frame before that is prepared (dvbridge_render_warm()), so that the frame
   *        that first needs one (GUI elements or subtitles over a picture drawn directly, another
   *        fidelity step-down level, the enhancement layer resynchronizing after a seek) is not
   *        late for it on a GPU with little time to spare. Nothing that is presented changes.
   * \param levels the step-down levels that the frames can be drawn at (bit n: level n)
   * \param allowPacked frames without GUI elements may be drawn directly
   * \param budgetMs renders are made while less time than this has passed
   */
  void Warm(const Layer& base,
            const AVFrame* enhancement,
            const CDVMetadataBuffer& metadata,
            dvbridge_geometry geometry,
            unsigned int levels,
            bool allowPacked,
            double budgetMs);

  // Hades: a Dolby Vision picture reconstructed for output as HDR10. A bridge is set up for
  // this or for native output, not for both.
  bool InitializeConversion(bool allowSoftware = false);
  //! Reconstruct the picture at its place in a picture of the size of the output
  //! \param serial tells this picture from every other one that comes here, never 0: Kodi
  //!        draws its frame at every refresh, also while it is paused, and a picture that is
  //!        asked for again at the same place is not reconstructed again
  //! \param epoch Hades: the run of the stream the picture is of (VideoPicture::doviSourceEpoch,
  //!        ConvertedEpoch())
  //! \return false when it could not be. The picture before it is still there when nothing of
  //!         this one was drawn (its metadata does not hold, a layer cannot be imported) and,
  //!         Hades, also when the draw itself failed halfway: the engine draws into a second
  //!         picture while it keeps the last whole one (dvbridge_render_hdr10_last()). Only where
  //!         the GPU does not give that second picture is there none after such a failure, and
  //!         CopyConversion() fails until one is drawn. Such a picture is tried again when it is
  //!         asked for again.
  bool PrepareConversion(const Layer& base,
                         const AVFrame* enhancement,
                         const CDVMetadataBuffer& metadata,
                         dvbridge_view view,
                         int width,
                         int height,
                         unsigned int serial,
                         bool layerNotDecoded = false,
                         uintptr_t epoch = 0);
  //! Hades: a picture that is not reconstructed (HDR10, HLG), of the colour given, mapped as
  //! SetConversionMapping() says (dvbridge_render_plain()) into the picture that CopyConversion()
  //! copies, as PrepareConversion() does with a reconstructed one: false when it could not be
  //! drawn, the picture before it still there
  bool PreparePlain(const Layer& base,
                    const dvbridge_plain& plain,
                    dvbridge_view view,
                    int width,
                    int height,
                    unsigned int serial);
  //! Hades: a picture drawn aside for the video analyser (DrawAside()): a texture of RGB whose channels are
  //! 10-bit codes in full range, its first row the top
  struct AsidePicture
  {
    unsigned int texture = 0;
    int width = 0;
    int height = 0;
  };
  //! Hades: the picture that PrepareConversion() (metadata given), PreparePlain() (plain given) or native
  //! output drew last, drawn again aside for the video analyser by a renderer of its own
  //! (dvbridge_render_aside(), with what of this bridge's renderer chooses another picture on purpose): with
  //! mapping nullptr, as composed (of Dolby Vision, the reconstruction alone: BT.2020, PQ); else mapped as
  //! mapping says (the settings saved, where a picture profile changed them), with this bridge's 3D LUT and
  //! upscaler. view and the size as for PrepareConversion(); the place of the picture is the whole of it
  //! where view's destination is. Each of the two kinds keeps its renderer until DropAside(). Nothing of
  //! the bridge's own pictures changes. false: none was drawn.
  bool DrawAside(const Layer& base,
                 const AVFrame* enhancement,
                 const CDVMetadataBuffer* metadata,
                 const dvbridge_plain* plain,
                 dvbridge_view view,
                 int width,
                 int height,
                 const dvbridge_hdr10_mapping* mapping,
                 AsidePicture& picture);
  //! Hades: lets go of the renderers of DrawAside() (the video analyser closed, or the bridge goes)
  void DropAside();
  //! Hades: the upscaler of the pictures that PreparePlain() draws (dvbridge_upscale.h,
  //! videoplayer.hadesupscaler*), after InitializeConversion(); (V11) or, on the bridge of native output, of
  //! the pictures of Dolby Vision that it draws larger than they are: its shaders loaded from Kodi's system
  //! folder for this bridge's GPU, once, and kept until another one is asked for. 0 (OFF): none, and
  //! every picture is drawn as before. false: it could not be loaded (why says why), and there is none.
  bool SetUpscaler(int method, std::string& why);
  //! Hades: the last steps of the colour of the pictures that this bridge maps to the display or draws as they are (the
  //! film's own colour by hand, the fine adjustment of the display, its 3D LUT and its greys: dvbridge_lut_chain), from
  //! the next picture on (one that is asked for again is drawn again); nullptr: none, every picture as before, bit for
  //! bit. The caller keeps them while they are set, and a renderer made again takes them. Never applied to native Dolby
  //! Vision that the TV maps, nor to HDR over the tunnel, whatever is set (dvbridge_render_set_luts()). half: the left
  //! half of each picture without the display's, to compare
  void SetLuts(const dvbridge_lut_chain* chain, bool half = false);
  //! Hades: the picture kept is drawn again where it is asked for again (what it is drawn with changed)
  void DrawAgain() { m_convertSerial = 0; }
  //! Hades: ... the last picture drawn had them
  bool LutApplied() const { return m_renderer && dvbridge_render_lut_applied(m_renderer); }
  //! Hades: ... a render with it failed on this GPU: the pictures are drawn without it until another one is set
  bool LutFailed() const { return m_renderer && dvbridge_render_lut_failed(m_renderer); }
  //! Hades: how much the copies of CopyConversion() sharpen the picture (PictureExtras.h, dvbridge_gl_copier_sharpen()),
  //! 0 to 1, with the weights of its luma; 0: not, the copies of before. The pictures are kept as values, not as the
  //! codes of the window, while they are sharpened (SetConversionTarget(), called after this).
  void SetSharpness(float strength, const std::array<float, 3>& luma);
  //! Hades: whether the overshoot of the filter beside an edge of the chroma is taken out of the pictures of
  //! PreparePlain() (dvbridge_render_set_chroma_edges()); never of one of Dolby Vision
  void SetChromaEdges(bool on);
  //! Hades: the last picture of PreparePlain() (V11: or of native output) was drawn with the upscaler's shaders
  bool Upscaled() const { return m_renderer && dvbridge_render_upscaled(m_renderer); }
  const dvbridge_picture_info* DrawnPictureInfo() const
  {
    if (!m_convertCopied || m_convertRequest != m_convertPath)
      return nullptr;
    return dvbridge_render_picture_info(m_renderer);
  }
  //! Hades: the tone curve of the last picture that this bridge mapped to a display, in numbers, with the mapping that it
  //! had or another one of the same display (dvbridge_render_curve())
  bool Curve(const dvbridge_hdr10_mapping* mapping, float ofPeak, const std::vector<float>& film, std::vector<float>& shown,
             dvbridge_curve* told = nullptr) const
  {
    shown.resize(film.size());
    return m_renderer && dvbridge_render_curve(m_renderer, mapping, ofPeak, film.data(), shown.data(),
                                               static_cast<int>(film.size()), told);
  }
  //! Hades: libplacebo could not draw them on this GPU (the picture was drawn without them)
  bool UpscalerFailed() const { return m_renderer && dvbridge_render_upscaler_failed(m_renderer); }
  //! Hades: a picture of Dolby Vision drawn with them was not composed by the composer of ETSI GS
  //! CCM 001 (they read the luma of its base layer): it was drawn again without them
  bool UpscalerUncomposed() const
  {
    return m_renderer && dvbridge_render_upscaler_uncomposed(m_renderer);
  }
  //! Hades: the run of the stream of the last picture that was reconstructed (PrepareConversion())
  uintptr_t ConvertedEpoch() const { return m_convertEpoch; }
  //! Hades: the last PrepareConversion() or PreparePlain() drew its picture now: false where it was there already (a
  //! picture asked for again at the same place, or one that the renderer took from the texture that held it,
  //! dvbridge_render_set_picture()) or could not be drawn
  bool ConversionDrawnNow() const { return m_convertDrawnNow; }
  //! Hades: nothing reconstructed is in the frame that goes out next (its base layer, or no
  //! video), for the player information
  static void ConversionNotShown();
  //! Copy the last picture that was reconstructed into a framebuffer of that size whose first
  //! row is the bottom one, at its place
  //! \param limited into the limited range, as Kodi's video goes when its output is set to it
  //! \param area Hades: the pixels of the framebuffer that are the video's in this frame (the
  //!        place of DVBRIDGE::PlaceConversion(), from the top left): the picture is copied where
  //!        its own place is within them, and the rest of them is made black. They differ only for
  //!        a picture kept from another place (shown again for one that could not be
  //!        reconstructed). nullptr: the place of the picture.
  //! \param shiftX, shiftY Hades: the picture is copied this many pixels to the right and down from
  //!        its place (the right eye of a window split between the eyes, where it was placed in the
  //!        left one: CWinSystemGbmGLESContext::PlainPictureEye()); area is where it goes, moved
  //! Hades: the stage of the last thing it could not do (Fail()), for the line of kodi.log where
  //! the reconstruction of a video is given up (CWinSystemGbmGLESContext::DVConversionWhy())
  const std::string& LastFailure() const { return m_lastFailure; }
  bool CopyConversion(unsigned int framebuffer,
                      int width,
                      int height,
                      bool limited,
                      const dvbridge_gl_rect* area = nullptr,
                      int shiftX = 0,
                      int shiftY = 0);
  //! The renderer dropped its buffers. Keep GPU resources, never their old contents.
  void DiscardConvertedPicture()
  {
    m_convertSerial = 0;
    m_convertDrawn = false;
    m_convertDrawnNow = false;
    m_convertCopied = false;
  }
  //! What was reconstructed with this bridge, for the log
  void LogConversion() const;
  //! Hades: the framebuffer that CopyConversion() copies the pictures that follow to, and the range
  //! it writes (dvbridge_render_hdr10_store()): before PrepareConversion() or PreparePlain(), after
  //! InitializeConversion(). Into a 10-bit window in full range the picture is kept as its codes. A
  //! picture that was drawn in the other form is drawn again. codeBits: the bits of the codes that
  //! a floating-point window becomes (CWinSystemBase::GetOutputCodeBits()), for its limited range.
  //! \param form whether the pictures may be kept as the pixels of that framebuffer, dithered and in its range, or
  //!        drawn into it at once (DVConversionWay.h): not where something reads their values or shows them moved from
  //!        their place, nor where the bytes would not be the same (DVBRIDGE::DrawnAtOnceExact())
  void SetConversionTarget(unsigned int framebuffer, bool limited, int codeBits, bool form = false);
  //! Hades: a picture given to the renderer, of that serial, whose Dolby Vision metadata refuse to be mapped or are
  //! not there: the picture before it is shown again in its place, so it is kept (any thread)
  static void ConversionWillRefuse(unsigned int serial) { m_convertRefused.store(serial, std::memory_order_relaxed); }
  //! The mapping to the display of the pictures that follow (dvbridge_render_hdr10_mapping()),
  //! after InitializeConversion(). A picture that was drawn with another one is drawn again.
  void SetConversionMapping(const dvbridge_hdr10_mapping& mapping);
  //! A mapped base layer can use the same bridge as a Dolby Vision reconstruction.
  //! Only report the layers of a copied reconstruction from the current video.
  bool CopiedDVPicture() const
  {
    return m_convertCopied && m_convertPath == ConversionPath::REBUILT &&
           m_convertRequest == m_convertPath && m_convertVideo == ContentMappingVideo();
  }
  //! The layers of the last picture that was reconstructed, as the player information names
  //! them (PresentedDetail): "FEL", "FELGAP", "MELSKIP" (a MEL layer that was not decoded),
  //! "MEL", "BL"; "" before the first one
  const char* ConversionLayers() const { return m_convertLayers; }
  //! Hades: what the extension blocks of the RPU of that picture say (the level table of the page)
  const LevelDetail& ConversionLevels() const { return m_convertLevels; }
  //! Hades: the GL texture of the last picture that was reconstructed whole (the one CopyConversion()
  //! copies), its size, and the place of the picture in it (from its top left): for what measures it
  //! (Dolby Vision sent as HDR10+). false when there is none.
  bool ConversionPicture(unsigned int& texture, int& width, int& height, dvbridge_view& place) const;
  //! Hades: how the last picture that was reconstructed was composed (DVBRIDGE_COMPOSED_*)
  int ConversionComposed() const { return m_convertComposed; }
  /*!
   * \brief What an HDR10 output is told of such a picture
   * \param[out] output the picture as it is sent: PQ, BT.2020, 10 bits; the luminance of the
   *             mastering display and the light levels of its Dolby Vision metadata, which
   *             describe the picture that is sent, and none where that metadata gives none
   *             (those of the stream describe its base layer); the primaries of the stream, if
   *             it has them
   * \param mapping Hades: where the picture is mapped to the display, what describes the picture
   *        then (dvbridge_hdr10_static_mapped()): the display's peak as the mastering maximum and
   *        MaxCLL, the black of the source, MaxFALL not known, the display's gamut as primaries
   * \return whether the picture had Dolby Vision metadata to take those from
   */
  static bool ConversionOutput(const VideoPicture& picture,
                               VideoPicture& output,
                               const dvbridge_hdr10_mapping* mapping = nullptr);
  /*!
   * \brief Hades: what an output that takes no HDR10 is told of such a picture mapped to SDR
   *        (dvbridge_sdr_mapping())
   * \param[out] output an SDR picture of BT.709 (primaries, transfer and matrix), at the depth of
   *             the stream, as Kodi sets the output up for the picture it shows; no HDR metadata
   * \return true: nothing of it is taken from the picture's Dolby Vision metadata
   */
  static bool ConversionOutputSdr(const VideoPicture& picture, VideoPicture& output);
  /*!
   * \brief Hades: what an HDR10 output is told of an HDR10 or HDR10+ picture that is not
   *        reconstructed, adapted to the display (mapping: its peak and gamut, DVBRIDGE_HDR10_TARGET_
   *        HDR10)
   * \param[out] output the picture as it is sent: PQ, BT.2020, at the depth of the stream; where the
   *             curve takes its peak (the mastering display's, else MaxCLL: as libplacebo takes it)
   *             above that of the display, the peak of the display as the mastering maximum and as
   *             MaxCLL (MaxCLL kept where it is lower), MaxFALL not known (the mapping changes the
   *             average of a frame); else the values of the video; the primaries of the gamut it is
   *             mapped into; never HDR10+ (its dynamic metadata describe the picture as mastered)
   * \return false where the mapping is no adaptation to a display (off, or to SDR)
   */
  static bool ConversionOutputAdapted(const VideoPicture& picture,
                                      VideoPicture& output,
                                      const dvbridge_hdr10_mapping& mapping);

private:
  bool Fail(const char* stage);
  std::string m_lastFailure; //!< see LastFailure()
  void LogEarlyMask(bool packed);
  //! Hades: what the renderer noticed of the stream (its level 5 offsets read as those of a
  //! master, reserved levels left out, layers of another bit depth than their RPU), once each
  void LogNotes();
  //! Hades: why the metadata of a frame cannot be sent natively (dvbridge_render_refused()), once
  //! for each reason in a stream
  void LogRefusal(const char* why);
  //! Hades: why a frame was not drawn (what: for the way it was being drawn; why: the bridge's
  //! fixed text), once for each reason in a stream
  void LogWhy(const char* what, const char* why);
  //! The composer of the renderer, as UseComposer() asked (with a renderer that has just been made)
  void UseComposerSetting();
  //! The gamut mapping table of the renderer, as UseGamutTable() asked
  void UseGamutSetting();
  //! Hades: the MMR of the composer with a table per axis, as advancedsettings.xml asks (dvmmrtable),
  //! else where it is the lighter program on this GPU (DVMmrTableChoice.h); with a renderer that has
  //! just been made
  void UseMmrTableSetting();
  //! Hades: the default content mapping v4.0 part for RPUs without one, where advancedsettings.xml asks
  //! for it (dvcm40default; with a renderer of native output that has just been made)
  void UseCm40DefaultSetting();
  //! Hades: every frame sent as the first picture of a scene, where advancedsettings.xml asks for it
  //! (dvscenerefreshall; with a renderer of native output that has just been made)
  void UseSceneRefreshSetting();
  static double PQToNitsLevel(unsigned int level);
  //! Hades: which gamut mapping table the last mapping took, when that is new (once for a table
  //! and its format)
  void LogGamutTable();
  //! Hades: whether the gamut mapping table of a mapping to the display is made ahead, as
  //! advancedsettings.xml says (dvgamutahead; with a renderer that has just been made)
  void UseGamutAheadSetting();
  //! Hades: how the gamut mapping table that libplacebo took was made (ahead, on a thread of its
  //! own, or while a picture waited for it), once for each table it takes
  void LogGamutMade();
  //! Take the OpenGL errors that earlier drawing left in the context, before libplacebo runs
  //! \param before what runs next, for the log
  void TakeStaleGLErrors(const char* before);
  //! Hades: the GPU programs of earlier sessions for libplacebo (see dvbridge_cache.h), given to
  //! m_gl; and what was made since, written for the next ones
  void UseShaderCache();
  static void SaveShaderCache();
  //! Hades: how many programs were compiled for the video that ended (m_programsAtStart)
  void LogShaderPrograms();
  //! Hades: the cache that UseShaderCache() gave m_gl (nullptr: none)
  pl_cache m_shaderCache = nullptr;
  //! The programs in the cache when the ways of drawing of the video started to be made ready, and
  //! when they were (-1: not known); LogShaderPrograms() says how many were compiled since
  int m_programsAtStart = -1;
  int m_programsAfterWarm = -1;
  //! Hades: see VerifyBegin()
  dvbridge_verifier* m_verifier = nullptr;
  //! Hades: the enhancement surfaces imported so far, kept (see dvbridge_dmabuf.h); and how
  //! many imports reused one and made one, when that was last logged
  dvbridge_dmabuf_cache* m_layerCache = nullptr;
  unsigned long m_layerCacheLogged[2] = {0, 0};
  void LogLayerCache();
  //! Hades: see PrepareHardware()
  bool m_layerWithoutResidual = false;
  bool m_layerNotDecoded = false;
  bool m_ccmComposer = true; //!< Hades: see UseComposer()
  bool m_fineGamut = false; //!< Hades: see UseGamutTable()
  bool m_gamutLogged = false; //!< Hades: see LogGamutTable()
  bool m_gamutAhead = true; //!< Hades: see UseGamutAheadSetting()
  unsigned int m_gamutMadeLogged = 0; //!< Hades: see LogGamutMade()
  dvbridge_gamut_table m_gamutLast{};
  DVBRIDGE::DiagnosticFailures m_failures;
  unsigned int m_staleGLErrors = 0; //!< times that TakeStaleGLErrors() found some
  bool m_reportedFrame{false};
  //! Hades: the edges held in the level 5 area for subtitles, as kodi.log said them last (Pack())
  unsigned int m_subtitleHeldSaid{0};
  //! Hades: the layers of the video and the RPU of its first picture drawn, in the log once a video,
  //! whichever bridge draws it (DVBridgeLayers.h). layer: the enhancement layer as imported, or nullptr;
  //! layerFrame: that layer as decoded (also one set aside, or one that could not be imported), or
  //! nullptr; layerMapping: its dma-buf mapping (dvbridge_dmabuf::mapping), or nullptr
  static void ReportLayers(const Layer& base,
                           const Layer* layer,
                           const AVFrame* layerFrame,
                           const AVFrame* layerMapping,
                           bool layerNotDecoded,
                           bool layerSetAside,
                           const CDVMetadataBuffer& metadata);
  // All methods, including destruction, require the owning GL context/thread.
  pl_log m_log = nullptr; //!< libplacebo's warnings and errors, into Kodi's log
  std::atomic<unsigned int> m_logMessages{0}; //!< libplacebo messages of this renderer
  pl_opengl m_gl = nullptr;
  dvbridge_renderer* m_renderer = nullptr;
  //! Hades: the upscaler of PreparePlain() or of native output (SetUpscaler()), freed before the GPU it is of
  dvbridge_upscaler m_upscaler{};
  //! Hades: the renderers of DrawAside(), made when it is first asked: the picture as composed, and as
  //! another mapping maps it (destroyed before the upscaler and the 3D LUT that they may draw with)
  std::array<dvbridge_renderer*, 2> m_aside{};
  //! Hades: the 3D LUT of the display (SetLut()); the caller's
  dvbridge_lut_chain m_luts{};
  uint64_t m_lutSignature = 0; //!< of m_luts (0: none)
  bool m_lutHalf{false}; //!< ... and the left half of the picture without it
  //! Hades: SetSharpness()
  float m_sharpness = 0.0f;
  std::array<float, 3> m_sharpnessLuma{};
  //! Hades: SetChromaEdges()
  bool m_chromaEdges = false;
  dvbridge_gl_packer* m_packer = nullptr;
  //! Hades: a pack that composites the GUI failed on this GPU (said once in the log)
  bool m_packerGuiFailedSaid = false;
  pl_tex m_scanout = nullptr;
  bool m_direct = false;
  bool m_directUsable = true;
  unsigned int m_directFailures = 0; //!< packed-path failures on frames the float path drew
  DVBRIDGE::CMenuPictures m_menuPictures; //!< Hades: what only frames with something over the picture use
  //! the highest dvbridge_render_early_mask() seen, without and with packing, for the log
  int m_earlyMask[2] = {0, 0};
  bool m_prepared = false;
  bool m_packed = false;
  PresentedDetail m_pendingDetail;
  PresentedDetail m_presentedDetail;
  unsigned int m_l1Changes = 0;
  std::atomic<unsigned int> m_layerImportFailures{0}; //!< Hades: TakeLayerImportFailures()
  unsigned m_pendingInfo = 0;
  unsigned int m_framebuffer = 0;
  bool m_sourceWanted = false; //!< see UseSourceTransport()
  bool m_iptWanted = false; //!< see UseIpt()
  bool m_passTimes = false; //!< Hades: the passes are timed (TakePassTimes())
  unsigned int m_passEvery = PASS_SAMPLE_EVERY; //!< Hades: ... one frame in so many (SamplePasses())
  unsigned int m_passFrame = 0; //!< Hades: ... the frames counted for it
  //! Hades: whether this frame's passes are timed, one frame in m_passEvery: called as each frame
  //! begins to be drawn (dvbridge_render_sample_passes())
  void SamplePasses();
  //! Hades: the passes timed, one frame in PASS_SAMPLE_EVERY or every one (as Initialize() is made)
  void TimePasses(bool everyFrame);
  //! Hades: the check of the GUI cache (advancedsettings.xml dvguicachecheck): frames, tiles copied,
  //! tiles packed into it and tiles copied that were not the bytes packed again, since the last line
  bool m_guiCacheCheck = false;
  //! Hades: Initialize() said that the rows of 4:2:2 chroma are made by the compute pass
  //! (dvcomputerows); LogNotes() says once if it fails afterwards
  bool m_computeRowsSaid = false;
  //! Hades: and that the conversion of the IPT tunnel is made by its compute pass
  bool m_computeIptSaid = false;
  //! Hades: a prepared frame took the picture of the frame before it (Reused()), and the log said
  //! so in this video (Prepare(); Reset() forgets it)
  bool m_reusedSaid = false;
  bool m_layerTimeSaid = false; //!< Hades: that a layer came with another time than its picture, once a video
  //! Hades: what the log said of how the mapping to the display takes the PQ curves (LogNotes())
  int m_pqTablesSaid = 0;
  unsigned m_guiCacheFrames = 0;
  unsigned long long m_guiCacheTiles[3] = {0, 0, 0};
  bool m_guiCacheDiffered = false;
  //! Hades: see SetRaster()
  bool m_raster1080 = false;
  //! Hades: see SetTunnel()
  bool m_tunnelOn = false;
  unsigned int m_tunnelDrawn = 0;
  //! Hades (3.0): pictures that could not be packed as they were drawn, and whether one that was is in the log
  unsigned int m_tunnelAtOnceFailed = 0;
  bool m_tunnelAtOnceSaid = false;
  //! Hades: see SetLowLatency()
  bool m_lowLatencyOn = false;
  bool m_llPattern = false;
  dvbridge_hdr10_mapping m_lowLatency{};
  bool m_trimsWanted = true; //!< Hades: see SendTrims()
  int m_blackStep = 0; //!< Hades: see SetBlackStep()
  int m_blackLift = 0; //!< Hades: see SetBlackLift()
  int m_brighter = 0; //!< Hades: see SetBrighter()
  int m_brighterStart = 0; //!< Hades: see SetBrighterShape()
  int m_brighterHeld = 0;
  int m_l5Form = 0; //!< Hades: see SetMetadataForm()
  unsigned int m_formWanted = 0;
  const char* m_sourceWhyLogged = nullptr; //!< why a frame went out converted, last logged
  //! Hades: the reasons of refused metadata and of frames not drawn logged in this stream
  //! (LogWhy()), up to eight
  std::array<std::pair<const char*, const char*>, 8> m_refusalsLogged{};
  std::size_t m_refusalsCount = 0;
  unsigned int m_displayManagement = 0; //!< see UseDisplayManagement()
  int m_cm40Mode = 0; //!< see UseContentMapping(): as asked
  unsigned int m_cm40PeakPq = 0;
  unsigned int m_declaredPeakPq = 0; //!< Hades: see UseContentMapping()
  int m_cm40Applied = -1; //!< ... and as given to the renderer (with the expert switch), for the log
  int m_refreshAllApplied = -1; //!< Hades: UseSceneRefreshSetting(), as given, for the log
  bool m_cm40Revoked = false; //!< the automatic choice was taken back in the stream of now (told once)
  //! Hades: the decision of the automatic choice of the video of now, kept here for a renderer that is
  //! made again within the video (KeepCm40Decision(), Cm40Video())
  dvbridge_cm40_decision m_cm40Decision{};
  //! Hades: the frames prepared now are of the video of their picture (Layer::video; 0, and the menus: the
  //! video of now; dvbridge_cm40_video_of()), and the decision kept for it; and the decision of the frame
  //! committed, kept
  void Cm40Video(unsigned int picture, bool menus);
  void KeepCm40Decision();
  //! Hades: the video whose level 5 offsets are left aside, and why (IgnoreL5())
  unsigned int m_l5Video = 0;
  unsigned int m_l5Offsets[4] = {};
  const char* m_l5Why = nullptr;
  //! Hades: the video whose level 5 offsets are read as offsets of its picture (ReadL5OfPicture())
  unsigned int m_l5PictureVideo = 0;
  bool m_l5Picture = false;
  bool m_conversion = false; //!< set up by InitializeConversion()
  dvbridge_gl_copier* m_copier = nullptr;
  dvbridge_gl_eos* m_eos = nullptr; //!< Hades: see DrawEndOfStream()
  dvbridge_view m_convertView{}; //!< of the last picture that was reconstructed
  int m_convertWidth = 0;
  int m_convertHeight = 0;
  // A mapped base layer and a reconstruction can have the very same serial and view.
  // Keep what is being requested separate from what the last complete texture contains.
  enum class ConversionPath : uint8_t
  {
    REBUILT,
    MAPPED,
    UPSCALED_PQ,
    UPSCALED_HLG,
    UPSCALED_SDR_709,
    UPSCALED_SDR_2020
  };
  void RequestConversion(unsigned int video, ConversionPath path);
  unsigned int m_convertVideo = 0;
  ConversionPath m_convertRequest = ConversionPath::REBUILT;
  ConversionPath m_convertPath = ConversionPath::REBUILT;
  bool m_convertCopied = false; //!< safe to repeat if a later picture cannot be drawn
  //! The last picture that came to be reconstructed: its serial (0: none), where it was to go,
  //! and whether it was reconstructed
  unsigned int m_convertSerial = 0;
  dvbridge_view m_convertAsked{};
  int m_convertAskedEye = 0; //!< Hades: Layer::view of the picture asked
  int m_convertAskedWidth = 0;
  int m_convertAskedHeight = 0;
  bool m_convertDrawn = false;
  bool m_convertDrawnNow = false; //!< see ConversionDrawnNow()
  uintptr_t m_convertEpoch = 0; //!< see ConvertedEpoch()
  unsigned int m_converted = 0; //!< pictures reconstructed for output as HDR10
  unsigned int m_convertedFel = 0; //!< ... with the residual of their enhancement layer
  unsigned int m_convertFailed = 0; //!< ... that could not be
  const char* m_convertLayers = ""; //!< see ConversionLayers()
  LevelDetail m_convertLevels; //!< see ConversionLevels()
  int m_convertComposed = 0; //!< see ConversionComposed()
  unsigned int m_convertedReshaped = 0; //!< ... of them composed by libplacebo's reshaping
  dvbridge_hdr10_mapping m_convertMapping{}; //!< see SetConversionMapping()
  bool m_convertMappingSet = false;
  //! Hades: the pictures are kept as 10-bit codes (SetConversionTarget()); -1 before it is told, 2 in the form of
  //! the window (m_convertForm)
  int m_convertCodes = -1;
  dvbridge_gl_copy_form m_convertForm{};
  //! ... and drawn at once into it: how the next one is, that framebuffer, and whether the last one was, with the
  //! pictures drawn so and those drawn again because they were shown again
  bool DrawConversion(bool again,
                      unsigned int serial,
                      int width,
                      int height,
                      const std::function<bool()>& draw);
  pl_tex WrapOutput(unsigned int framebuffer, int width, int height);
  void ForgetOutputs();
  DVBRIDGE::CConversionWay m_convertWay;
  static inline std::atomic<unsigned int> m_convertRefused{0};
  unsigned int m_convertFramebuffer = 0;
  int m_convertWindowLevels = 0;
  bool m_convertAtOnce = false;
  unsigned int m_convertedAtOnce = 0;
  unsigned int m_convertedForRepeat = 0;
  struct Output
  {
    unsigned int framebuffer;
    int width, height, levels;
    pl_tex texture;
  };
  std::vector<Output> m_outputs;
  //! Hades: a mapping to SDR was asked for and the renderer did not take it: nothing is drawn
  bool m_convertSdrRefused = false;
  unsigned m_convertInfo = 0; //!< CDVPlaybackInfo of the last picture that was reconstructed
  unsigned int m_plainMapped = 0; //!< Hades: pictures not reconstructed, mapped (PreparePlain())
  unsigned int m_plainFailed = 0; //!< ... that could not be
  //! Hades: the metadata of the frames of graphics (PrepareGraphics()): their white, whether they start a
  //! scene, and the time of the last frame; whether they are made, and for Low-Latency (no metadata then)
  AVDOVIMetadata* m_graphics = nullptr;
  size_t m_graphicsSize = 0;
  bool m_graphicsMade = false;
  bool m_graphicsLowLatency = false;
  int m_graphicsWhite = 0;
  bool m_graphicsScene = false;
  //! ... the expansion of an SDR video under the GUI that they were made for, with the display's peak, what they
  //! say, and why an expansion asked for was not taken
  int m_graphicsExpand = 0;
  int m_graphicsStart = 0;
  int m_graphicsHeld = 0;
  unsigned int m_graphicsPeak = 0;
  dvbridge_graphics_range m_graphicsRange{};
  const char* m_graphicsWhy = nullptr;
  double m_graphicsPts = 0;
};
