/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqControl.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace AE::PEQ
{
#if defined(TARGET_LINUX)
// The choice of one user, in one file of the profile folder. It holds the text
// of the filters, so that the original file and its USB drive can go away.
// Neither function belongs in the audio thread.
struct Saved
{
  Choice choice;
  bool damaged{false}; // There is a file, and nothing in it can be trusted.
};
[[nodiscard]] Saved LoadChoice(const std::string& file);

// All of it or nothing: until the new file is on the disk, the last one stays.
// A damaged one is kept with another name. No filters means no file.
[[nodiscard]] bool SaveChoice(const std::string& file, const Choice& choice);

// What each file is to say, of the last one who asked. Whoever saves takes what
// is wanted at that moment, and there is one at a time: of two changes in a row,
// the old one is never what stays. The threads that save can be any.
class CSaveNewest
{
public:
  using Save = std::function<bool(const std::string&, const Choice&)>;
  explicit CSaveNewest(Save save = SaveChoice) : m_save(std::move(save)) {}

  void Want(const std::string& file, Choice choice);
  // Until it is on the disk. True: the file says what was wanted last, also if
  // somebody else saved it. What fails is still wanted.
  [[nodiscard]] bool Write(const std::string& file);
  // The same for every file that has something to say.
  [[nodiscard]] bool Write();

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

// An output that has its own has another file beside that one, by its key. No key:
// the same file.
[[nodiscard]] std::string OwnFile(const std::string& file, const std::string& key);
// All of them. The files that cannot be trusted are named, and left out.
[[nodiscard]] Control::Own LoadOwn(const std::string& file, std::vector<std::string>& damaged);
#endif
} // namespace AE::PEQ
