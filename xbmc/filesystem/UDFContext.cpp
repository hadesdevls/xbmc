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
#include <condition_variable>
#include <map>
#include <mutex>
#include <vector>

#include <udfread/udfread.h>

using namespace XFILE;

namespace
{
CCriticalSection g_mountLock;
bool g_accepting{false};
// Include opens in progress and last releases whose weak pointers have already expired.
size_t g_volumes{0};
std::condition_variable_any g_drained;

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
std::chrono::steady_clock::time_point g_idleSince;
} // namespace

void CUDFContext::Start()
{
  std::unique_lock lock(g_mountLock);
  g_accepting = true;
}

void CUDFContext::Shutdown()
{
  std::unique_ptr<CUDFContext> idle;
  std::vector<std::shared_ptr<CUDFContext>> readers;
  {
    std::unique_lock lock(g_mountLock);
    g_accepting = false;
    idle = std::move(g_idle);
    for (auto& [image, volume] : g_mounts)
    {
      if (auto context = volume.lock())
        readers.emplace_back(std::move(context));
    }
    g_mounts.clear();
  }

  // No global lock across file operations. A file can outlive the application.
  // Keep its handle valid for libudfread to release, but retire its input now.
  idle.reset();
  for (const auto& context : readers)
  {
    context->m_blockInput.Shutdown();
    context->m_detached = true;
  }

  // Only transient opens and releases can still be using application services.
  // Do not wait for the owners of the files above to release their handles.
  std::unique_lock lock(g_mountLock);
  g_volumes -= readers.size();
  g_drained.wait(lock, [] { return g_volumes == 0; });
}

CUDFContext::~CUDFContext()
{
  if (m_udf)
    udfread_close(m_udf); // Closes the block input too

  if (!m_detached)
  {
    std::unique_lock lock(g_mountLock);
    if (--g_volumes == 0 && !g_accepting)
      g_drained.notify_all();
  }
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
  std::unique_ptr<CUDFContext> volume{context};
  if (context->m_detached || !context->m_keepIdle)
    return;

  context->m_blockInput.Suspend();
  std::unique_lock lock(g_mountLock);
  if (!g_accepting)
    return;

  CLog::LogF(LOGDEBUG, "UDF volume of {} kept for {} s, its image closed",
             CURL::GetRedacted(context->m_image), KEEP_IDLE.count());
  g_idleSince = std::chrono::steady_clock::now();
  g_idle.swap(volume); // Drop the previous volume after unlocking. Do not use context again.
}

std::shared_ptr<CUDFContext> CUDFContext::Get(const std::string& image)
{
  std::unique_ptr<CUDFContext> mounted;
  std::unique_ptr<CUDFContext> expired;
  {
    std::unique_lock lock(g_mountLock);
    if (!g_accepting)
      return nullptr;

    if (const auto it{g_mounts.find(image)}; it != g_mounts.end())
    {
      if (std::shared_ptr<CUDFContext> context{it->second.lock()}; context)
        return context;

      g_mounts.erase(it);
    }

    // Hades: the volume kept after its last reader, taken again (KEEP_IDLE); one that is too old,
    // or of another image, goes
    if (g_idle && std::chrono::steady_clock::now() - g_idleSince > KEEP_IDLE)
      expired = std::move(g_idle);
    if (g_idle && g_idle->m_image == image)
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

    mounted.reset(new CUDFContext());
    ++g_volumes;
  }
  expired.reset();

  // Mounting reads the volume, which over a network takes long enough to hold up the mounts of
  // other images, so it is done without the lock.
  if (!mounted->Mount(image))
    return nullptr;
  mounted->m_image = image;
  mounted->m_keepIdle = !URIUtils::IsHD(image);

  std::unique_lock lock(g_mountLock);

  if (!g_accepting)
    return nullptr;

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
