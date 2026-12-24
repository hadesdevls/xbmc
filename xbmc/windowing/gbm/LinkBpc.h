/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cerrno>
#include <charconv>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

/*!
 * \brief Hades: the bits per color component that amdgpu, i915 and xe send now, for the player
 *        information
 *
 * "max bpc" of the connector is only a limit: the driver takes the most that the display, the mode
 * and the link carry up to it. What it took is in the state of the CRTC, and both display codes say
 * it in debugfs, for SDR as for HDR, also for a mode that another program left:
 * crtc-<index>/amdgpu_current_bpc (stream->timing.display_color_depth) and
 * crtc-<index>/i915_current_bpc (pipe_bpp / 3; xe uses the display code of i915). It is the state
 * that the last commit left, not the answer to a TEST_ONLY question (DVBRIDGE_LINK_FORMAT, which
 * i915 and amdgpu give for HDR alone, with its format).
 *
 * With the kernel locked down, debugfs opens only files that nobody can write
 * (debugfs_locked_down()): that of i915 is one, and that of amdgpu with linux-9904 of Hades. Where
 * it cannot be read, nothing is known, and the page says the limit, as before.
 *
 * The kernel takes the lock of the CRTC for the answer, and amdgpu that of the mode configuration
 * too, which is held while the EDID of a display is read: so it is never read on the thread that
 * draws (CReader).
 */
namespace KODI::WINDOWING::GBM::LINK_BPC
{
//! The file of the CRTC of that index on that DRM device; empty for a driver that has none
inline std::string FileOf(std::string_view driver,
                          unsigned int minor,
                          unsigned int crtc,
                          const std::string& root = "/sys/kernel/debug")
{
  const char* const name = driver == "amdgpu"                      ? "amdgpu_current_bpc"
                           : driver == "i915" || driver == "xe" ? "i915_current_bpc"
                                                                 : nullptr;
  if (!name)
    return {};
  return root + "/dri/" + std::to_string(minor) + "/crtc-" + std::to_string(crtc) + "/" + name;
}

//! "Current: 8" and the end of its line: the depth; 0 for anything else, and for a number that is
//! none of the depths of a link (6, 8, 10, 12, 16: a CRTC that is off says 0)
inline unsigned int Parse(std::string_view text)
{
  constexpr std::string_view LABEL{"Current: "};
  if (text.substr(0, LABEL.size()) != LABEL)
    return 0;
  text.remove_prefix(LABEL.size());
  unsigned int bpc = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), bpc);
  if (error != std::errc{} || (end != text.data() + text.size() && *end != '\n'))
    return 0;
  return bpc == 6 || bpc == 8 || bpc == 10 || bpc == 12 || bpc == 16 ? bpc : 0;
}

//! What the file says now; 0 where it cannot be read
inline unsigned int Read(const std::string& file)
{
  const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  char text[64];
  ssize_t length;
  do
    length = ::read(fd, text, sizeof(text));
  while (length < 0 && errno == EINTR);
  ::close(fd);
  return length > 0 ? Parse({text, static_cast<size_t>(length)}) : 0;
}

/*!
 * \brief The depth of the output in use, read on another thread
 *
 * What was read of an output is never given for another one: a change of mode, of depth or of the
 * HDR signalling is another output, and a reading that such a change overtook is thrown away.
 */
class CReader
{
public:
  //! \param run runs a task on another thread, some time later (the job manager)
  explicit CReader(std::function<void(std::function<void()>)> run) : m_run(std::move(run)) {}

  /*!
   * \brief The depth of this output, as far as it is known; one thread asks
   * \param output everything that the depth depends on, in one string
   * \param file see FileOf(); empty: not known, and nothing is read
   * \param again read it again although it is known (the page is open)
   * \return 0: not known, or not yet
   */
  unsigned int Of(const std::string& output, const std::string& file, bool again)
  {
    std::unique_lock lock(m_state->lock);
    if (output != m_output)
    {
      m_output = output;
      m_state->change++;
      m_state->read = false;
      m_state->bpc = 0;
    }
    const unsigned int bpc = m_state->bpc;
    if (file.empty() || m_state->reading || (m_state->read && !again))
      return bpc;
    m_state->reading = true;
    const unsigned int change = m_state->change;
    lock.unlock();
    // (the state is shared: the task may end after the one who asked is gone)
    m_run(
        [state = m_state, file, change]
        {
          const unsigned int said = Read(file);
          std::unique_lock stateLock(state->lock);
          state->reading = false;
          if (change != state->change)
            return;
          state->read = true;
          state->bpc = said;
        });
    return bpc;
  }

private:
  struct State
  {
    std::mutex lock;
    unsigned int change = 0; //!< counts the outputs: a reading belongs to one of them
    bool reading = false;
    bool read = false;
    unsigned int bpc = 0;
  };
  std::function<void(std::function<void()>)> m_run;
  std::shared_ptr<State> m_state = std::make_shared<State>();
  std::string m_output;
};
} // namespace KODI::WINDOWING::GBM::LINK_BPC
