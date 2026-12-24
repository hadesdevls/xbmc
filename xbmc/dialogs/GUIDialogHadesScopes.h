/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"
#include "utils/ColorUtils.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>

class CTexture;

namespace HADES_SCOPES
{
enum class WaveMode;
struct Image;
struct Shown;
} // namespace HADES_SCOPES

/*!
 * \brief The video analyser of Hades: what the video that plays measures, over it
 *
 * An expert setting, off by default (videoplayer.hadesscopes, Player > Videos); with it off nothing of
 * this is seen and nothing of it runs. On, PlayerControl(HadesScopes) (Shift+V on a keyboard, a button
 * of the video OSD of Estuary) opens it with the waveform of the luminance, then shows RGB, then the RGB
 * parade, then closes it; ActivateWindow(hadesscopes) opens it too. It is modeless: the keys of the
 * player keep working under it. Back dismisses the analyzer first. A skin or remote can also
 * select a view directly without replaying the cycle. The player information (the key O) has a button that opens it
 * for one time with the setting off too (since 3.0).
 *
 * What it shows is measured on the render thread and drawn into pictures on a thread of its own
 * (cores/VideoPlayer/VideoRenderers/HadesScopesService.h), and only while it is open. The pictures are
 * drawn as the interface is drawn, into the places that its window gives them (controls 10 to 13 of
 * DialogHadesScopes.xml), and the clip marks over the picture of the video: with native Dolby Vision
 * they go into the picture as the menus do, and nothing changes the signal or its metadata.
 *
 * Its window is the skin's DialogHadesScopes.xml if it has one, else that of system/hades, in the
 * coordinates of 1080p; its words are the properties hades.scopes.* of the dialog.
 */
class CGUIDialogHadesScopes : public CGUIDialog
{
public:
  CGUIDialogHadesScopes();
  ~CGUIDialogHadesScopes() override;

  //! The dialog of system/hades, used where the skin has none
  static constexpr const char* FALLBACK_XML = "special://xbmc/system/hades/scopes/DialogHadesScopes.xml";
  //! The setting that allows it (expert, off by default)
  static constexpr const char* SETTING = "videoplayer.hadesscopes";

  //! It may be open: the setting is on, or Ask() opened it, and a video plays in the window of the full screen video
  static bool Allowed();
  //! Closed, the luminance, RGB, the RGB parade, closed (PlayerControl(HadesScopes)); nothing where it
  //! is not allowed
  static void Cycle();

  enum class View
  {
    KEEP,
    LUMA,
    RGB,
    PARADE
  };
  //! Its button of the player information: open, whatever the setting says, until it is closed
  static void Ask();
  //! Open at the requested view. KEEP leaves an open dialog as it is.
  static void Select(View view);
  //! A back action may belong to a disc or to another dialog.
  static bool Dismiss(bool fromBack = false);

  bool CanBeActivated() const override;
  void FrameMove() override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  void Render() override;

protected:
  bool LoadXML(const std::string& strPath, const std::string& strLowerPath) override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;

private:
  static CGUIDialogHadesScopes* Current();
  static HADES_SCOPES::WaveMode Waveform(View view);
  void SetWaveform(HADES_SCOPES::WaveMode mode, bool opening);
  void SetWaveformTitle(HADES_SCOPES::WaveMode mode);
  void SetMeasurement(const char* value);
  static inline bool m_asked = false; //!< Ask() opened it
  View m_initialView{View::LUMA};
  std::string m_measurement;
  bool m_hasWaveform{false};

  struct Graph
  {
    int control = 0; //!< the control whose place it is drawn in
    std::unique_ptr<CTexture> texture;
  };

  void Show(const HADES_SCOPES::Shown& shown);
  void Words(const HADES_SCOPES::Shown& shown);
  static void Upload(Graph& graph, const HADES_SCOPES::Image& image);
  static void Draw(const Graph& graph, const CRect& where, KODI::UTILS::COLOR::Color color);
  CRect PlaceOf(const Graph& graph);

  std::array<Graph, 4> m_graphs;
  Graph m_marks;
  CRect m_video; //!< where the clip marks go: the picture of the video on the screen
  uint64_t m_generation = 0;
  bool m_changed = false;
};
