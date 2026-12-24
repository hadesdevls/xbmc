/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIWindow.h"
#include "guilib/WindowIDs.h"
#include "interfaces/IAnnouncer.h"
#include "jobs/IJobCallback.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

class CVariant;
class CHomeSourceWatch;

class CGUIWindowHome :
      public CGUIWindow,
      public ANNOUNCEMENT::IAnnouncer,
      public IJobCallback
{
public:
  CGUIWindowHome(void);
  ~CGUIWindowHome(void) override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void FrameMove() override;
  void HadesHome(std::string_view operation);
  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override;

  bool OnMessage(CGUIMessage& message) override;
  bool OnAction(const CAction &action) override;

  void OnJobComplete(unsigned int jobID, bool success, CJob *job) override;
private:
  // One trip into Videos or the player. Keep only digests, never a listing or a URL.
  struct SourceReturn
  {
    int profile;
    int window;
    bool row;
    std::string source;
    std::string item;
    bool returning{false};
  };

  void OnWindowUnload() override { ClearSources(); }
  void SourceMessage(const CGUIMessage& message);
  void InitSources();
  void ClearSources(int nextWindowID = WINDOW_INVALID);
  void ShowSource(size_t position, bool focus, const SourceReturn* back = nullptr);
  void RestoreSourceItem();
  bool DeferDefaultFocus(int previousControl) override;
  bool CurrentSource() const;
  void DetachSource();

  std::shared_ptr<CHomeSourceWatch> m_sourceWatch;
  int m_sourceProfile{-1};
  size_t m_sourcePosition{0};
  unsigned int m_sourceFocus{0};
  std::string m_sourceKey;
  std::optional<SourceReturn> m_sourceReturn;
  std::string m_restoreItem;
  unsigned int m_enableFrames{0};
  bool m_editingSources{false};

  int m_updateRA; // flag for which recently added items needs to be queried
  void AddRecentlyAddedJobs(int flag);

  bool m_recentlyAddedRunning = false;
  int m_cumulativeUpdateFlag = 0;
};
