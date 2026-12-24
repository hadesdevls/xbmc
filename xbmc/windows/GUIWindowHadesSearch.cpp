/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "GUIWindowHadesSearch.h"

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "utils/Variant.h"

#include <algorithm>
#include <utility>

using namespace KODI::HOME;

namespace
{
constexpr const char* SKIN_FILE = "HadesSearch.xml";
constexpr int ID_WORDS = 28200;
constexpr int ID_LIST = 28201;
constexpr int ID_BUTTON = 28221;
constexpr int ID_FORGET = 28260;
constexpr int ID_SEARCH = 28261;

constexpr size_t MAX_LOADING = 2;
constexpr size_t ROWS_AHEAD = 2;

std::string Name(size_t index, const char* property)
{
  return "Hades.Search." + std::to_string(index + 1) + "." + property;
}

// A row can only be filled behind the user's back where it is known that the add-on answers with
// the results, and does not open windows or its keyboard instead.
bool HasRow(const Source& source)
{
  return !source.answer.empty() && source.answer != Note::OPENS;
}
} // namespace

CGUIWindowHadesSearch::CGUIWindowHadesSearch() : CGUIWindow(WINDOW_HADES_SEARCH, SKIN_FILE)
{
  m_loadType = KEEP_IN_MEMORY;
}

bool CGUIWindowHadesSearch::Show(int profile,
                                 const std::vector<Source>& sources,
                                 const std::string& words)
{
  return !words.empty() && Open(profile, sources, words);
}

bool CGUIWindowHadesSearch::ShowSearches(int profile, const std::vector<Source>& sources)
{
  return !RecentSearches(profile).empty() && Open(profile, sources, {});
}

bool CGUIWindowHadesSearch::Open(int profile,
                                 const std::vector<Source>& sources,
                                 const std::string& words)
{
  auto* gui = CServiceBroker::GetGUI();
  const auto skin = gui->GetSkinInfo();
  if (!skin || !skin->HasSkinFile(SKIN_FILE))
    return false;

  Clear();
  m_profile = profile;
  m_sources = sources;
  m_words = words;
  m_moved = false;
  if (IsActive())
  {
    Fill();
    SET_CONTROL_FOCUS(ID_WORDS, 0);
  }
  else
    gui->GetWindowManager().ActivateWindow(WINDOW_HADES_SEARCH);
  return true;
}

CGUIBaseContainer* CGUIWindowHadesSearch::List(size_t index)
{
  return dynamic_cast<CGUIBaseContainer*>(GetControl(ID_LIST + static_cast<int>(index)));
}

void CGUIWindowHadesSearch::FillSearches()
{
  m_searches = RecentSearches(m_profile);
  SetProperty("Hades.Search.Start", "1");
  for (size_t i = 0; i < MAX_SEARCHES; ++i)
    SetProperty("Hades.Search.Last." + std::to_string(i + 1),
                i < m_searches.size() ? m_searches[i] : "");
  for (size_t i = 0; i < MAX_ROWS; ++i)
  {
    const bool there = i < m_sources.size();
    SetProperty(Name(i, "In.Label"), there ? m_sources[i].label : "");
    SetProperty(Name(i, "In.Icon"), there ? m_sources[i].icon : "");
  }
}

void CGUIWindowHadesSearch::Fill()
{
  if (m_words.empty())
  {
    FillSearches();
    return;
  }
  SetProperty("Hades.Search.Text", m_words);
  SetProperty("Hades.Search.Count", std::to_string(std::min(m_sources.size(), MAX_ROWS)));
  for (const auto& source : m_sources)
  {
    const size_t index = m_results.size();
    if (index == MAX_ROWS)
      break;
    auto& result = m_results.emplace_back();
    result.source = source;
    result.watch = std::make_unique<Watch>(source);
    SetProperty(Name(index, "Label"), source.label);
    SetProperty(Name(index, "Icon"), source.icon);
  }
  Update();
}

void CGUIWindowHadesSearch::Clear()
{
  for (size_t i = 0; i < m_results.size(); ++i)
  {
    m_results[i].row.Stop(List(i), GetID());
    for (const char* property : {"Label", "Icon", "State", "Message", "Action"})
      SetProperty(Name(i, property), "");
  }
  if (GetProperty("Hades.Search.Start").asString() == "1")
  {
    SetProperty("Hades.Search.Start", "");
    for (size_t i = 0; i < MAX_SEARCHES; ++i)
      SetProperty("Hades.Search.Last." + std::to_string(i + 1), "");
    for (size_t i = 0; i < MAX_ROWS; ++i)
      for (const char* property : {"In.Label", "In.Icon"})
        SetProperty(Name(i, property), "");
  }
  m_searches.clear();
  m_results.clear();
  m_sources.clear();
  m_words.clear();
  m_profile = -1;
  SetProperty("Hades.Search.Text", "");
  SetProperty("Hades.Search.Count", "");
}

// A search that was opened in its add-on may have taught how to show its results here.
void CGUIWindowHadesSearch::Refresh()
{
  const auto config = ReadConfig(m_profile);
  if (!config)
    return;
  const auto current = SearchSources(*config);
  const auto refresh = [&current](Source& source)
  {
    const auto it = std::ranges::find(current, source.key, &Source::key);
    if (it != current.end())
      source.answer = it->answer;
  };
  std::ranges::for_each(m_sources, refresh);
  std::ranges::for_each(m_results, refresh, &Result::source);
}

// An add-on that was updated is asked again, and so is one that was away and is back.
void CGUIWindowHadesSearch::Renew(size_t index)
{
  auto& result = m_results[index];
  result.row.Stop(List(index), GetID());
  const auto config = ReadConfig(m_profile);
  const auto sources = config ? SearchSources(*config) : std::vector<Source>{};
  const auto it = std::ranges::find(sources, result.source.key, &Source::key);
  result.gone = it == sources.end();
  if (result.gone)
    return;
  result.source = *it;
  result.watch = std::make_unique<Watch>(*it);
  result.started = false;
  result.failures = 0;
}

void CGUIWindowHadesSearch::Start(size_t index)
{
  auto* list = List(index);
  if (!list)
    return;
  auto& result = m_results[index];
  const auto& source = result.source;
  result.started = true;
  if (source.answer == Note::SAME)
    result.row.Start(*list, GetID(), source.url, {}, true, m_words);
  else
    result.row.Start(*list, GetID(), FillAnswer(source.answer, m_words), {}, true);
}

void CGUIWindowHadesSearch::Update()
{
  for (size_t i = 0; i < m_results.size(); ++i)
    if (!m_results[i].gone && m_results[i].watch->Changed())
      Renew(i);

  size_t loading = std::ranges::count_if(m_results, [](const Result& item)
                                         { return item.row.Loading(); });
  const size_t last = FocusedRow() + ROWS_AHEAD;
  for (size_t i = 0; i < m_results.size(); ++i)
  {
    auto& result = m_results[i];
    // An add-on that is asked twice at once can mix up its own answers.
    const bool waits = !result.gone && !result.started && HasRow(result.source);
    if (waits && i <= last && loading < MAX_LOADING &&
        std::ranges::none_of(m_results,
                             [&result](const Result& other)
                             {
                               return other.row.Loading() && PluginId(other.source.url) ==
                                                                 PluginId(result.source.url);
                             }))
    {
      Start(i);
      ++loading;
    }

    auto state = result.row.GetState();
    if (state == Row::State::ASKS)
      state = Row::State::EMPTY; // It is a search already.
    std::string name(StateName(state));
    std::string message = StateText(state);
    int action = 0;
    if (result.gone)
    {
      name = "gone";
      message = Text(10005);
    }
    else if (!HasRow(result.source))
    {
      name = "open";
      message = Text(result.source.answer.empty() ? 66016 : 66017);
      action = 66013;
    }
    else if (state == Row::State::NONE)
      name = "waiting";
    else if (state == Row::State::READY)
      action = 66014;
    else if (state == Row::State::FAILED && result.failures == 0)
      action = 66015;
    else if (state == Row::State::FAILED || state == Row::State::EMPTY)
      action = 66013;
    if (state == Row::State::EMPTY && !result.gone)
      message = Text(284);

    if (name == result.state)
      continue;
    result.state = name;
    SetProperty(Name(i, "State"), name);
    SetProperty(Name(i, "Message"), message);
    SetProperty(Name(i, "Action"), action ? Text(action) : "");
  }
}

void CGUIWindowHadesSearch::Press(size_t index)
{
  if (index >= m_results.size())
    return;
  auto& result = m_results[index];
  if (result.state == "ready")
    OpenSearch(m_profile, result.source, m_words);
  else if (result.state == "failed" && result.failures == 0)
  {
    ++result.failures;
    result.started = false; // Its turn comes again.
    result.row.Stop(List(index), GetID());
    m_moved = true;
  }
  else if (result.state == "failed" || result.state == "empty" || result.state == "open")
  {
    // The way the add-on answers may have changed, so go in as the first time and learn it again.
    auto source = result.source;
    source.answer.clear();
    OpenSearch(m_profile, source, m_words);
  }
}

size_t CGUIWindowHadesSearch::FocusedRow() const
{
  const int id = GetFocusedControlID();
  for (const int first : {ID_LIST, ID_BUTTON})
    if (id >= first && id < first + static_cast<int>(MAX_ROWS))
      return static_cast<size_t>(id - first);
  return 0;
}

void CGUIWindowHadesSearch::FocusResults()
{
  if (m_moved || GetFocusedControlID() != ID_WORDS)
    return;
  for (size_t i = 0; i < m_results.size(); ++i)
  {
    const auto& state = m_results[i].state;
    if (state == "waiting" || state == "loading" || state == "slow")
      return;
    if (state != "ready")
      continue;
    // The skin shows the list on the next frame.
    const auto* list = List(i);
    if (list && list->CanFocus())
    {
      m_moved = true;
      SET_CONTROL_FOCUS(ID_LIST + static_cast<int>(i), 0);
    }
    return;
  }
}

// What the skin shows of a row changes with its state, and what has the focus can go with it: the
// button that asks again, for one. The focus stays in its row, or goes to the words.
void CGUIWindowHadesSearch::KeepFocus()
{
  const CGUIControl* control = GetFocusedControl();
  while (control && control->IsVisible())
    control = control->GetParentControl();
  if (!control)
    return;

  const int id = GetFocusedControlID();
  const int row = static_cast<int>(FocusedRow());
  for (const int next : {id, ID_BUTTON + row, ID_LIST + row, ID_WORDS})
    if (GetFirstFocusableControl(next))
    {
      SET_CONTROL_FOCUS(next, 0);
      return;
    }
}

void CGUIWindowHadesSearch::FrameMove()
{
  if (m_profile >= 0 && ActiveProfile() != m_profile)
    Clear();
  if (!m_results.empty())
  {
    Update();
    KeepFocus();
    FocusResults();
  }
  CGUIWindow::FrameMove();
}

void CGUIWindowHadesSearch::OnInitWindow()
{
  if (m_profile >= 0 && ActiveProfile() != m_profile)
    Clear();
  // Coming back from a result, the rows are as they were left.
  if (!m_results.empty())
  {
    Refresh();
    for (size_t i = 0; i < m_results.size(); ++i)
      if (m_results[i].gone)
        Renew(i);
  }
  else if (!m_sources.empty())
  {
    if (m_words.empty())
      Refresh();
    Fill();
  }
  CGUIWindow::OnInitWindow();
}

void CGUIWindowHadesSearch::OnDeinitWindow(int nextWindowID)
{
  const bool stays = GoesToVideo(nextWindowID);
  CGUIWindow::OnDeinitWindow(nextWindowID);
  if (!stays)
  {
    Clear();
    m_lastControlID = 0;
  }
}

bool CGUIWindowHadesSearch::OnAction(const CAction& action)
{
  m_moved = true;
  return CGUIWindow::OnAction(action);
}

bool CGUIWindowHadesSearch::OnMessage(CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_CLICKED)
  {
    const int id = message.GetSenderId();
    if (id == ID_WORDS)
    {
      // Copies: the page can be cleared, or closed, while the keyboard is open.
      Refresh();
      std::string words = m_words;
      const int profile = m_profile;
      const auto sources = m_sources;
      if (profile >= 0 && AskWords(words) && profile == ActiveProfile() && IsActive())
        Search(profile, sources, words);
      return true;
    }
    if (id >= ID_SEARCH && id < ID_SEARCH + static_cast<int>(m_searches.size()))
    {
      Refresh();
      const std::string words = m_searches[static_cast<size_t>(id - ID_SEARCH)];
      const auto sources = m_sources; // the page is cleared to show them
      Search(m_profile, sources, words);
      return true;
    }
    if (id == ID_FORGET && !m_searches.empty())
    {
      // The buttons go: the focus is taken from them first.
      SET_CONTROL_FOCUS(ID_WORDS, 0);
      ForgetSearches(m_profile);
      FillSearches();
      return true;
    }
    if (id >= ID_BUTTON && id < ID_BUTTON + static_cast<int>(MAX_ROWS))
    {
      Press(static_cast<size_t>(id - ID_BUTTON));
      return true;
    }
  }
  else if (message.GetMessage() == GUI_MSG_NOTIFY_ALL &&
           message.GetParam1() == GUI_MSG_WINDOW_RESET && !IsActive())
    Clear();
  return CGUIWindow::OnMessage(message);
}
