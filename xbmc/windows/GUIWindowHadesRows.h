/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "HomeShelves.h"
#include "HomeSources.h"
#include "guilib/GUIWindow.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class CFileItem;

/*!
 \brief The page where the user says which folders of the video add-ons Home shows, and where.

 The skin file HadesRows.xml has one list, 28300, and two buttons, 28301 and 28302. The property
 Hades.Rows.Page says what the page is about: "rows", those that there are; "addons", to choose one; or
 "folders", those of an add-on, as a tree that opens in its place. Hades.Rows.Title, .Text, .Button and
 .Other have the words. An entry of the list has the properties

 - Kind: row, addon, folder, titles, tiles or search
 - Section: the place in Home, on the first row of each
 - Mark: "on" or "off" where it can be ticked
 - Open: "yes" or "no" where it has others below
 - Depth: how far it is from the first level, from 0 to 3
 - State: "waits" while the add-on is asked, "away" for a row that cannot be shown now
 - Moving: "yes" for the row that the arrows move now

 No folder is listed until the user presses it: an add-on can have entries that do something when they are.
 */
class CGUIWindowHadesRows : public CGUIWindow
{
public:
  CGUIWindowHadesRows();
  ~CGUIWindowHadesRows() override;

  /*!
   \brief Open the page, and nothing where the skin does not have it.
   \param add start with the choice of an add-on
   \param key the row that has the focus
   */
  void Show(int profile, bool add, const std::string& key = {});

  bool OnMessage(CGUIMessage& message) override;
  bool OnAction(const CAction& action) override;
  void FrameMove() override;

protected:
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void OnWindowUnload() override { Clear(); }

private:
  enum class Page
  {
    ROWS,
    ADDONS,
    FOLDERS
  };

  struct Folder
  {
    std::string label;
    std::string url;
    KODI::HOME::Note note;
    Folder* parent{nullptr};
    std::unique_ptr<KODI::HOME::Asked> asked;
    std::optional<KODI::HOME::Asked::State> state; //!< the last answer
    KODI::HOME::Titles titles;
    std::vector<std::unique_ptr<Folder>> children;
    std::optional<KODI::HOME::Where> where; //!< where it is on Home already
    bool ticked{false};
    bool open{false};
    bool queued{false};

    bool IsMenu() const { return titles.content == KODI::HOME::Content::FOLDERS; }
  };

  //! \brief A line of the page of folders. All the entries of a folder, as one row, are a line too.
  struct Line
  {
    Folder* folder{nullptr};
    bool all{false};
    int depth{0};
  };

  void Clear();
  void Fill();
  void FillRows();
  void FillAddons();
  void FillFolders();
  void AddLines(Folder& folder, int depth);
  std::shared_ptr<CFileItem> Describe(const Line& line) const;
  void SetTexts(std::string_view page,
                const std::string& title,
                const std::string& text,
                const std::string& button,
                const std::string& other);
  size_t Selected();
  std::vector<Folder*> Changes() const;

  bool Save(KODI::HOME::Config config);
  void PressButton(bool other);
  void PressRow(size_t index);
  void PressAddon(size_t index);
  void PressFolder(size_t index);
  void Move(bool down);
  void Open(const KODI::HOME::Source& source);
  bool Update(Folder& folder);
  void Ask();
  bool Keep();
  bool Back();
  static std::optional<KODI::HOME::Where> Guess(const Folder& folder);
  std::optional<KODI::HOME::Where> PlaceOf(
      const Folder& folder, std::map<const Folder*, KODI::HOME::Where>& told);

  int m_profile{-1};
  Page m_page{Page::ROWS};
  bool m_filled{false};
  std::string m_key; //!< the row that has the focus
  bool m_moving{false};
  bool m_leaving{false};
  int m_toButton{0}; //!< for how many frames the focus still tries to go to the button
  KODI::HOME::Config m_config;
  std::vector<KODI::HOME::Placed> m_rows;
  std::vector<KODI::HOME::Source> m_addons;
  std::string m_addon; //!< the name of the one that is open
  std::unique_ptr<Folder> m_root;
  std::vector<Line> m_lines;
};
