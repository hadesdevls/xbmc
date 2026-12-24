/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace KODI::HOME
{
//! \brief Where a folder of an add-on is, one place for each folder. The letters are those of the setting.
enum class Where : char
{
  SHORTCUT = 's', //!< the first page of Home, as a button that opens it
  ROW = 'r', //!< the first page of Home, as a row of titles
  SEARCH = 'q', //!< the search of Hades
  MOVIES = 'm', //!< a row in the section of films
  TVSHOWS = 't', //!< a row in the section of series
  VIDEOS = 'v', //!< a row in the section of videos
  OWN = 'o' //!< a row in the entry that its add-on has in the main menu
};

//! \brief Whether it is on the first page of Home, which shows its folders one at a time.
constexpr bool OnFirstPage(Where where)
{
  return where == Where::SHORTCUT || where == Where::ROW || where == Where::SEARCH;
}

// A skin setting holds only ordered references, never a command, label or plug-in URL.
// The same key can be resolved only against this profile's current video sources.
struct Pin
{
  std::string key;
  Where where{Where::ROW};
};

class Pins
{
public:
  static constexpr size_t MAX_PINS = 48;
  static constexpr size_t KEY_SIZE = 64;

  static std::optional<Pins> Parse(std::string_view setting)
  {
    Pins pins;
    if (setting.empty())
      return pins;
    if (!setting.starts_with("v1:") || setting.size() > 3 + MAX_PINS * (KEY_SIZE + 1))
      return std::nullopt;

    setting.remove_prefix(3);
    do
    {
      if (setting.size() < KEY_SIZE + 1 ||
          std::string_view("srqmtvo").find(setting[0]) == std::string_view::npos ||
          !pins.Add({std::string(setting.substr(1, KEY_SIZE)), static_cast<Where>(setting[0])}))
        return std::nullopt;
      setting.remove_prefix(KEY_SIZE + 1);
    } while (!setting.empty());
    return pins;
  }

  std::string Save() const
  {
    if (m_items.empty())
      return {};
    std::string result{"v1:"};
    for (const auto& item : m_items)
      result += static_cast<char>(item.where) + item.key;
    return result;
  }

  size_t Count() const { return m_items.size(); }
  const Pin& operator[](size_t index) const { return m_items.at(index); }

  size_t Find(std::string_view key) const
  {
    const auto it = std::ranges::find(m_items, key, &Pin::key);
    return static_cast<size_t>(it - m_items.begin());
  }

  bool Add(Pin pin)
  {
    if (Count() >= MAX_PINS || pin.key.size() != KEY_SIZE ||
        pin.key.find_first_not_of("0123456789abcdef") != std::string::npos ||
        Find(pin.key) != Count())
      return false;
    m_items.emplace_back(std::move(pin));
    return true;
  }

  //! \brief Put a folder in another place, after those that are there already.
  bool Put(size_t index, Where where)
  {
    if (index >= Count())
      return false;
    if (m_items[index].where == where)
      return true;
    auto pin = std::move(m_items[index]);
    m_items.erase(m_items.begin() + static_cast<std::ptrdiff_t>(index));
    pin.where = where;
    m_items.push_back(std::move(pin));
    return true;
  }

  //! \brief Change the order of two.
  bool Swap(size_t a, size_t b)
  {
    if (a >= Count() || b >= Count() || a == b)
      return false;
    std::swap(m_items[a], m_items[b]);
    return true;
  }

  bool Remove(size_t index)
  {
    if (index >= Count())
      return false;
    m_items.erase(m_items.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
  }

  bool HasSearch() const
  {
    return std::ranges::any_of(m_items, [](const Pin& pin) { return pin.where == Where::SEARCH; });
  }

  //! \brief Whether a section of Home, or an entry of its own, has any.
  bool HasRows() const
  {
    return std::ranges::any_of(m_items, [](const Pin& pin) { return !OnFirstPage(pin.where); });
  }

  //! \brief Only those of the first page of Home, in their order.
  Pins FirstPage() const
  {
    Pins pins;
    std::ranges::copy_if(m_items, std::back_inserter(pins.m_items),
                         [](const Pin& pin) { return OnFirstPage(pin.where); });
    return pins;
  }

  // Zero is the original Home shelf. Preserve focus on the same source after a move.
  size_t Restore(std::string_view key, size_t position) const
  {
    const auto index = Find(key);
    return index < Count() ? index + 1 : std::min(position, Count());
  }

  size_t Step(size_t position, bool forward) const
  {
    if (position > Count())
      return 0;
    if (forward)
      return position == Count() ? 0 : position + 1;
    return position == 0 ? Count() : position - 1;
  }

private:
  std::vector<Pin> m_items;
};
} // namespace KODI::HOME
