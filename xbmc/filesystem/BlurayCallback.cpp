/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BlurayCallback.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <cstdlib>
#include <memory>
#include <string_view>

using namespace XFILE;

struct SDirState
{
  CFileItemList list;
  int curr = 0;
};

namespace
{
// Hades: the real path of a local file or folder, empty when it is not there or not local
std::string RealLocalPath(const std::string& path)
{
  const std::string local = CSpecialProtocol::TranslatePath(path);
  if (local.empty() || local.front() != '/')
    return {};
  const std::unique_ptr<char, decltype(&free)> real(realpath(local.c_str(), nullptr), &free);
  return real ? std::string(real.get()) : std::string();
}

/*
 * Hades: whether a file or folder that libbluray asks for by its path in the disc is in the disc.
 *
 * For a disc in a local folder (a BDMV folder on a disk, a USB drive, a mounted disc), the real
 * path of what is opened has to be the folder itself or under it: a symbolic link in the folder
 * that leads out of it is not followed. The Java (BD-J) code of a disc runs in the isolated BD-J
 * host, which reaches the disc only through these callbacks, run by Kodi as root; a link to
 * /storage in a folder made for that would otherwise read for the disc's code what the host
 * cannot read itself. libbluray asks only for relative paths without "..", and checks the paths
 * of the host the same way; this is the check that only Kodi can make, because only Kodi knows
 * the folder (libbluray's files mode). The URL of another filesystem (smb://, nfs://, udf:// of a
 * disc image...) is not a local path: its own server resolves its links, inside its share or
 * image. What is opened is the real path that was checked.
 */
bool InsideDisc(const std::string& root, const std::string& path, std::string& open)
{
  open = path;
  const std::string local = CSpecialProtocol::TranslatePath(root);
  if (local.empty() || local.front() != '/')
    return true;
  const std::string realRoot = RealLocalPath(root);
  const std::string realPath = RealLocalPath(path);
  if (realRoot.empty() || realPath.empty())
    return false;
  // what is opened is the real path that was checked, not the link again
  open = realPath;
  if (realPath == realRoot)
    return true;
  const std::string prefix = realRoot == "/" ? realRoot : realRoot + "/";
  if (realPath.compare(0, prefix.size(), prefix) == 0)
    return true;
  CLog::Log(LOGWARNING,
            "CBlurayCallback - {} of the disc in {} leads out of it ({}), and is not opened",
            CURL::GetRedacted(path), CURL::GetRedacted(root), CURL::GetRedacted(realPath));
  return false;
}
} // namespace

void CBlurayCallback::bluray_logger(const char* msg)
{
  // Hades: libbluray says whether Blu-ray Java (BD-J) menus can run, and why not, only in lines
  // of bdj.c, and with the mask that Kodi sets (DBG_CRIT | DBG_BLURAY | DBG_NAV) only the
  // critical ones of that file reach here: a few per disc. They answer "why is there no menu",
  // so they go to the log without debug logging.
  // BD-Live: each name and connection, allowed or refused (libbluray and the BD-J service).
  // The BD-J service: its lines (bdj-host:) are libbluray's critical ones there (the service takes
  // Kodi's debug mask), at most 100 a second (its client in libbluray drops the rest and says how
  // many); they are what says why the Java of a disc stopped or waits, and nothing else does.
  const bool bdj = msg && (std::string_view(msg).starts_with("bdj.c:") ||
                           std::string_view(msg).starts_with("bdj-host:") ||
                           std::string_view(msg).find("BD-Live: ") != std::string_view::npos);
  CLog::Log(bdj ? LOGINFO : LOGDEBUG, "CBlurayCallback::Logger - {}", msg);
}

void CBlurayCallback::dir_close(BD_DIR_H *dir)
{
  if (dir)
  {
    CLog::Log(LOGDEBUG, "CBlurayCallback - Closed dir ({})", fmt::ptr(dir));
    delete static_cast<SDirState*>(dir->internal);
    delete dir;
  }
}

BD_DIR_H* CBlurayCallback::dir_open(void *handle, const char* rel_path)
{
  std::string strRelPath(rel_path);
  std::string* strBasePath = reinterpret_cast<std::string*>(handle);
  if (!strBasePath)
  {
    CLog::Log(LOGDEBUG, "CBlurayCallback - Error opening dir, null handle!");
    return nullptr;
  }

  std::string strDirname = URIUtils::AddFileToFolder(*strBasePath, strRelPath);
  if (URIUtils::HasSlashAtEnd(strDirname))
    URIUtils::RemoveSlashAtEnd(strDirname);

  CLog::Log(LOGDEBUG, "CBlurayCallback - Opening dir {}", CURL::GetRedacted(strDirname));

  std::string strOpen;
  if (!InsideDisc(*strBasePath, strDirname, strOpen))
    return nullptr;

  SDirState *st = new SDirState();
  if (!CDirectory::GetDirectory(strOpen, st->list, "", DIR_FLAG_DEFAULTS))
  {
    if (!CFile::Exists(strDirname))
      CLog::Log(LOGDEBUG, "CBlurayCallback - Error opening dir! ({})",
                CURL::GetRedacted(strDirname));
    delete st;
    return nullptr;
  }

  BD_DIR_H *dir = new BD_DIR_H;
  dir->close = dir_close;
  dir->read = dir_read;
  dir->internal = (void*)st;

  return dir;
}

int CBlurayCallback::dir_read(BD_DIR_H *dir, BD_DIRENT *entry)
{
  SDirState* state = static_cast<SDirState*>(dir->internal);

  if (state->curr >= state->list.Size())
    return 1;

  strncpy(entry->d_name, state->list[state->curr]->GetLabel().c_str(), sizeof(entry->d_name) - 1);
  entry->d_name[sizeof(entry->d_name) - 1] = 0;
  state->curr++;

  return 0;
}

void CBlurayCallback::file_close(BD_FILE_H *file)
{
  if (file)
  {
    delete static_cast<CFile*>(file->internal);
    delete file;
  }
}

int CBlurayCallback::file_eof(BD_FILE_H *file)
{
  if (static_cast<CFile*>(file->internal)->GetPosition() == static_cast<CFile*>(file->internal)->GetLength())
    return 1;
  else
    return 0;
}

BD_FILE_H * CBlurayCallback::file_open(void *handle, const char *rel_path)
{
  std::string strRelPath(rel_path);
  std::string* strBasePath = reinterpret_cast<std::string*>(handle);
  if (!strBasePath)
  {
    CLog::Log(LOGDEBUG, "CBlurayCallback - Error opening dir, null handle!");
    return nullptr;
  }

  std::string strFilename = URIUtils::AddFileToFolder(*strBasePath, strRelPath);

  std::string strOpen;
  if (!InsideDisc(*strBasePath, strFilename, strOpen))
    return nullptr;

  BD_FILE_H *file = new BD_FILE_H;

  file->close = file_close;
  file->seek = file_seek;
  file->read = file_read;
  file->write = file_write;
  file->tell = file_tell;
  file->eof = file_eof;

  CFile* fp = new CFile();
  if (fp->Open(strOpen))
  {
    file->internal = (void*)fp;
    return file;
  }

  CLog::Log(LOGDEBUG, "CBlurayCallback - Error opening file! ({})", CURL::GetRedacted(strFilename));

  delete fp;
  delete file;

  return nullptr;
}

int64_t CBlurayCallback::file_seek(BD_FILE_H *file, int64_t offset, int32_t origin)
{
  return static_cast<CFile*>(file->internal)->Seek(offset, origin);
}

int64_t CBlurayCallback::file_tell(BD_FILE_H *file)
{
  return static_cast<CFile*>(file->internal)->GetPosition();
}

int64_t CBlurayCallback::file_read(BD_FILE_H *file, uint8_t *buf, int64_t size)
{
  return static_cast<int64_t>(static_cast<CFile*>(file->internal)->Read(buf, static_cast<size_t>(size)));
}

int64_t CBlurayCallback::file_write(BD_FILE_H *file, const uint8_t *buf, int64_t size)
{
  return static_cast<int64_t>(static_cast<CFile*>(file->internal)->Write(buf, static_cast<size_t>(size)));
}
