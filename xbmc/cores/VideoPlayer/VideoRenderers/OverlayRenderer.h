/*
 *      Initial code sponsored by: Voddler Inc (voddler.com)
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BaseRenderer.h"
#include "OverlayVisibleSet.h"
#include "SubtitleBars.h"
#include "SubtitleKeptPosition.h"
#include "SubtitleLift.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"
#include "cores/VideoPlayer/DVDSubtitles/SubtitlesStyle.h"
#include "settings/SubtitlesSettings.h"
#include "threads/CriticalSection.h"
#include "utils/Observer.h"

#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <vector>

typedef struct ass_image ASS_Image;

class CDVDOverlay;
class CDVDOverlayPip;
class CDVDOverlayLibass;
class CDVDOverlayImage;
class CDVDOverlaySpu;
class CDVDOverlaySSA;
class CDVDOverlayText;

namespace OVERLAY {

  struct SRenderState
  {
    float x;
    float y;
    float width;
    float height;
  };

  /*! \brief Transparent fraction of an overlay quad, inward from each edge */
  struct SContentInset
  {
    float left{0.0f};
    float top{0.0f};
    float right{0.0f};
    float bottom{0.0f};
  };

  /*!
   * \brief Mark the entire GUI dirty so the next render pass runs
   *  (not skipped). Overlays (subtitles, debug OSD) are not CGUIControls
   *  and do not set m_controlDirtyState automatically; callers invoke
   *  this at overlay state transitions and on per-frame updates where
   *  needed (debug OSD).
   */
  void MarkDirty();

  class COverlay
  {
  public:
    static std::shared_ptr<COverlay> Create(const CDVDOverlayImage& o, CRect& rSource);
    static std::shared_ptr<COverlay> Create(const CDVDOverlaySpu& o);
    static std::shared_ptr<COverlay> Create(ASS_Image* images, float width, float height);
    /*!
     * \brief Hades: a picture of the window of a disc (only with OpenGL ES)
     * \param painter what draws all of them, made with the first one: kept by the caller for as
     *        long as the context of GL is
     */
    static std::shared_ptr<COverlay> Create(const CDVDOverlayPip& o,
                                            std::shared_ptr<void>& painter);

    COverlay();
    virtual ~COverlay();

    virtual void Render(SRenderState& state) = 0;

    enum EType
    {
      TYPE_NONE,
      TYPE_TEXTURE
    } m_type;

    enum EAlign
    {
      ALIGN_SCREEN,
      ALIGN_SCREEN_AR,
      ALIGN_VIDEO,
      ALIGN_SUBTITLE
    } m_align;

    enum EPosition
    {
      POSITION_ABSOLUTE,
      POSITION_ABSOLUTE_SCREEN,
      POSITION_RELATIVE
    } m_pos;

    float m_x{0};
    float m_y{0};
    float m_width{1.0f};
    float m_height{1.0f};
    float m_source_width{0}; // Video source width resolution used to calculate aspect ratio
    float m_source_height{0}; // Video source height resolution used to calculate aspect ratio

    // pixels are already HDR, matching video's colorimetry
    bool m_isHDROverlay{false};
    // Picture of subtitle text (PGS, VobSub), as opposed to e.g. menu graphics
    bool m_isBitmapSubtitle{false};
    //! Hades: what a Blu-ray disc draws itself (menus, BD-J): CDVDOverlay::IsDiscMenu()
    bool m_isDiscMenu{false};
    //! Hades: the window of a disc's commentary (CDVDOverlayPip)
    bool m_isDiscPip{false};
    unsigned int m_subtitleStream{0};
    SContentInset m_contentInset;
    //! Hades: the part of a text that this picture has above the controls of the player
    KODI::SUBTITLES::LIFT::Move m_lifted;

  protected:
    /*!
     * \brief Given the resolution ratio determines if it is a 4/3 resolution
     * \param resRatio The resolution ratio (the results of width / height)
     * \return True if the ratio refer to a 4/3 resolution, otherwise false
     */
    bool IsSquareResolution(float resRatio) { return resRatio > 1.22f && resRatio < 1.34f; }
  };

  class CRenderer : public Observer
  {
  public:
    CRenderer();
    virtual ~CRenderer();

    // Implementation of Observer
    void Notify(const Observable& obs, const ObservableMessage msg) override;

    void AddOverlay(std::shared_ptr<CDVDOverlay> o, double pts, int index);
    /*!
     * \brief Hades: the overlays drawn with the picture of the slot index, each with the time it
     *        is drawn at, in place of those it had (a pause: OverlaySelection.h); false where
     *        they are the same, at the same times
     */
    bool SetOverlays(int index,
                     const std::vector<std::pair<std::shared_ptr<CDVDOverlay>, double>>& overlays);

    /*!
     * \brief Hades: the slot of what is drawn while no picture is presented (a BD-J screen
     *        with no playlist): Render(NO_PICTURE) draws it.
     */
    static constexpr int NO_PICTURE = NUM_BUFFERS;
    /*!
     * \brief Hades: what NO_PICTURE draws - the overlays of a disc's menu composition (a group),
     *        or nothing.
     * \return true when it changed
     */
    bool SetNoPicture(const std::shared_ptr<CDVDOverlay>& group);

    /*!
     * \brief Set the shift the disc asks the subtitle plane to carry, in video pixels.
     *
     * A Blu-ray 3D title places its subtitles in depth by shifting the plane one way for
     * the left eye and the other for the right. Set for each frame as it is presented,
     * since the amount is the title's to vary; nothing where the subtitle being shown
     * follows no such sequence, which is what leaves the setting in charge.
     */
    void SetSubtitlePlaneOffset(std::optional<int> offset) { m_subtitlePlaneOffset = offset; }

    /*!
     * \brief Hades: the depth the subtitles get where the disc gives them none, measured from the
     *        picture (KODI::STEREODEPTH::CStereoDepthMeter): a crossed disparity, as a share of the
     *        width of the picture (more is nearer). Nothing leaves the setting in charge; the disc's
     *        offsets, where there are any, come first.
     */
    void SetMeasuredSubtitleDepth(std::optional<float> depth) { m_measuredDepth = depth; }

    /*!
     * \brief Hades: the depth of the whole 3D picture (StereoPictureDepth.h): all that is placed over
     *        the video in depth is moved with it, on top of its own depth
     */
    void SetPictureDepth(float depth) { m_pictureDepth = depth; }

    //! Hades: what subtitles are on the screen, for their depth to be chosen once for each one
    struct SubtitleEvent
    {
      bool visible{false};
      //! a new value for each subtitle that appears or changes (a line of text, a set of bitmaps)
      uint64_t event{0};
      //! where the last ones were drawn (their visible pixels), in pixels of the screen
      std::optional<CRect> area;
    };
    //! Valid after PrepareOverlays() of the frame
    SubtitleEvent GetSubtitleEvent() const;
    virtual void Render(int idx, float depth = 0.0f);

    // render overlays already in HDR (not sRGB)
    // Hades: returns the rectangle that bounds the quads drawn (screen coordinates; none: nothing drawn)
    std::optional<CRect> RenderHDROverlays(int idx);
    //! Hades: the rectangle that bounds the text subtitles of the frame prepared last
    //! (PrepareOverlays(): what libass draws, in screen coordinates; none: no text drawn), which the
    //! GUI pass draws (for the bars of native Dolby Vision, issue #40)
    std::optional<CRect> TextDrawn() const
    {
      std::unique_lock lock(m_section);
      return m_textDrawn;
    }

    /*!
     * \brief Pre-walk hook: render libass output for the present slot.
     *  Called once per frame on the GUI/main thread before the GUI walk-skip
     *  decision. Caches the ASS_Image* and detect_change flag on each
     *  SElement so ConvertLibass can consume them during the walk without
     *  re-entering libass. Calls MarkDirty internally when libass reports
     *  a visible or changed subtitle.
     */
    void PrepareOverlays(int idx);

    /*!
     * \brief Release resources
     */
    void UnInit();

    void Flush();

    /*!
     * \brief Reset to default values
     */
    void Reset();

    void Release(int idx);

    /*!
     * \brief True if any overlay in m_buffers[idx] is visible this frame.
     *
     *  PGS/DVB and DVD SPU: ProcessOverlays only inserts at the visible PTS,
     *  so any entry in m_buffers means visible.
     *
     *  libass (TEXT/SSA): the container is added once with no stop PTS and
     *  stays in m_buffers for the whole video. Visibility means
     *  ass_render_frame returned images for the current PTS, cached on
     *  e.renderedImages by PrepareOverlays.
     *
     *  Must be called after PrepareOverlays has run this frame; before that
     *  e.renderedImages reflects the previous frame's state.
     */
    bool HasVisibleOverlay(int idx) const;
    //! Read on the video thread as well as the render thread. No other state crosses here.
    bool BitmapAreaWanted() const { return m_bitmapAreaWanted.load(std::memory_order_relaxed); }
    /*!
     * \brief Hades: the video is zoomed to its active area (ActiveAreaZoom.h), its bars beyond the
     *        screen: a bitmap subtitle that is a line of text is kept on the screen, moved no more
     *        than it takes, where the position setting does not place it already
     *        (RepositionBitmapSubtitles())
     */
    void SetBitmapsKeptInView(bool keep) { m_bitmapsInView = keep; }
    /*!
     * \brief Hades: the part of the picture that the file says is shown and the renderer draws
     *        (ContainerCrop.h, CBaseRenderer::ContainerCropShown()): an overlay placed in the whole
     *        coded picture is moved with it
     */
    void SetContainerCrop(const KODI::CONTAINER_CROP::Crop& crop) { m_crop = crop; }
    //! Hades: subtitles in the black bars (SubtitleBars.h): the setting, the bar under the picture,
    //! and whether a menu of the disc is shown (nothing moves then); inPicture: they go inside the
    //! picture, just above the bar (subtitles.hadesinpicture), not into it
    //! (Hades: top, the bar above the picture, for the groups that the disc put at the top)
    void SetSubtitleBars(bool on,
                         const KODI::SUBTITLES::BARS::Bar& bar,
                         bool menu,
                         bool inPicture,
                         const KODI::SUBTITLES::BARS::Bar& top = {})
    {
      if (!(bar == m_bars))
        m_barsTallest = 0.0f;
      m_barsOn = on;
      m_bars = bar;
      m_barsMenu = menu;
      m_barsInPicture = inPicture;
      m_barsTop = top;
    }
    void SetVideoRect(CRect &source, CRect &dest, CRect &view);
    void SetStereoMode(const std::string &stereomode);

    /*!
     * \brief Set the subtitle vertical position,
     * it depends on current screen resolution
     * \param value The subtitle position in pixels
     * \param save If true, the value will be saved to resolution info
     */
    void SetSubtitleVerticalPosition(const int value, bool save);

  protected:
    /*!
     * \brief Reset the subtitle position to default value
     */
    void ResetSubtitlePosition();

    //! \brief Hades: whether a move of subtitles is kept (subtitles.hadeskeepposition), in this alignment
    bool KeepsPosition() const;

    //! \brief Hades: the lowest position that the actions moving subtitles give them (CPlayerController)
    int KeptPositionBottom(int overscanBottom, int guiHeight) const;

    /*!
     * \brief Called when the screen resolution is changed
     */
    void OnViewChange();

    struct SElement
    {
      SElement() : overlay_dvd(NULL) { pts = 0.0; }
      double pts;
      std::shared_ptr<CDVDOverlay> overlay_dvd;
      // libass output cached by PrepareOverlays; read by ConvertLibass during
      // render. libass owns the pointer; valid only until the next
      // ass_render_frame call.
      ASS_Image* renderedImages{nullptr};
      float renderedFrameWidth{0.0f};
      float renderedFrameHeight{0.0f};
      //! Hades: what of that output goes above the controls of the player (SubtitleLift.h)
      KODI::SUBTITLES::LIFT::Move lift;
    };

    /*! \brief One overlay resolved to the screen geometry it will be drawn with */
    struct SRenderItem
    {
      std::shared_ptr<COverlay> overlay;
      SRenderState state;
      float lifted{0.0f}; //!< Hades: how far up from its own place (LiftSubtitles())
      bool covered{false}; //!< Hades: a subtitle under the player information: not drawn
    };

    /*! \brief Resolve an overlay's placement into screen pixels */
    void GetRenderState(COverlay* o, SRenderState& state) const;

    /*! \brief Resolve the overlays Render (or, with hdrOverlays, RenderHDROverlays) draws */
    std::vector<SRenderItem> ResolveRenderItems(int idx, bool hdrOverlays);

    /*! \brief The rectangle covered by an overlay's visible pixels, in screen pixels */
    static CRect GetContentRect(const COverlay& o, const SRenderState& state);

    //! \brief Hades: the bitmap subtitles that the controls of the player would cover, up above them (SubtitleLift.h)
    void LiftSubtitles(std::vector<SRenderItem>& items) const;

    /*! \brief Record the height of a bitmap subtitle's content, in screen pixels */
    void NoteBitmapContentHeight(const COverlay& o, float height) const;

    /*! \brief Whether the bitmap subtitles of the current stream are text, not a graphic */
    bool IsLineOfText() const;

    /*! \brief Move bitmap subtitles onto the line set by the position and margin settings */
    void RepositionBitmapSubtitles(std::vector<SRenderItem>& items, bool bars) const;

    /*!
     * \brief The horizontal shift the current eye's subtitles carry, in screen pixels.
     *
     * A title that places its subtitles in depth itself answers for the frame being
     * presented, in the video's own pixels, so that is scaled the same way the overlay is;
     * the subtitles.stereoscopicdepth setting answers for everything else. Either way it
     * is signed by the eye being drawn.
     *
     * \param o the overlay being placed. (Hades) The disc's answer is for its subtitle plane;
     *          a menu the disc draws is placed by the setting (see the definition).
     */
    float SubtitleDepth(const COverlay& o) const;
    std::shared_ptr<COverlay> Convert(SElement& e);
    // Build a COverlay (cached or freshly created) from the libass output
    // already produced by PrepareOverlays. Does not call ass_render_frame.
    std::shared_ptr<COverlay> ConvertLibass(SElement& e);

    void CreateSubtitlesStyle();

    void Release(std::vector<SElement>& list);
    void ReleaseCache();
    void ReleaseUnused();

    /*!
     * \brief Load and store settings locally
     */
    void LoadSettings();
    void LoadBitmapOptions(const KODI::SUBTITLES::CSubtitlesSettings& settings,
                           KODI::SUBTITLES::Align align);

    //! \brief The display values the overlays need
    struct SubtitleResolution
    {
      float pixelRatio{1.0f};
      int overscanTop{0};
    };

    //! \brief Reload the settings and rebuild the style when they have changed.
    void UpdateSubtitleStyle();

    /*!
     * \brief Track changes to the subtitle position for the current frame.
     * \param[out] resolution the display values read while doing so
     */
    void UpdateSubtitlePosition(SubtitleResolution& resolution);

    //! \brief The libass render options for \p overlay drawn with \p style on the current frame.
    KODI::SUBTITLES::STYLE::renderOpts GetRenderOptions(const CDVDOverlayLibass& overlay,
                                                        const KODI::SUBTITLES::STYLE::style& style,
                                                        const SubtitleResolution& resolution) const;

    enum PositonResInfoState
    {
      POSRESINFO_UNSET = -1,
      POSRESINFO_SAVE_CHANGES = -2,
    };

    mutable CCriticalSection m_section;
    // one per render buffer, and (Hades) NO_PICTURE after them
    std::vector<SElement> m_buffers[NUM_BUFFERS + 1];
    //! Hades: the composition NO_PICTURE holds the overlays of
    std::shared_ptr<CDVDOverlay> m_noPictureGroup;
    std::map<unsigned int, std::shared_ptr<COverlay>> m_textureCache;
    static unsigned int m_textureid;
    CRect m_rv; // Frame size
    CRect m_rs; // Source size
    CRect m_rd; // Video size, may be influenced by video settings (e.g. zoom)
    std::string m_stereomode;

    //! What the disc asks the subtitle plane to be shifted by, in the video's own pixels,
    //! or nothing where the title places its subtitles in depth no differently frame to frame.
    std::optional<int> m_subtitlePlaneOffset;
    //! Hades: the depth measured from the picture (SetMeasuredSubtitleDepth())
    std::optional<float> m_measuredDepth;
    float m_pictureDepth{0.0f}; //!< Hades: SetPictureDepth()
    //! Hades: the subtitles on screen (GetSubtitleEvent()): set by PrepareOverlays(), and their
    //! place by the drawing of the left eye (or of the one picture)
    bool m_subtitleVisible{false};
    // Hades: TextDrawn()
    std::optional<CRect> m_textDrawn;
    uint64_t m_subtitleEventCount{0};
    std::optional<CRect> m_subtitleArea;
    // Current subtitle position
    int m_subtitlePosition{0};
    // The calibration line for MANUAL alignment and the frame height otherwise,
    // or a PositonResInfoState value for deferred processing
    int m_subtitlePosResInfo{POSRESINFO_UNSET};
    int m_subtitleVerticalMargin{0};
    // Vertical margin setting the current baseline was computed from, in %
    float m_subtitleVerticalMarginPerc{0.0f};
    bool m_saveSubtitlePosition{false}; // To save subtitle position permanently
    //! Hades: where the user moved subtitles, kept for the next videos and every display mode where
    //! subtitles.hadeskeepposition is on (SubtitleKeptPosition.h)
    KODI::SUBTITLES::KEPT_POSITION::CKeeper m_keptPosition;
    //! Hades: the way up above the controls of the player, followed by PrepareOverlays()
    KODI::SUBTITLES::LIFT::CLift m_lift;
    //! Hades: the pages of the player information are over the picture
    bool m_covered{false};
    //! Hades: the subtitle position of this renderer is the player's (ResetSubtitlePosition() gives
    //! it to the player, which gives it back). Not for a renderer of its own text, such as the
    //! player's debug information (CDebugRenderer): its position is not the subtitles'.
    bool m_positionIsPlayers{true};
    std::atomic<bool> m_bitmapAreaWanted{false};
    KODI::SUBTITLES::HorizontalAlign m_subtitleHorizontalAlign{
        KODI::SUBTITLES::HorizontalAlign::CENTER};
    KODI::SUBTITLES::Align m_subtitleAlign{KODI::SUBTITLES::Align::BOTTOM_OUTSIDE};
    int m_bitmapZoomPerc{100};
    // Share of the picture height, so a change of view size does not reclassify
    mutable float m_bitmapTallestContent{0.0f};
    mutable unsigned int m_bitmapSubtitleStream{0};
    // Whether the subtitle position and margin also apply to bitmap subtitles
    bool m_bitmapPosition{false};
    // Hades: bitmap subtitles are kept on the screen (SetBitmapsKeptInView())
    bool m_bitmapsInView{false};
    int m_bitmapWhen{0}; // Condition on the original visible group (BARS::BitmapRuleOf)
    int m_bitmapEdge{0}; // 0 normal, 1 just inside the picture, 2 just outside
    // Hades: SetContainerCrop()
    KODI::CONTAINER_CROP::Crop m_crop;
    // Hades: subtitles in the black bars (SetSubtitleBars()); the tallest group of lines of picture
    // subtitles placed in the bar (the room of two lines: one line sits where the lower of two would);
    // what kodi.log said last (a line where it changes)
    bool m_barsOn{false};
    bool m_barsMenu{false};
    bool m_barsInPicture{false};
    //! Hades (2.0): how far from the bars subtitles inside the picture sit, in % in the units of the
    //! vertical margin (subtitles.hadesbarsmargin, LoadSettings())
    float m_barsMarginPerc{4.95f};
    //! ... in rows of the screen, for picture subtitles (SubtitleBars.h, PictureMarginOf())
    float BarsPictureMargin() const
    {
      return KODI::SUBTITLES::BARS::PictureMarginOf(m_barsMarginPerc, m_rv.Height());
    }
    KODI::SUBTITLES::BARS::Bar m_bars;
    KODI::SUBTITLES::BARS::Bar m_barsTop; // (Hades: see SetSubtitleBars())
    mutable int m_barsTopSaid{-1}; // (Hades: the rows of the bar above that kodi.log said last)
    mutable float m_barsTallest{0.0f};
    mutable struct
    {
      const char* kind = nullptr;
      int rows = -1;
      int height = -1;
      long room = -1;
      bool inBar = false;
    } m_barsSaid;
    //! Hades: subtitles in the black bars apply to what is shown now (the setting on, a position at
    //! the bottom that is not the user's Manual one, no 3D, no menu of a disc)
    bool BarsApply() const;
    //! Hades: ... the room under the picture for a block of need pixels, said in kodi.log where it
    //! changes (kind: what is placed)
    KODI::SUBTITLES::BARS::Place BarsPlace(float need, const char* kind, float margin = 0.0f) const;
    //! Hades: ... and under the bar above the picture, for a group that the disc put at the top
    KODI::SUBTITLES::BARS::Place BarsPlaceTop(float need, float margin) const;
    //! Hades: ... where the bottom of the box of text subtitles that Kodi styles goes (the line
    //! position of libass), or nothing where they stay where Kodi puts them
    std::optional<double> BarsTextPosition(const CDVDOverlayLibass& overlay,
                                           const KODI::SUBTITLES::STYLE::style& style) const;
    // Hades: the light and the saturation of bitmap subtitles, in %, that the cached textures were
    // made with
    int m_bitmapBrightnessPerc{100};
    int m_bitmapSaturationPerc{100};

    std::shared_ptr<struct KODI::SUBTITLES::STYLE::style> m_overlayStyle;
    std::atomic<bool> m_isSettingsChanged{false};
    // Set by OnViewChange; the subtitle baseline must then be recomputed
    std::atomic<bool> m_isViewChanged{false};
    // Hades: the subtitles on screen in the frame before, for PrepareOverlays() to tell their
    // arrival and disappearance (image/SPU have no per-frame change signal of their own, unlike
    // libass detect_change; and text subtitles that are turned off say nothing): OverlayVisibleSet.h
    CVisibleSet m_visible;
    //! Hades: the picture of a disc's window that is on screen, and what draws them (Create())
    const CDVDOverlay* m_pipVisible{nullptr};
    std::shared_ptr<void> m_pipPainter;
  };
}
