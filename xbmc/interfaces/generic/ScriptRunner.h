/*
 *  Copyright (C) 2017-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "addons/IAddon.h"
#include "threads/Event.h"

#include <chrono>
#include <string>

class CScriptRunner
{
protected:
  CScriptRunner();
  virtual ~CScriptRunner() = default;

  virtual bool IsSuccessful() const = 0;
  virtual bool IsCancelled() const = 0;

  //! \brief The script of RunScript() has started with this id, or could not (a negative one).
  virtual void OnScriptStarted(int scriptId) {}

  //! \brief How long a cancelled script may still take to end before it is stopped.
  virtual std::chrono::seconds GetExitTime() const { return std::chrono::seconds(30); }

  ADDON::AddonPtr GetAddon() const;

  bool RunScript(const ADDON::AddonPtr& addon, const CURL& url, int handle, bool resume);

  void SetDone();

  static int ExecuteScript(const ADDON::AddonPtr& addon, const CURL& url, bool resume);
  static int ExecuteScript(const ADDON::AddonPtr& addon, CURL url, int handle, bool resume);

private:
  bool RunScriptInternal(
      const ADDON::AddonPtr& addon, const CURL& url, int handle, bool resume, bool wait = true);
  bool WaitOnScriptResult(int scriptId, const std::string& path, const std::string& name);

  ADDON::AddonPtr m_addon;

  CEvent m_scriptDone;
};
