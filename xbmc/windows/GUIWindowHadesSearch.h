/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "HomeSources.h"
#include "guilib/GUIWindow.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

/*!
 \brief One search in every add-on that the user chose for it, with a row of results for each.

 The skin file HadesSearch.xml has a button 28200 for the words and, for each row N from 1 to
 MAX_ROWS, a list 28200 + N and a button 28220 + N. This window fills the lists, and does what the
 properties Hades.Search.N.State and .Action say when a button is pressed. The rows start in order,
 a few at a time, and only as the user gets near them.

 Before there are words, Hades.Search.Start is 1 and the page has the last searches instead: a button
 28260 + N for each one from 1 to KODI::HOME::MAX_SEARCHES, with the property Hades.Search.Last.N, and the
 button 28260, that forgets them all. The add-ons where it would search are Hades.Search.N.In.Label and
 .In.Icon.
 */
class CGUIWindowHadesSearch : public CGUIWindow
{
public:
  static constexpr size_t MAX_ROWS = 12;

  CGUIWindowHadesSearch();

  //! \brief Open the page. False where the skin does not have it.
  bool Show(int profile, const std::vector<KODI::HOME::Source>& sources, const std::string& words);
  //! \brief Open the page before there are words. False also where there are no last searches to offer.
  bool ShowSearches(int profile, const std::vector<KODI::HOME::Source>& sources);

  bool OnMessage(CGUIMessage& message) override;
  bool OnAction(const CAction& action) override;
  void FrameMove() override;

protected:
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void OnWindowUnload() override { Clear(); }

private:
  struct Result
  {
    KODI::HOME::Source source;
    std::unique_ptr<KODI::HOME::Watch> watch;
    KODI::HOME::Row row;
    bool started{false};
    int failures{0};
    bool gone{false};
    std::string state;
  };

  bool Open(int profile, const std::vector<KODI::HOME::Source>& sources, const std::string& words);
  void Fill();
  void FillSearches();
  void Clear();
  void Refresh();
  void Renew(size_t index);
  void Update();
  void Start(size_t index);
  void Press(size_t index);
  void FocusResults();
  void KeepFocus();
  size_t FocusedRow() const;
  CGUIBaseContainer* List(size_t index);

  std::vector<KODI::HOME::Source> m_sources;
  std::vector<Result> m_results;
  int m_profile{-1};
  std::string m_words; //!< none while the page has the last searches
  std::vector<std::string> m_searches;
  bool m_moved{false}; //!< the user has moved the focus
};
