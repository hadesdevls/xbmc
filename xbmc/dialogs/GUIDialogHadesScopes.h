/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/HadesScopesService.h"
#include "guilib/GUIDialog.h"
#include "utils/ColorUtils.h"
#include "utils/Geometry.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class CGUILabelControl;
class CTexture;

/*!
 * \brief The video analyser of Hades: the light of the video that plays, over it
 *
 * Its first view is the light of the scene: that of the film above, that of the screen below, and between them where each
 * light goes. The others are the light across the picture, the colours, the light of the whole film, and all of them at
 * once. Left and right change the view, up and down its size (a plate in a corner, the usual one, a large one), OK paints
 * over the picture where it is at a limit, and Back closes. As a plate in a corner it takes only up, down (the next corner)
 * and Back: the rest stays with the player. The view, the size and the corner are remembered.
 *
 * Another window over the video has its place: beside the settings of the picture it goes on as a plate in a corner that is
 * free, so that what they change is seen, and under the player information it is not drawn. It is back as it was with them.
 *
 * An expert setting allows it, on by default (videoplayer.hadesscopes, Player > Videos); until it is opened nothing of it runs.
 * PlayerControl(HadesScopes) (Shift+V on a keyboard, a button of the video OSD) opens it and closes it, and the player
 * information (the key O) has a button for it. Where the setting is off, each asks whether to turn it on, and opens it.
 *
 * What it shows is measured on the render thread and drawn on a thread of its own
 * (cores/VideoPlayer/VideoRenderers/HadesScopesService.h), only while it is open, and only the graphs that are seen, at
 * the size that they have on the screen. The window says where each goes (the controls PLACE_* of DialogHadesScopes.xml)
 * and this gives it its colour. With native Dolby Vision all of it goes into the picture as the menus do, and nothing
 * changes the signal or its metadata.
 *
 * Its window is the skin's DialogHadesScopes.xml if it has one, else that of system/hades, in the coordinates of 1080p;
 * its words are the properties hades.scopes.* of the dialog.
 */
class CGUIDialogHadesScopes : public CGUIDialog
{
public:
  CGUIDialogHadesScopes();
  ~CGUIDialogHadesScopes() override;

  //! The dialog of system/hades, used where the skin has none
  static constexpr const char* FALLBACK_XML = "special://xbmc/system/hades/scopes/DialogHadesScopes.xml";
  //! The setting that allows it (expert, on by default)
  static constexpr const char* SETTING = "videoplayer.hadesscopes";

  //! It may be open: the setting is on, or Ask() opened it, and OverVideo()
  static bool Allowed();
  //! A video plays in the window of the full screen video
  static bool OverVideo();
  //! Opens it as it was last, or closes it (PlayerControl(HadesScopes)); where the setting is off it asks
  //! (CHadesPanelActions::Analyser())
  static void Toggle();

  enum class View
  {
    KEEP, //!< the one that was last
    LIGHT,
    WAVE, //!< red, green and blue together
    WAVE_LUMA, //!< the light alone
    WAVE_APART, //!< the light, red, green and blue side by side
    COLOURS,
    FILM,
    ALL
  };
  enum class Size
  {
    SMALL,
    NORMAL,
    LARGE
  };
  //! The user asked for it: open, whatever the setting says, until it is closed
  static void Ask();
  //! Open at the requested view. KEEP leaves an open dialog as it is.
  static void Select(View view);
  //! A back action may belong to a disc or to another dialog.
  static bool Dismiss(bool fromBack = false);
  //! The keys that it takes from the full screen video while it is open (CGUIWindowFullScreen::OnAction(): a window that
  //! is not modal is given none)
  static bool OnPlayerAction(const CAction& action);

  bool CanBeActivated() const override;
  void FrameMove() override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  void Render() override;

protected:
  bool LoadXML(const std::string& strPath, const std::string& strLowerPath) override;
  void OnWindowLoaded() override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;

private:
  static CGUIDialogHadesScopes* Current();

  //! A place of the window that a graph is drawn in, and the words beside it, which move with what they say
  struct Place
  {
    HADES_SCOPES::Graph graph{};
    int control = 0;
    std::vector<CGUILabelControl*> ticks;
    CGUILabelControl* accent = nullptr;
    bool over = false; //!< ... which is over the light, that is drawn after the words of the window
  };
  //! Something drawn, on the GPU: how much of each pixel is covered, or its colours
  struct Picture
  {
    std::unique_ptr<CTexture> texture;
    void Take(const HADES_SCOPES::Mask& mask);
    void Take(const HADES_SCOPES::Image& image);
    void Draw(const CRect& where, KODI::UTILS::COLOR::Color color) const;
    //! Its left half, or its right one
    void DrawHalf(const CRect& where, KODI::UTILS::COLOR::Color color, bool second) const;
  };

  void Remember() const;
  void Recall();
  void Changed();
  void SetView(View view);
  void Step(int by);
  void Resize(int by);
  void NextCorner();
  bool Key(const CAction& action);
  void SetMeasurement(const char* value);
  void Set(const char* name, const std::string& value);

  void Arrange();
  bool MakesRoom() const;
  void MakeWay();
  std::array<float, 4> Around() const;
  CRect PlateAt(const std::array<float, 4>& by) const;
  static CRect CornerAt(int corner, const std::array<float, 4>& by);
  static CRect SeenOf(const CGUIControlGroup& group, const CRect& screen);
  void ArrangeTabs();
  void ArrangeLegend(float end);
  std::array<bool, 3> NamedIn(int chart);
  void ArrangeNames();
  void ArrangePill();
  void ArrangeWords();
  const Place* Shows(HADES_SCOPES::Graph graph);
  CRect RegionOf(int control);
  bool Paints() const { return m_paint && m_aside != Aside::HIDDEN && !m_video.IsEmpty(); }
  void AskFor();
  void Move(int control, float x, float y);

  void Take(const HADES_SCOPES::Shown& shown);
  void Words();
  void Numbers();
  std::string Sentence() const;

  bool BothLights() const { return m_film.texture && m_display.texture; }
  void DrawLight(const CRect& where, uint32_t alpha);
  void DrawTicks(const CRect& where, bool across, uint32_t alpha);
  void DrawBar(const CRect& where, uint32_t colour, bool roundFirst = true, bool roundLast = true);
  void DrawColours(int control, uint32_t alpha);
  void DrawFilm(const CRect& where, uint32_t alpha);

  static inline bool m_asked = false; //!< Ask() opened it
  View m_view = View::LIGHT;
  Size m_size = Size::NORMAL;
  int m_corner = 2;
  bool m_paint = false; //!< where the picture is at a limit is painted over it
  //! While another window is over the video (MakeWay()): as the user has it, small in a corner that is free, or not drawn
  enum class Aside
  {
    NO,
    SMALL,
    HIDDEN
  };
  Aside m_aside = Aside::NO;
  int m_asideCorner = 2;
  Size Shape() const { return m_aside == Aside::SMALL ? Size::SMALL : m_size; }
  int Corner() const { return m_aside == Aside::SMALL ? m_asideCorner : m_corner; }
  std::string m_measurement;

  std::vector<Place> m_places;
  Picture m_film, m_display, m_moved, m_stay, m_wave, m_cells, m_frame, m_filmPeak, m_displayPeak, m_average, m_marks,
      m_arrow, m_dot, m_hatch;
  std::pair<int, int> m_frameSize{};
  uint64_t m_wholeSerial = 0; //!< of m_filmPeak, m_displayPeak and m_average (HADES_SCOPES::WholeFilm); 0: none
  HADES_SCOPES::Shown m_shown;
  CRect m_video; //!< the picture of the video on the screen, without its black bars
  uint64_t m_generation = 0;
  bool m_changed = false;
  bool m_arranged = false;
  int64_t m_second = -1; //!< of the film, that its graph was last drawn at
  std::array<float, 4> m_placed{}; //!< what Arrange() placed the plate by
  unsigned int m_hintUntil = 0;
  unsigned int m_wordsAt = 0;
  bool m_wordsDue = false;
};
