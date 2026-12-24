/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIWindow.h"
#include "interfaces/IAnnouncer.h"
#include "jobs/IJobCallback.h"

#include <memory>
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
  void InitSources();
  void ClearSources();
  void ShowSource(size_t position, bool focus);
  bool CurrentSource() const;
  void DetachSource();

  std::shared_ptr<CHomeSourceWatch> m_sourceWatch;
  int m_sourceProfile{-1};
  size_t m_sourcePosition{0};
  unsigned int m_sourceFocus{0};
  std::string m_sourceKey;
  bool m_editingSources{false};

  int m_updateRA; // flag for which recently added items needs to be queried
  void AddRecentlyAddedJobs(int flag);

  bool m_recentlyAddedRunning = false;
  int m_cumulativeUpdateFlag = 0;
};
