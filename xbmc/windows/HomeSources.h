/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "HomeNotes.h"
#include "HomePins.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class CFileItem;
class CGUIBaseContainer;
struct CPluginRequest;

/*!
 \brief The folders of video add-ons that a profile put on Home, or in the search of Hades.

 Everything here runs on the application's thread, except where it says otherwise. What an add-on
 says of itself, addresses and labels, is only ever data. No add-on is asked for anything until the
 user goes to a folder of it, or searches.
 */
namespace KODI::HOME
{
struct Source
{
  enum class Kind
  {
    ADDON, //!< the first folder of an add-on
    FAVOURITE,
    FOLDER, //!< chosen in the add-on, see Note
    ACTION
  };

  std::string key;
  std::string label;
  std::string icon;
  std::string url;
  Kind kind{Kind::ADDON};
  std::string parent; //!< the folder of an ACTION
  std::string answer; //!< see Note::answer
};

//! \brief What a profile chose: the order, in the skin, and what is known of each folder, in a file.
struct Config
{
  Pins pins;
  Notes notes;
};

std::string Text(int id);
//! \brief A label of an add-on as plain text of one line.
std::string PlainText(std::string text);
std::string Key(const std::string& url);

//! \brief The profile in use, or -1 where its folders cannot be shown: locked, or another skin.
int ActiveProfile();
std::optional<Pins> ReadPins(int profile);
std::optional<Config> ReadConfig(int profile);
//! \brief Save what changed since \p before was read. Not over the change of somebody else.
bool WriteConfig(int profile, const Config& before, Config after);
/*!
 \brief Write a small file, on any thread. A reader finds the old one or the new one, never half of one.
 Without anything to say there is no file.
 */
bool WriteSmallFile(const std::string& path, const std::string& data);

//! \brief How many rows a section of Home has at most.
constexpr size_t MAX_ROWS = 12;
//! \brief How many add-ons can have an entry of their own in the main menu.
constexpr size_t MAX_OWN = 3;

//! \brief A folder that the user chose, with its place in Home.
struct Placed
{
  size_t pin{0};
  Where where{Where::ROW};
  std::string section; //!< movies, tvshows, videos, own1... or empty where it is not in one
  size_t slot{0}; //!< in the section, from 1
  std::string name; //!< without the add-on
  std::string addon;
  std::optional<Source> source; //!< none while its add-on is not there, and then it has no slot
  std::string away; //!< the id of the add-on that is not there
};
//! \brief All of them, in the order of the places in Home and of the user in each.
std::vector<Placed> Arrange(const Config& config);
//! \brief Whether there is room there for one more folder, or for this one if it is chosen already.
bool HasRoom(const Config& config, const std::string& url, Where where);
//! \brief Put a folder in a place, also when it has another one.
bool Put(Config& config, const Note& note, Where where);
//! \brief The note of a folder that was chosen, named after its add-on and itself.
Note MakeNote(const std::string& url, const std::string& parent, const std::string& label);
//! \brief Tell the user that there is no room left.
void NotifyNoRoom(const std::string& title);
//! \brief The name of a place for the user. That of an add-on's own entry is its name.
std::string PlaceName(Where where, const std::string& addon);
//! \brief The entry in the main menu is there for what was just put in its section.
void ShowSection(Where where);
//! \brief An entry of an add-on that opens no folder of its own, such as "New search".
bool IsAction(const CFileItem& item);

/*!
 \brief What can be shown now, in alphabetical order: the enabled video add-ons, the favourites that
 are a folder of one, and the folders that the user chose. No add-on is run to know.
 */
std::vector<Source> Sources(const Notes& notes);
//! \brief The searches of the profile that can be used now, in its order.
std::vector<Source> SearchSources(const Config& config);

/*!
 \brief Show a list to choose from. -1 where nothing was chosen, or the profile is not the same.
 \param focused the entry that has the focus at first. None has the sign of something that is set already.
 */
int Select(int profile,
           const std::string& title,
           const std::vector<std::string>& entries,
           int focused = 0);
void Notify(const std::string& title, const std::string& message);
bool WindowMatches(int condition, int window);
//! \brief Whether a window that closes for this one leaves to the video folders or the player.
bool GoesToVideo(int nextWindow);

/*!
 \brief The last searches of the profile in use, the newest first: the words, exactly as they were given.

 They are in a small file of the profile, and nothing else reads it. Words that are not plain text of one
 line of the usual length are searched for, and not kept.
 */
constexpr size_t MAX_SEARCHES = 8;
std::vector<std::string> RecentSearches(int profile);
void ForgetSearches(int profile);

//! \brief Ask for the words of a search. False where there are none.
bool AskWords(std::string& words);
/*!
 \brief Search in every add-on chosen for it. The words are asked for once, if any needs them: on the page
 of the search, next to the last ones, or with the keyboard at once where there are none yet.
 */
void Search(int profile);
void Search(int profile, std::vector<Source> sources, std::string words = {});
//! \brief Open a search in its add-on, which gets the words when it asks for them.
void OpenSearch(int profile, const Source& source, const std::string& words);
//! \brief The video window lists a folder. This is how the address of the results is learned.
void Listed(const std::string& path, int items);

//! \brief Ask for another name. Nothing where there is none.
std::optional<Config> Rename(const Config& saved, const Source& source, const std::string& shown);
//! \brief Choose the entry of an add-on that searches, for the search of Hades.
std::optional<Config> AddSearch(int profile, const Config& saved);
/*!
 \brief Ask where in Home, where there is room for it. The place that is proposed has the focus.
 \param list false for a folder that asks what to search: it can only be used in the search, or opened from there
 */
std::optional<Where> AskPlace(int profile,
                              const Config& config,
                              const std::string& title,
                              const std::string& url,
                              Where proposed,
                              bool list = true);

enum class Place
{
  HOME,
  SEARCH
};
bool IsPlaced(const CFileItem& item, Place place);
//! \param folder the folder that lists the item, where it is known
bool CanPlace(const CFileItem& item, const std::string& folder, Place place);
void TogglePlace(const CFileItem& item, const std::string& folder, Place place);

//! \brief A list that an add-on fills in the background.
class Row
{
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::seconds SLOW{8};
  static constexpr std::chrono::seconds LIMIT{60};

  enum class State
  {
    NONE,
    LOADING,
    SLOW,
    READY,
    EMPTY,
    ASKS, //!< empty, as the add-on asked for text
    FAILED
  };

  using Answer = std::shared_ptr<const CPluginRequest>;

  /*!
   \brief Fill the list.
   \param shown an earlier answer, shown until there is another
   \param ask whether to ask the add-on, or only show that answer
   \param words for the add-on, if it asks for them. No keyboard opens, with or without them.
   */
  void Start(CGUIBaseContainer& list,
             int window,
             const std::string& url,
             const Answer& shown,
             bool ask,
             std::optional<std::string> words = {});
  //! \brief Empty the list, and leave the add-on without waiting for it.
  void Stop(CGUIBaseContainer* list, int window);

  State GetState() const;
  bool Loading() const;
  //! \brief A new answer with something to show, once.
  Answer TakeAnswer();

private:
  std::shared_ptr<CPluginRequest> m_request;
  Clock::time_point m_start;
  bool m_active{false};
  bool m_shown{false};
  bool m_taken{false};
};

//! \brief The name of a state for the skin, and what to tell the user about it.
std::string_view StateName(Row::State state);
std::string StateText(Row::State state);

//! \brief Notes, on any thread, that a folder may have gone. Read on the application's thread.
class Watch
{
public:
  explicit Watch(const Source& source);
  //! \brief Whether one of these add-ons, that were not there, is back.
  explicit Watch(std::set<std::string, std::less<>> away);
  ~Watch();
  Watch(const Watch&) = delete;
  Watch& operator=(const Watch&) = delete;

  bool Changed() const { return m_changed; }

private:
  const bool m_favourite;
  std::atomic_bool m_changed{false};
};
} // namespace KODI::HOME
