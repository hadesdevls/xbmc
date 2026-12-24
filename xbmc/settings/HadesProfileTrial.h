/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/HadesProfiles.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/*!
 * \file
 * \brief Hades: values of the picture that are only tried in the video that plays, over what its profile and the
 *        settings give ("Hades in your browser"). Nothing of them is saved: the video has its own values again when
 *        the trial ends, and it ends with the file. The rules, without Kodi (a host test runs them); their place in
 *        the player is in HadesProfilesKodi.cpp.
 */
namespace KODI::SETTINGS::PROFILES::TRIAL
{

class CTrial
{
public:
  using Choice = std::shared_ptr<const Decision>;
  //! A setting as it is saved; nothing: not in this Kodi
  using Current = std::function<std::optional<int>(const std::string&)>;

  bool Active() const { return !m_values.empty(); }
  //! The video as it was before is on, while somebody holds it to compare
  bool Held() const { return m_held; }
  //! Something of it is in the place of the video's own decision
  bool Shows() const { return m_base != nullptr; }
  const Choice& Base() const { return m_base; }
  const std::vector<Set>& Values() const { return m_values; }

  /*!
   * \brief Tries these values, over those that are tried already. One that the video has anyway is not a trial
   * \param now the video's own decision, where no trial is on yet
   * \return what the video has from now on
   */
  Choice Put(const Choice& now, const std::vector<Set>& values, const Current& current)
  {
    if (!m_base)
      m_base = now;
    for (const Set& set : values)
    {
      std::erase_if(m_values, [&set](const Set& s) { return s.setting == set.setting; });
      if (Own(m_base, set.setting, current) != set.value)
        m_values.push_back(set);
    }
    return Shown(current);
  }

  //! The video without the trial while `held`, or without its profile where nothing is tried; nothing: it would be
  //! the same
  Choice Hold(bool held, const Choice& now, const Current& current)
  {
    if (held == m_held)
      return nullptr;
    if (held && !Active() && (!now || now->applied.empty()))
      return nullptr;
    if (!m_base)
      m_base = now;
    m_held = held;
    return Shown(current);
  }

  //! The video's own decision was made again: what it has with the trial over it
  Choice Rebase(const Choice& base, const Current& current)
  {
    m_base = base;
    // (what the new one gives by itself is not tried any longer)
    std::erase_if(m_values, [&](const Set& s) { return Own(base, s.setting, current) == s.value; });
    return Shown(current);
  }

  //! \return the video's own decision, for its place again
  Choice End()
  {
    Choice base = std::move(m_base);
    *this = {};
    return base;
  }

  //! What a decision gives a setting, or the setting itself
  static std::optional<int> Own(const Choice& decision, const std::string& id, const Current& current)
  {
    const auto given = decision ? ValueFor(*decision, id) : std::nullopt;
    return given ? given : current ? current(id) : std::nullopt;
  }

private:
  Choice Shown(const Current& current)
  {
    if (!Active() && !m_held)
      return End();
    auto shown = std::make_shared<Decision>(*m_base);
    shown->trial = !m_held;
    if (m_held)
    {
      if (Active())
        return m_base;
      shown->applied.clear();
      return shown;
    }
    for (const Set& set : m_values)
    {
      const auto it = std::ranges::find(shown->applied, set.setting, &Applied::setting);
      if (it != shown->applied.end())
        it->value = set.value;
      else
        shown->applied.push_back({set.setting, set.value, (current ? current(set.setting) : std::nullopt).value_or(set.value)});
    }
    return shown;
  }

  Choice m_base; //!< the video's own, kept while something else is in its place
  std::vector<Set> m_values;
  bool m_held = false;
};

} // namespace KODI::SETTINGS::PROFILES::TRIAL
