/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;
class CScriptText;

/*!
 \brief A video plug-in folder listed in the background, for whoever shows it.

 The owner stops it at any time without waiting. The one that lists it sets the state once, and
 the items before the state.
 */
struct CPluginRequest
{
  using Clock = std::chrono::steady_clock;

  enum class State
  {
    LOADING,
    READY,
    EMPTY,
    FAILED
  };

  std::atomic_bool wanted{true};
  Clock::time_point deadline{Clock::time_point::max()};
  std::shared_ptr<CScriptText> text; //!< without it, a request of the add-on for text is declined

  /*!
   \brief Choose what is taken of what the folder listed. Without it, as in any list of Home.
   Called once, on the thread that listed it, which goes on with the items that this leaves.
   */
  std::function<void(CPluginRequest& request, CFileItemList& items)> choose;
  std::string more; //!< the name of a last card that opens the folder, that \ref choose can ask for

  std::atomic<State> state{State::LOADING};
  std::vector<std::shared_ptr<const CFileItem>> items;

  bool Wanted() const { return wanted && Clock::now() < deadline; }
};
