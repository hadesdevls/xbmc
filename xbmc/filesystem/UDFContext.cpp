/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "UDFContext.h"

#include "HttpSourceMemory.h"
#include "URL.h"
#include "threads/CriticalSection.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <chrono>
#include <map>
#include <mutex>

#include <udfread/udfread.h>

using namespace XFILE;

namespace
{
CCriticalSection g_mountLock;

//! Volumes currently mounted, so that concurrent readers of one image share a single mount
std::map<std::string, std::weak_ptr<CUDFContext>, std::less<>> g_mounts;

/*!
 * Hades: the volume of an image that is not on a local disk, kept mounted for this long after its
 * last reader let go, with the image closed (CUDFBlockInput::Suspend()). Opening a disc image
 * mounts its volume again and again: whether it is a Blu-ray, the list of its titles, the player,
 * each from a reader of its own (seven mounts in one opening, measured by bd4 of 1.0) - and over
 * the network every mount is a dozen requests to the server. The next reader within this time
 * takes the volume as it is; the image is opened again at its first read.
 */
constexpr auto KEEP_IDLE = std::chrono::seconds(60);

std::unique_ptr<CUDFContext> g_idle;
std::string g_idleImage;
std::chrono::steady_clock::time_point g_idleSince;
} // namespace

CUDFContext::~CUDFContext()
{
  if (m_udf)
    udfread_close(m_udf); // Closes the block input too
}

bool CUDFContext::Mount(const std::string& image)
{
  m_udf = udfread_init();
  if (!m_udf)
    return false;

  udfread_block_input* blockInput{m_blockInput.GetBlockInput(image)};
  if (!blockInput)
  {
    udfread_close(m_udf);
    m_udf = nullptr;
    return false;
  }

  if (udfread_open_input(m_udf, blockInput) < 0)
  {
    blockInput->close(blockInput);
    udfread_close(m_udf);
    m_udf = nullptr;
    return false;
  }

  return true;
}

void CUDFContext::Release(CUDFContext* context)
{
  // Hades: (KEEP_IDLE) only the volume of an image that is not on a local disk is kept, with its
  // image closed; the one kept before goes. The images are closed outside the lock (closing one
  // over the network stops its cache).
  if (!context->m_keepIdle)
  {
    delete context;
    return;
  }
  context->m_blockInput.Suspend();
  std::unique_ptr<CUDFContext> previous;
  {
    std::unique_lock lock(g_mountLock);
    previous = std::move(g_idle);
    g_idle.reset(context);
    g_idleImage = context->m_image;
    g_idleSince = std::chrono::steady_clock::now();
  }
  CLog::LogF(LOGDEBUG, "UDF volume of {} kept for {} s, its image closed",
             CURL::GetRedacted(context->m_image), KEEP_IDLE.count());
}

std::shared_ptr<CUDFContext> CUDFContext::Get(const std::string& image)
{
  {
    std::unique_lock lock(g_mountLock);
    if (const auto it{g_mounts.find(image)}; it != g_mounts.end())
    {
      if (std::shared_ptr<CUDFContext> context{it->second.lock()}; context)
        return context;

      g_mounts.erase(it);
    }

    // Hades: the volume kept after its last reader, taken again (KEEP_IDLE); one that is too old,
    // or of another image, goes
    if (g_idle && std::chrono::steady_clock::now() - g_idleSince > KEEP_IDLE)
      g_idle.reset();
    if (g_idle && g_idleImage == image)
    {
      std::shared_ptr<CUDFContext> context{g_idle.release(), &CUDFContext::Release};
      context->m_reuses++;
      CLog::Log(LOGINFO,
                "CUDFContext: the volume of the disc image {} was still mounted: taken again "
                "without reading it from the image ({} time(s))",
                URIUtils::IsInternetStream(image) ? CHttpSourceMemory::ShortForLog(image)
                                                  : CURL::GetRedacted(image),
                context->m_reuses);
      g_mounts[image] = context;
      return context;
    }
  }

  // Mounting reads the volume, which over a network takes long enough to hold up the mounts of
  // other images, so it is done without the lock.
  // Cannot use make_shared as the constructor is private
  std::unique_ptr<CUDFContext> mounted{new CUDFContext()};
  if (!mounted->Mount(image))
    return nullptr;
  mounted->m_image = image;
  mounted->m_keepIdle = !URIUtils::IsHD(image);

  std::unique_lock lock(g_mountLock);

  // One mounted meanwhile is shared, and this one let go of (after the lock, as it is declared
  // before it)
  if (const auto it{g_mounts.find(image)}; it != g_mounts.end())
  {
    if (std::shared_ptr<CUDFContext> other{it->second.lock()}; other)
      return other;
  }

  // One line per mount, so a run of reads that is sharing one mount is distinguishable from one
  // that is re-mounting for every file
  CLog::LogF(LOGDEBUG, "Mounted UDF volume of {}", CURL::GetRedacted(image));

  // Forget any volumes that have since been unmounted
  std::erase_if(g_mounts, [](const auto& mount) { return mount.second.expired(); });

  std::shared_ptr<CUDFContext> context{mounted.release(), &CUDFContext::Release};
  g_mounts[image] = context;

  return context;
}

CUDFMount::CUDFMount(const std::string& path)
{
  if (const CURL url{path}; url.IsProtocol("udf"))
    m_context = CUDFContext::Get(url.GetHostName());
}
