/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPcmControl.h"
#include "AEPcmFile.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace AE::SOUND
{
#if defined(TARGET_LINUX)
// The choices of one user in files (AEPcmFile.h). Kind says how each is written: TITLE,
// MAX_FILE, Write() and Parse(). What the user chose is in them, not the file that it
// was made from, which can go away with its USB drive.
template<class Kind>
struct Saved
{
  Choice<typename Kind::Content> choice;
  bool damaged{false}; // There is a file, and nothing in it can be trusted.
};

template<class Kind>
[[nodiscard]] Saved<Kind> LoadChoice(const std::string& file)
{
  auto [text, damaged] = LoadFile(file, Kind::TITLE, Kind::MAX_FILE);
  if (!text)
    return {{}, damaged};
  auto choice = Kind::Parse(std::move(*text));
  return choice ? Saved<Kind>{std::move(*choice)} : Saved<Kind>{{}, true};
}

// Nothing chosen means no file.
template<class Kind>
[[nodiscard]] bool SaveChoice(const std::string& file, const Choice<typename Kind::Content>& choice)
{
  std::optional<std::string> text;
  if (choice.filters)
    text = Kind::Write(choice);
  return SaveFile(file, Kind::TITLE, text, LoadChoice<Kind>(file).damaged);
}

// What each file is to say, of the last one who asked. Whoever saves takes what
// is wanted at that moment, and there is one at a time: of two changes in a row,
// the old one is never what stays. The threads that save can be any.
template<class Kind>
class SaveNewest
{
public:
  using Choice = SOUND::Choice<typename Kind::Content>;
  using Save = std::function<bool(const std::string&, const Choice&)>;
  explicit SaveNewest(Save save = SaveChoice<Kind>) : m_save(std::move(save)) {}

  void Want(const std::string& file, Choice choice)
  {
    const std::lock_guard lock(m_lock);
    m_wanted.insert_or_assign(file, Wanted{std::move(choice), ++m_turn});
  }

  // Until it is on the disk. True: the file says what was wanted last, also if
  // somebody else saved it. What fails is still wanted.
  [[nodiscard]] bool Write(const std::string& file)
  {
    const std::lock_guard one(m_writing);
    std::unique_lock lock(m_lock);
    const auto found = m_wanted.find(file);
    if (found == m_wanted.end())
      return true;
    const Wanted wanted = found->second;
    lock.unlock();
    if (!m_save(file, wanted.choice))
      return false;
    lock.lock();
    // (a newer one that came meanwhile is still to be saved)
    if (const auto now = m_wanted.find(file);
        now != m_wanted.end() && now->second.turn == wanted.turn)
      m_wanted.erase(now);
    return true;
  }

  // The same for every file that has something to say.
  [[nodiscard]] bool Write()
  {
    std::vector<std::string> files;
    {
      const std::lock_guard lock(m_lock);
      for (const auto& [file, wanted] : m_wanted)
        files.push_back(file);
    }
    bool all = true;
    for (const auto& file : files)
      all = Write(file) && all;
    return all;
  }

private:
  struct Wanted
  {
    Choice choice;
    uint64_t turn;
  };
  const Save m_save;
  std::mutex m_lock; // of m_wanted, for a moment
  std::mutex m_writing; // one file at a time, for as long as the disk takes
  std::map<std::string, Wanted> m_wanted;
  uint64_t m_turn{0};
};

// Those of the outputs that have their own. The files that cannot be trusted are named,
// and left out.
template<class Kind>
[[nodiscard]] typename Control<Kind>::Own LoadOwn(const std::string& file,
                                                  std::vector<std::string>& damaged)
{
  typename Control<Kind>::Own own;
  for (const auto& [key, path] : OwnFiles(file))
  {
    auto saved = LoadChoice<Kind>(path);
    if (saved.damaged)
      damaged.push_back(path);
    else if (saved.choice.filters)
      own[key] = std::move(saved.choice);
  }
  return own;
}
#endif
} // namespace AE::SOUND
