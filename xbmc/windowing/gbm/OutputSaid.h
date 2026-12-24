/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HotplugRelink.h"
#include "LinkBpc.h"
#include "drm/DVBridgeLink.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

/*!
 * \brief Hades: what the output sends now, as its driver says it of the state it applied: the pixel format, the bits
 *        per component, the colorimetry, the range and the kind of signal, for SDR as for HDR
 *
 * The properties of the connector are what Kodi asked for. What came of it is said by the driver:
 *
 * - i915, xe and amdgpu with linux-9855 to 9857 of Hades, in debugfs, crtc-<index>/hades_output: a line made when it is
 *   read, "format=ycbcr422 bpc=12 colorimetry=bt2020 range=limited signal=pq avi=ycbcr422/limited". A CRTC that is off
 *   has none (ENODEV). Without that file, crtc-<index>/<driver>_current_bpc gives the bits alone (LinkBpc.h).
 * - nvidia-drm in its properties NV_OUTPUT_LINK (the format, and since nvidia-open-kernel-modules-9096 the colorimetry,
 *   the range and the signal) and NV_OUTPUT_BPC. An older module leaves those bits at 0: not said.
 *
 * What is not said stays empty, and nothing is made up for it. "avi" is the AVI InfoFrame where it says another format
 * than the link has: the Dolby Vision tunnel is RGB on the link, and Low-Latency tells the display YCbCr 4:2:2.
 *
 * The kernel takes the locks of the output to answer, so it is never asked on the thread that draws (CReader), and only
 * when the output is another one, while the player information is open, and for the lines of the log around a video
 * (CMoments).
 */
namespace KODI::WINDOWING::GBM::OUTPUT_SAID
{
struct Said
{
  DVBRIDGE::LINK::Format link; //!< the pixel format and the bits per component
  std::string colorimetry; //!< what the InfoFrame says: "default" (none), "bt709", "bt2020", "p3-d65"...
  std::string range; //!< "limited" or "full"
  std::string signal; //!< the names of hades.out.signal: "sdr", "hdrgamma", "pq", "hlg", "hdr10plus", "dv"
  std::string avi; //!< the AVI InfoFrame where it is not the link's own format: "ycbcr422/limited"

  bool Known() const { return !link.format.empty() || link.bpc; }
  bool operator==(const Said& other) const
  {
    return link.format == other.link.format && link.bpc == other.link.bpc && colorimetry == other.colorimetry &&
           range == other.range && signal == other.signal && avi == other.avi;
  }
};

//! The file of the CRTC of that index on that DRM device; empty for a driver that has none
inline std::string FileOf(std::string_view driver,
                          unsigned int minor,
                          unsigned int crtc,
                          const std::string& root = "/sys/kernel/debug")
{
  if (driver != "i915" && driver != "xe" && driver != "amdgpu")
    return {};
  return root + "/dri/" + std::to_string(minor) + "/crtc-" + std::to_string(crtc) + "/hades_output";
}

//! The line of hades_output; what it does not say, or says in words that are not known here, stays empty
inline Said Parse(std::string_view text)
{
  const auto among = [](std::string_view word, std::initializer_list<std::string_view> words)
  { return std::find(words.begin(), words.end(), word) != words.end() ? std::string(word) : std::string(); };
  Said said;
  std::string avi;
  text = text.substr(0, text.find('\n'));
  while (!text.empty())
  {
    const std::string_view pair = text.substr(0, text.find(' '));
    text.remove_prefix(std::min(text.size(), pair.size() + 1));
    const size_t equals = pair.find('=');
    if (equals == std::string_view::npos)
      continue;
    const std::string_view key = pair.substr(0, equals);
    const std::string_view value = pair.substr(equals + 1);
    if (key == "format")
      said.link.format = among(value, {"rgb", "ycbcr444", "ycbcr422", "ycbcr420"});
    else if (key == "bpc")
    {
      unsigned int bpc = 0;
      const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), bpc);
      if (error == std::errc{} && end == value.data() + value.size() && LINK_BPC::IsDepth(bpc))
        said.link.bpc = bpc;
    }
    else if (key == "colorimetry" && value.size() < 24 &&
             std::all_of(value.begin(), value.end(),
                         [](unsigned char c) { return std::islower(c) || std::isdigit(c) || c == '-'; }))
      said.colorimetry = value;
    else if (key == "range")
      said.range = among(value, {"limited", "full"});
    else if (key == "signal")
      said.signal = among(value, {"sdr", "hdrgamma", "pq", "hlg", "hdr10plus", "dv"});
    else if (key == "avi" && value.size() < 24)
      avi = value;
  }
  // (told apart only where the InfoFrame names a format, and another one)
  if (const std::string format = avi.substr(0, avi.find('/'));
      !said.link.format.empty() && format != said.link.format &&
      !among(format, {"rgb", "ycbcr444", "ycbcr422", "ycbcr420"}).empty())
    said.avi = avi;
  return said;
}

/*!
 * \brief What nvidia-drm says: NV_OUTPUT_LINK (bits 16-23 the format; 24-26 the colorimetry, 1 none, 2 BT.601,
 *        3 BT.709, 4 BT.2020; 27 limited range; 28-30 the signal, 1 to 6 in the order below; 0: not said) and
 *        NV_OUTPUT_BPC
 */
inline Said OfNvidia(std::optional<uint64_t> link, std::optional<uint64_t> bpc)
{
  static constexpr std::array<const char*, 4> FORMATS{"rgb", "ycbcr444", "ycbcr422", "ycbcr420"};
  static constexpr std::array<const char*, 8> COLORIMETRIES{"", "default", "bt601", "bt709", "bt2020", "", "", ""};
  static constexpr std::array<const char*, 8> SIGNALS{"", "sdr", "hdrgamma", "pq", "hlg", "hdr10plus", "dv", ""};
  Said said;
  const auto format = HOTPLUG_RELINK::FormatOf(link);
  if (!format)
    return said;
  said.link.format = FORMATS[static_cast<size_t>(*format)];
  if (bpc && LINK_BPC::IsDepth(static_cast<unsigned int>(std::min<uint64_t>(*bpc, 255))))
    said.link.bpc = static_cast<unsigned int>(*bpc);
  said.colorimetry = COLORIMETRIES[(*link >> 24) & 7];
  said.signal = SIGNALS[(*link >> 28) & 7];
  // (the range has one bit: a module that says none of this leaves it at 0, and that is not "full")
  if (!said.colorimetry.empty())
    said.range = (*link >> 27) & 1 ? "limited" : "full";
  return said;
}

//! What the file says now, or the bits alone of the one of LinkBpc.h where there is none; nothing where neither is read
inline Said Read(const std::string& file, const std::string& bpcFile)
{
  const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
  {
    Said said;
    said.link.bpc = LINK_BPC::Read(bpcFile);
    return said;
  }
  char text[256];
  ssize_t length;
  do
    length = ::read(fd, text, sizeof(text));
  while (length < 0 && errno == EINTR);
  ::close(fd);
  return length > 0 ? Parse({text, static_cast<size_t>(length)}) : Said{};
}

//! For the log: "ycbcr422, 12 bits, bt2020, limited range, pq"; what is not said is left out
inline std::string LogText(const Said& said)
{
  std::string text;
  const auto add = [&text](const std::string& word, const char* after = "")
  {
    if (!word.empty())
      text += (text.empty() ? "" : ", ") + word + after;
  };
  add(said.link.format);
  if (said.link.bpc)
    add(std::to_string(said.link.bpc), " bits");
  add(said.colorimetry, said.colorimetry == "default" ? " colorimetry" : "");
  add(said.range, " range");
  add(said.signal);
  if (!said.avi.empty())
    text += " (the display is told " + said.avi + ")";
  return text;
}

//! The code of the player information (hades.out.pixelformat): "rgb", "444", "422", "420", or empty
inline std::string PixelFormat(const Said& said)
{
  return said.link.format == "rgb" ? "rgb" : said.link.format.empty() ? "" : said.link.format.substr(5);
}

//! The colorimetry in the words of the page; byMode: those for a colorimetry that the InfoFrame does not name
inline std::string ColorimetryName(const std::string& colorimetry, const std::string& byMode)
{
  static constexpr std::array<std::pair<std::string_view, const char*>, 6> NAMES{
      {{"bt601", "BT.601"}, {"bt709", "BT.709"}, {"bt2020", "BT.2020"}, {"bt2020c", "BT.2020 CL"},
       {"p3-d65", "P3-D65"}, {"p3-dci", "P3-DCI"}}};
  if (colorimetry == "default")
    return byMode;
  for (const auto& [code, name] : NAMES)
    if (colorimetry == code)
      return name;
  return colorimetry;
}

//! The kind of signal in the words of the page; empty for one that is not known
inline std::string SignalName(std::string_view signal)
{
  return signal == "sdr"         ? "SDR"
         : signal == "hdrgamma"  ? "HDR (gamma)"
         : signal == "pq"        ? "HDR10"
         : signal == "hlg"       ? "HLG"
         : signal == "hdr10plus" ? "HDR10+"
         : signal == "dv"        ? "Dolby Vision"
                                 : "";
}

//! What the output was asked for, or what the driver answered that it would send; what is empty is not compared
struct Asked
{
  std::string signal; //!< hades.out.signal
  std::string colorspace; //!< the name of the value of the connector's "Colorspace"
  DVBRIDGE::LINK::Format link; //!< of an HDR output, what the driver answered for it (DVBRIDGE_LINK_FORMAT)
};

struct Difference
{
  std::string said, asked; //!< in the words of the page: "SDR, BT.709", "HDR10, BT.2020"
  bool signal = false; //!< the kind of signal is one of what differs
};

//! What the output sends that is not what it was asked for, each side with the parts that differ alone
inline std::optional<Difference> Compare(const Said& said, const Asked& asked, const std::string& byMode)
{
  Difference difference;
  const auto differs = [&difference](const std::string& is, const std::string& was)
  {
    difference.said += (difference.said.empty() ? "" : ", ") + is;
    difference.asked += (difference.asked.empty() ? "" : ", ") + was;
  };
  if (!said.signal.empty() && !SignalName(asked.signal).empty() && said.signal != asked.signal)
  {
    difference.signal = true;
    differs(SignalName(said.signal), SignalName(asked.signal));
  }
  // The gamut alone: which of the two BT.2020 of the property was asked for goes with the pixel format, which is the
  // driver's; and "Default" leaves the choice between BT.601 and BT.709 to the driver
  const std::string gamut = said.colorimetry.starts_with("bt2020") ? "bt2020"
                            : said.colorimetry.starts_with("p3-")  ? "p3-d65"
                                                                   : "default";
  const std::string wanted = asked.colorspace.starts_with("BT2020_")     ? "bt2020"
                             : asked.colorspace.starts_with("DCI-P3_RGB") ? "p3-d65"
                             : asked.colorspace == "Default"             ? "default"
                                                                         : "";
  if (!said.colorimetry.empty() && !wanted.empty() && gamut != wanted)
    differs(ColorimetryName(said.colorimetry, byMode), ColorimetryName(wanted, byMode));
  // (the link only where that is all: the row of the depth says it anyway)
  if (difference.said.empty() && said.link.Known() && asked.link.Known() &&
      (said.link.format != asked.link.format || said.link.bpc != asked.link.bpc))
  {
    const auto name = [](const DVBRIDGE::LINK::Format& link)
    { return std::to_string(link.bpc) + " bits, " + DVBRIDGE::LINK::DisplayName(link.format); };
    differs(name(said.link), name(asked.link));
  }
  if (difference.said.empty())
    return std::nullopt;
  return difference;
}

//! A difference is told only once it has stayed the same for this long: a change of the output is a few frames in which
//! what was asked for and what is sent are of two states
constexpr std::chrono::seconds HOLD{2};

class CHold
{
public:
  //! \return whether this text, the last ones asked included, has been the same for HOLD; never for an empty one
  bool Holds(const std::string& text, std::chrono::steady_clock::time_point now)
  {
    if (text != m_text)
    {
      m_text = text;
      m_since = now;
    }
    return !text.empty() && now - m_since >= HOLD;
  }

private:
  std::string m_text;
  std::chrono::steady_clock::time_point m_since{};
};

/*!
 * \brief The output in use, read on another thread
 *
 * What was read of an output is never given for another one: a change of mode, of depth or of the HDR signalling is
 * another output, and a reading that such a change overtook is thrown away.
 */
class CReader
{
public:
  using Task = std::function<Said()>; //!< reads it, on that other thread

  //! \param run runs a task on another thread, some time later (the job manager)
  explicit CReader(std::function<void(std::function<void()>)> run) : m_run(std::move(run)) {}

  /*!
   * \brief What this output sends, as far as it is known; one thread asks
   * \param output everything that it depends on, in one string
   * \param prepare makes the task, on the thread that asks, and only when one is to run; an empty one: the driver says
   *        nothing, and it is not asked again for this output
   * \param again read it again although it is known (the page is open)
   */
  Said Of(const std::string& output, const std::function<Task()>& prepare, bool again)
  {
    std::unique_lock lock(m_state->lock);
    if (output != m_output)
    {
      m_output = output;
      m_state->change++;
      m_state->read = false;
      m_state->said = {};
    }
    const Said said = m_state->said;
    if (m_state->reading || (m_state->read && !again))
      return said;
    Task task = prepare();
    if (!task)
    {
      m_state->read = true;
      return said;
    }
    m_state->reading = true;
    const unsigned int change = m_state->change;
    lock.unlock();
    // (the state is shared: the task may end after the one who asked is gone)
    m_run(
        [state = m_state, task = std::move(task), change]
        {
          Said now = task();
          std::unique_lock stateLock(state->lock);
          state->reading = false;
          if (change != state->change)
            return;
          state->read = true;
          state->said = std::move(now);
        });
    return said;
  }

private:
  struct State
  {
    std::mutex lock;
    unsigned int change = 0; //!< counts the outputs: a reading belongs to one of them
    bool reading = false;
    bool read = false;
    Said said;
  };
  std::function<void(std::function<void()>)> m_run;
  std::shared_ptr<State> m_state = std::make_shared<State>();
  std::string m_output;
};

//! When a line of the log says what the output sends
enum class Moment
{
  NONE,
  BEFORE, //!< a video begins: what was sent in the menus
  START, //!< its output has settled
  AFTER_1S, //!< a second in the menus after it
  AFTER_5S, //!< five seconds
};

//! The moments around each video; looked at twice a second, and one at most each time
class CMoments
{
public:
  /*!
   * \param video the one that plays; nullopt: none
   * \param settled what it goes out as has settled (the playback summary is ready)
   */
  Moment Look(std::optional<unsigned int> video, bool settled, std::chrono::steady_clock::time_point now)
  {
    if (video != m_video)
    {
      const bool fromMenus = !m_video;
      if (!video)
      {
        m_ended = now;
        m_next = Moment::AFTER_1S;
      }
      else
        m_next = Moment::START;
      m_last = video ? video : m_video;
      m_video = video;
      // (the next one of a playlist: there were no menus before it)
      return video && fromMenus ? Moment::BEFORE : Moment::NONE;
    }
    if (m_next == Moment::START ? settled
                                : m_next != Moment::NONE &&
                                      now - m_ended >= std::chrono::seconds(m_next == Moment::AFTER_1S ? 1 : 5))
      return std::exchange(m_next, m_next == Moment::AFTER_1S ? Moment::AFTER_5S : Moment::NONE);
    return Moment::NONE;
  }
  //! The video that the last moment is of
  unsigned int Video() const { return m_last.value_or(0); }

private:
  std::optional<unsigned int> m_video;
  std::optional<unsigned int> m_last;
  Moment m_next = Moment::NONE;
  std::chrono::steady_clock::time_point m_ended{};
};

struct Line
{
  std::string text; //!< empty: nothing is said
  bool warning = false;
};

/*!
 * \brief The line of a moment
 * \param asked what Kodi asks for now, in the names of hades.out.signal
 * \param sdrMenus the menus are SDR: an output that still sends something else five seconds after a video is told as a
 *        warning, whoever left it so
 */
inline Line LineOf(Moment moment, unsigned int video, const Said& said, const std::string& asked, bool sdrMenus)
{
  if (moment == Moment::NONE || !said.Known())
    return {};
  const std::string text = LogText(said) + (asked.empty() ? "" : "; Kodi asks for " + asked);
  const std::string of = " video " + std::to_string(video) + ": ";
  if (moment == Moment::BEFORE)
    return {"Output before" + of + text};
  if (moment == Moment::START)
    return {"Output at the start of" + of + text};
  if (moment == Moment::AFTER_1S)
    return {"Output 1 s after" + of + text};
  const bool stayed = sdrMenus && !said.signal.empty() && said.signal != "sdr";
  const std::string still = stayed ? "still " + SignalName(said.signal) + " with the menus in SDR: " : "";
  return {"Output 5 s after" + of + still + text, stayed};
}
} // namespace KODI::WINDOWING::GBM::OUTPUT_SAID
