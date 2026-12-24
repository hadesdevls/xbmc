/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "HomeCatalogue.h"
#include "HomeSources.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class CDirectoryProvider;
class CFileItem;
class CGUIBaseContainer;
class CGUIWindow;
struct CPluginRequest;

namespace KODI::HOME
{
//! \brief What a row shows: the titles of a folder, and the card that opens all of it.
struct Titles
{
  Content content{Content::NOTHING};
  Look look{Look::POSTER};
  std::vector<std::shared_ptr<const CFileItem>> items;
};

/*!
 \brief The copy of a row for the disk, so that Home has it at once the next time.

 It only holds what a card shows and the address in the same add-on: no other address, and nothing that
 runs. What is read is looked at again, as anything else can write in a profile.
 */
std::string PackTitles(const Titles& titles, const std::string& url);
std::optional<Titles> UnpackTitles(const std::string& text, const std::string& url);
//! \brief The section of Home where these titles belong.
Where PlaceFor(Content content);
//! \brief Keep the copy of a folder, or of nothing, for the row that it is going to be.
void KeepTitles(const std::string& url, const Titles& titles);

/*!
 \brief A folder of an add-on that is listed in the background.

 Nothing of it comes up on the screen, and nobody waits for it: destroyed, the add-on ends on its own.
 */
class Asked
{
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::seconds SLOW{8};
  static constexpr std::chrono::seconds LIMIT{60};

  enum class State
  {
    WAITS,
    SLOW,
    READY, //!< there is something in it
    EMPTY,
    WORDS, //!< nothing, as it asks what to search
    CALLS, //!< nothing, as it wants the user to see or answer something
    FAILED
  };

  //! \brief An entry of the folder, in the order of the add-on.
  struct Child
  {
    std::string label;
    std::string url;
    bool folder{false}; //!< or an entry that only runs the add-on
    bool title{false}; //!< one of the titles, such as a series
  };

  explicit Asked(const std::string& url);
  ~Asked();
  Asked(const Asked&) = delete;
  Asked& operator=(const Asked&) = delete;

  State GetState() const;
  bool TimedOut() const;
  //! \brief Whether there is no answer yet, for another thread that waits for it.
  std::function<bool()> Waits() const;
  //! \brief What it listed, once it is ready.
  Titles GetTitles() const;
  const std::vector<Child>& Children() const;

private:
  struct Heard;

  std::shared_ptr<Heard> m_heard;
  std::shared_ptr<CPluginRequest> m_request;
  std::unique_ptr<CDirectoryProvider> m_provider;
  Clock::time_point m_start;
};

/*!
 \brief The rows of add-ons in the sections of Home.

 A section S is movies, tvshows, videos or own1 to own3. The skin has places for its rows, that it
 includes only for as many as Hades.Home.S.Slots says: who uses no row has none of this. For each place N
 it has a list for each Look, and a button. Their ids are 3, the number of the section, N in two
 figures, and 1 for posters, 2 for landscape, 3 for tiles, 4 for the button. The properties
 Hades.Home.S.N.Label, .AddOn, .Icon, .Look, .State, .Message and .Action say what to show.

 The rows of the section that is open are filled, those near the focus, a few at a time and never two
 of one add-on at once. What they showed the last time is there first. Everything here runs on the
 application's thread, except where it says otherwise.
 */
class Shelves
{
public:
  explicit Shelves(CGUIWindow& window);
  ~Shelves();

  //! \brief Read what the profile chose. Before the skin file is loaded, as that looks at the properties.
  void Load(int profile);
  //! \brief Home has rows that the skin file did not have a place for when it was loaded.
  bool NeedsPlaces() const { return m_needsPlaces; }
  //! \brief The skin file was loaded, or was good as it was.
  void Loaded() { m_needsPlaces = false; }
  //! \brief The lists are going away. What they show stays, for the next ones.
  void Unload();
  void Leave(int nextWindow);
  void Update();
  //! \brief A button was pressed. False where it is not one of these.
  bool Press(int control);
  //! \brief The key of the folder whose row has the focus, or empty.
  std::string FocusedKey() const;
  //! \brief What had the focus is not there any more. False where it was nothing of these rows.
  bool KeepFocus(int control);

private:
  using Clock = Asked::Clock;

  struct Shelf
  {
    Source source;
    std::string section;
    size_t slot{0};
    std::string name;
    std::string addon;
    std::unique_ptr<Watch> watch;
    std::unique_ptr<Asked> asked;
    Titles titles;
    int list{0}; //!< the list that shows them, or 0
    std::optional<Clock::time_point> answered;
    Clock::time_point retry{};
    int failures{0};
    bool renew{false};
    bool pressed{false};
    bool calls{false};
    bool looked{false}; //!< for a copy of the last time
    bool copied{false}; //!< the copy of the last time was there, with something or with nothing
    std::string state; //!< as the skin has it
    Look look{Look::POSTER};
  };

  struct Copies
  {
    std::atomic_bool done{false};
    std::map<std::string, Titles, std::less<>> found;
  };

  void Clear();
  void ReadCopies(const Pins& pins);
  void TakeCopies();
  void TakeAnswer(Shelf& shelf);
  void Show(Shelf& shelf);
  void Hide(Shelf& shelf);
  void Ask();
  void SetStates();
  void Focus();
  bool IsDue(const Shelf& shelf) const;
  std::string OpenSection() const;
  static bool IsEmpty(const Shelf& shelf);
  std::string StateOf(const Shelf& shelf) const;
  Shelf* Find(int control) const;
  CGUIBaseContainer* List(int id) const;
  void Set(const std::string& name, const std::string& value);

  CGUIWindow& m_window;
  int m_profile{-1};
  std::vector<std::unique_ptr<Shelf>> m_shelves;
  std::map<std::string, size_t, std::less<>> m_places; //!< by section, that the skin file has
  bool m_needsPlaces{false};
  std::set<std::string, std::less<>> m_properties;
  std::shared_ptr<Copies> m_copies;
  std::string m_keys; //!< whose copies were looked for
  std::string m_section;
  Clock::time_point m_opened;
  std::unique_ptr<Watch> m_away; //!< for the add-ons of rows that are not there, if any
  std::map<std::string, Clock::time_point, std::less<>> m_resting; //!< add-ons that do not answer
  int m_focus{0};
  int m_focusFrames{0};
};
} // namespace KODI::HOME
