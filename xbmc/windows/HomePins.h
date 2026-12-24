/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace KODI::HOME
{
// A skin setting holds only ordered references, never a command, label or plug-in URL.
// The same key can be resolved only against this profile's current video sources.
struct Pin
{
  std::string key;
  bool row;
  bool search{false};
};

class Pins
{
public:
  static constexpr size_t MAX_PINS = 24;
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
          (setting[0] != 's' && setting[0] != 'r' && setting[0] != 'q'))
        return std::nullopt;
      if (!pins.Add({std::string(setting.substr(1, KEY_SIZE)), setting[0] == 'r',
                     setting[0] == 'q'}))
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
    {
      result += item.search ? 'q' : (item.row ? 'r' : 's');
      result += item.key;
    }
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
    if (Count() >= MAX_PINS || (pin.row && pin.search) || pin.key.size() != KEY_SIZE ||
        pin.key.find_first_not_of("0123456789abcdef") != std::string::npos ||
        Find(pin.key) != Count())
      return false;
    m_items.emplace_back(std::move(pin));
    return true;
  }

  enum class Edit
  {
    SHORTCUT,
    ROW,
    SEARCH,
    UP,
    DOWN,
    REMOVE
  };

  bool Change(size_t index, Edit edit)
  {
    if (index >= Count())
      return false;
    switch (edit)
    {
      case Edit::UP:
        if (index == 0)
          return false;
        std::swap(m_items[index], m_items[index - 1]);
        break;
      case Edit::DOWN:
        if (index + 1 == Count())
          return false;
        std::swap(m_items[index], m_items[index + 1]);
        break;
      case Edit::SHORTCUT:
      case Edit::ROW:
      case Edit::SEARCH:
        m_items[index].row = edit == Edit::ROW;
        m_items[index].search = edit == Edit::SEARCH;
        break;
      case Edit::REMOVE:
        m_items.erase(m_items.begin() + index);
        break;
    }
    return true;
  }

  bool HasSearch() const { return std::ranges::any_of(m_items, &Pin::search); }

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
