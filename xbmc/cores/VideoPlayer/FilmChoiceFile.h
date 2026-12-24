/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <cstdint>
#include <memory>
#include <string>

namespace KODI::FILMMEMORY
{
// Both per-film lists belong to the profile selected when the film opened. Serialize each list
// with its own lock. The render thread never needs that lock, even when a write must be retried.
template<typename Memory>
class CFilmChoiceFile
{
public:
  explicit CFilmChoiceFile(const char* name) : m_name(name) {}

  bool Current() const
  {
    return m_directory && m_directory == CSpecialProtocol::ProfileDirectory();
  }

  bool Ready() const { return m_loaded && Current(); }

  void Open(const std::shared_ptr<const std::string>& directory)
  {
    if (m_directory == directory && m_loaded)
      return;

    m_directory = directory;
    m_choices = {};
    m_dirty = false;
    m_loaded = false;
    m_path.clear();
    if (!Current() || directory->empty())
      return;

    m_path = URIUtils::AddFileToFolder(*directory, m_name);
    m_loaded = Read();
    if (!m_loaded)
      CLog::Log(LOGWARNING, "Could not read {}. Leaving the saved choices intact", m_name);
  }

  auto Find(const std::string& key) const { return m_choices.Find(key); }

  template<typename Choice>
  bool Keep(const std::string& key, const Choice& choice)
  {
    if (!Current() || !m_loaded)
      return false;
    if (!m_choices.Keep(key, choice) && !m_dirty)
      return false;

    // Both names are already resolved. A concurrent profile switch cannot redirect the rename.
    const std::string temporary = m_path + ".new";
    const std::string text = m_choices.Text();
    XFILE::CFile file;
    m_dirty = true;
    if (file.OpenForWrite(temporary, true) &&
        (text.empty() || file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size())))
    {
      file.Close();
      if (XFILE::CFile::Rename(temporary, m_path))
      {
        m_dirty = false;
        return true;
      }
    }
    CLog::Log(LOGWARNING, "Could not save the film choices in {}", m_name);
    return false;
  }

  size_t Size() const { return m_choices.Size(); }

private:
  bool Read()
  {
    if (!XFILE::CFile::Exists(m_path, false))
      return true;

    // The larger list holds at most 1,000 entries of at most 252 bytes each. Check the size before
    // allocating. A failed open or short read must never count as a new, empty list.
    XFILE::CFile file;
    if (!file.Open(m_path))
      return false;
    const int64_t size = file.GetLength();
    if (size < 0 || size > 1024 * 1024)
      return false;

    std::string data(static_cast<size_t>(size), '\0');
    size_t offset = 0;
    while (offset < data.size())
    {
      const auto n = file.Read(data.data() + offset, data.size() - offset);
      if (n <= 0)
        return false;
      offset += static_cast<size_t>(n);
    }
    char extra;
    if (file.Read(&extra, 1) != 0)
      return false;

    m_choices.Parse(data);
    return true;
  }

  const char* const m_name;
  std::shared_ptr<const std::string> m_directory;
  std::string m_path;
  Memory m_choices;
  bool m_loaded{false};
  bool m_dirty{false};
};
} // namespace KODI::FILMMEMORY
