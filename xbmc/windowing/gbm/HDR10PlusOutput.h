/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief HDR10+ out of the window system: the dynamic metadata of each frame, in the commit that
 *        flips that frame (CWinSystemGbm::SetHDR10Plus())
 *
 * One path for every driver. A driver that can send the HDR10+ vendor-specific InfoFrame next to
 * the HDR one, and change it with a flip and never with a change of mode, gives its connectors
 * HDR10PLUS_VSIF: a blob of the 27 bytes of its payload (KODI::UTILS::HDR10PLUS), 0 for none.
 * The Hades patches give it: nvidia-open-kernel-modules-9020 (Turing, Ampere and Ada over HDMI,
 * Ada over DisplayPort, T239 and Blackwell over both), and linux-9952 (the property, in DRM) with
 * linux-9953 (amdgpu, DCN: HDMI and DisplayPort), linux-9954 (i915 and xe: HDMI, where no HDMI
 * VIC or 3D is signalled, so not at 2160p24, 25 or 30) and linux-9867 (i915 and xe: DisplayPort, in
 * any mode, only on request: OnRequest()). A driver refuses, in the commit, what it cannot send.
 *
 * The payload of a frame goes out only while the HDR of its video is signalled as PQ (HDR10:
 * HDR10+ is HDR10 and its metadata), the display declares HDR10+ (its HDR10+ vendor-specific
 * video data block, of any application version: Hades reads one of version 0 too) with an
 * application version that takes the payload's (VersionFits()), and the connector has
 * HDR10PLUS_VSIF. Otherwise, and for a frame without HDR10+ metadata, what was queued is taken
 * away: the output is plain HDR10, exactly as without this. The decoder gives a picture without metadata of its
 * own the InfoFrame of the last one that had it, over fewer than 12 in a row
 * (KODI::UTILS::HDR10PLUS::CGap). The HDR InfoFrame is never touched here.
 *
 * A driver that does not take it: the commits that carried it fall back to the request before
 * (CDRMAtomic), so what the kernel keeps for HDR10PLUS_VSIF (the values that accepted commits
 * set: CDRMObject::GetPropertyValue()) is never one that was queued. After REFUSED_AFTER commits
 * like that HDR10+ stops for the video, and the output is HDR10. A new video tries again
 * (NewVideo()). Where the driver refused the test of a request with a payload, its error is kept
 * (TestFailed()) for the log to say so: the driver says why in the kernel log (the Hades patches
 * of NVIDIA: "Hades: HDR10+ refused on head N: ...").
 *
 * A payload is not queued in a request that changes the HDR signalling or the mode (Output::alone),
 * but in the one that sets the mode and the HDR signalling of the video together, with its first
 * frame (Output::withMode: the commit that ends the hold of the change of mode, CModeChangeHold).
 * i915 sends HDR10+ at 2160p24, 25 and 30 only where the commit of the mode carries it: it signals
 * the mode with its CTA VIC then (linux-9954). A test that fails with a payload is made again
 * without it (Without()), so that a refusal takes nothing else of the request with it.
 *
 * Only what is decided is here, with nothing of DRM in it, so that a test can run it.
 */
class CHDR10PlusOutput
{
public:
  static constexpr const char* PROPERTY = "HDR10PLUS_VSIF";
  static constexpr std::size_t PAYLOAD_SIZE = 27;
  using Payload = std::array<uint8_t, PAYLOAD_SIZE>;
  //! Commits whose HDR10PLUS_VSIF in the kernel is none of the values queued, before the driver
  //! is taken as refusing it
  static constexpr unsigned int REFUSED_AFTER = 8;

  enum class Step
  {
    NOTHING, //!< the request carries what it needs already
    SEND, //!< queue the payload of this frame
    CLEAR, //!< queue 0: no HDR10+ InfoFrame
  };

  struct Output
  {
    bool pq = false; //!< the HDR of the video is signalled, as PQ
    bool display = false; //!< the display declares HDR10+ (a block of any application version)
    //! Hades: the application version of the display's block, -1 without one (VersionFits())
    int receiverVersion = -1;
    bool driver = false; //!< the connector has HDR10PLUS_VSIF, and sends it (OnRequest())
    //! the request of the frame carries no change of the HDR signalling and no modeset. A payload
    //! is never queued with one: a driver that refuses it would take the HDR10 or the mode of the
    //! video with it (CDRMAtomic falls back to the request before). The next frame sends it.
    bool alone = true;
    //! the request is the one that a hold of the change of mode of the video releases, with the
    //! mode, the HDR signalling and this frame (WithMode()): the payload goes with them (a test that
    //! fails with it is made again without it, Without())
    bool withMode = false;
  };

  /*!
   * \brief Hades (since 3.0): the connector, of the type that DRM names it by, sends HDR10+ only
   *        where the person asked for it and saw it on the display in use: DisplayPort of i915 and
   *        xe, where the display is mostly behind a DisplayPort to HDMI converter (an adapter, a
   *        USB-C hub, the chip of a mini PC), and what the converter makes of the packet nobody can
   *        tell from here. The other connectors send it by themselves, as they did.
   */
  static bool OnRequest(std::string_view driver, std::string_view connectorType)
  {
    return (driver == "i915" || driver == "xe") && !connectorType.starts_with("HDMI");
  }

  //! Hades: the application version of a payload (PB4, bits 7 and 6)
  static int PayloadVersion(const Payload& payload) { return payload[3] >> 6; }

  /*!
   * \brief Hades: whether a payload goes out to a display whose block declares receiverVersion
   *        (-1: none): only of a version not above that one, and not above 1, the highest that
   *        Kodi codes (KODI::UTILS::HDR10PLUS::MakeVsif()). Metadata of version 1 do not go to a
   *        display of version 0: in version 1 the places of 5 and 10 % of the distribution are not
   *        what a display of version 0 reads there (percentiles), and a payload is never given
   *        another version than its own. The display then gets HDR10, as Amlogic does it
   *        ("HDR10+ not supported, treat as hdr10", for any display that is not of version 1).
   *        Metadata of version 0 go to a display of version 1 as they are.
   */
  static bool VersionFits(const Payload& payload, int receiverVersion)
  {
    return receiverVersion >= 0 && PayloadVersion(payload) <= std::min(receiverVersion, 1);
  }

  /*!
   * \brief Hades: why the HDR10+ metadata of a video do not go out, for the player information, in the
   *        order in which it matters to the person: "display" (it declares no HDR10+), "driver" (the
   *        connector has no HDR10PLUS_VSIF, or its driver refused it), "displayport" (it is sent there
   *        only on request, and that is off: OnRequest()), "layout" (not next to a 3D layout:
   *        STEREO::RefusesVendorInfoFrames()), "version" (of a version that the display does not
   *        take: VersionFits()); "" where nothing keeps them, also while the first is on its way
   * \param property the connector has HDR10PLUS_VSIF
   * \param sends ... and sends it (as Output::driver)
   * \param version the application version of the metadata of the video
   */
  static constexpr const char* NotSentWhy(bool declares,
                                          bool property,
                                          bool refused,
                                          bool sends,
                                          bool layout,
                                          int version,
                                          int receiverVersion)
  {
    if (!declares)
      return "display";
    if (!property || refused)
      return "driver";
    if (!sends)
      return "displayport";
    if (layout)
      return "layout";
    return version > std::min(receiverVersion, 1) ? "version" : "";
  }

  //! What to queue for a frame (payload: its HDR10+ metadata, nothing without)
  Step Next(const Output& output, const std::optional<Payload>& payload) const
  {
    const bool on = output.pq && output.display && output.driver && !m_refused;
    if (on && payload && VersionFits(*payload, output.receiverVersion))
    {
      if (m_queued == payload && !m_retry)
        return Step::NOTHING;
      if (output.alone || output.withMode)
        return Step::SEND;
    }
    // A different picture cannot use the previous packet while a mode change holds its own.
    return m_queued || m_retry ? Step::CLEAR : Step::NOTHING;
  }

  /*!
   * \brief A test of a request failed whose HDR10PLUS_VSIF is inRequest: the value to put there
   *        instead, so that the request is tested again without the InfoFrame (0: the frame goes
   *        out as HDR10), or nothing when the request sends none. CDRMAtomic then falls back to
   *        the request before only for what remains; the refusal counts here (Committed()).
   */
  static std::optional<uint64_t> Without(std::optional<uint64_t> inRequest)
  {
    if (!inRequest || *inRequest == 0)
      return std::nullopt;
    return 0;
  }

  //! value was queued for HDR10PLUS_VSIF (a blob id, 0 for none), for payload (nothing for none)
  void Queued(uint64_t value, const std::optional<Payload>& payload)
  {
    m_retry = false;
    m_queued = payload;
    m_recent[m_next] = value;
    m_recentPayloads[m_next] = payload;
    m_next = (m_next + 1) % m_recent.size();
    m_pending = true;
  }

  /*!
   * \brief Hades: the payload that the display is sent, for the player information: the one queued
   *        last with the value that the kernel keeps for HDR10PLUS_VSIF (after the last commit
   *        that it took: CDRMObject::GetPropertyValue()); nothing for 0, or for a value that was
   *        not queued here. (The newest first: a blob id can come back once its blob is gone.)
   */
  std::optional<Payload> Sent(std::optional<uint64_t> kernel) const
  {
    if (!kernel || *kernel == 0)
      return std::nullopt;
    for (std::size_t i = 1; i <= m_recent.size(); ++i)
    {
      const std::size_t at = (m_next + m_recent.size() - i) % m_recent.size();
      if (m_recent[at] == *kernel)
        return m_recentPayloads[at];
    }
    return std::nullopt;
  }

  //! A commit was made; kernel is HDR10PLUS_VSIF as the kernel keeps it after it. True when this
  //! commit makes the driver taken as refusing HDR10+ (once).
  bool Committed(std::optional<uint64_t> kernel)
  {
    if (!m_pending)
      return false;
    // A recent id proves that the driver can take a packet, not that it took this one.
    // Resend only after a commit, including a clear that did not reach the connector.
    m_retry = !kernel || *kernel != m_recent[(m_next + m_recent.size() - 1) % m_recent.size()];
    if (!m_queued)
    {
      // A clear that failed says nothing about support for the next video's packets.
      // Try it on an existing flip, even when only the menus are drawn after a stop.
      m_pending = false;
      if (!m_retry)
        m_unseen = 0;
      return false;
    }
    if (m_refused)
      return false;
    for (uint64_t value : m_recent)
    {
      if (kernel && value == *kernel && (value != 0 || !m_queued))
      {
        m_pending = false;
        m_unseen = 0;
        return false;
      }
    }
    if (++m_unseen < REFUSED_AFTER)
      return false;
    m_refused = true;
    return true;
  }

  //! The test of a request that carried a payload of this video failed with error (an errno), and
  //! the request was tested again without it (CDRMAtomic::TakeHDR10PlusTestError())
  void TestFailed(int error)
  {
    if (error != 0)
      m_testError = error;
  }

  //! The error of the last test of this video that the driver refused with a payload (0: none
  //! was refused): a refusal with one is the driver's, in the test of the commit, and not a value
  //! taken and then dropped
  int TestError() const { return m_testError; }

  //! A new video, or the end of one: nothing is queued from here, and a driver that refused gets
  //! another try
  void NewVideo()
  {
    m_retry = false;
    m_queued.reset();
    m_recent.fill(UINT64_MAX);
    m_recentPayloads.fill(std::nullopt);
    m_pending = false;
    m_unseen = 0;
    m_refused = false;
    m_testError = 0;
    m_modeCommitSeen = false;
    m_modeCommitCarried = false;
  }

  bool Refused() const { return m_refused; }

  //! A hold of a change of mode ended (CModeChangeHold, CWinSystemGbm::TellModeHoldEnd()):
  //! released is true when it was the hold of the mode of a video that opens and its output came
  //! (End::CONFIGURED), so the next commit carries the mode, the HDR signalling and the first frame
  void HeldModeReleased(bool released) { m_heldMode = released; }

  //! A commit was made (CWinSystemGbm::FlipPage()): the one a hold released went out with it
  //! (Hades: with or without a payload queued, ModeCommitWithout())
  void HeldModeCommitted()
  {
    if (m_heldMode)
    {
      m_modeCommitSeen = true;
      m_modeCommitCarried = m_queued.has_value();
    }
    m_heldMode = false;
  }

  /*!
   * \brief Hades: no commit of the mode of this video carried an HDR10+ payload: the one the hold
   *        released went without, or the video made no change of mode. Where the driver signals
   *        the mode otherwise with HDR10+ (i915 at 2160p24, 25 and 30:
   *        CDVPlusModeStart::NeededFor()), that is the likely reason why it refuses every commit
   *        with HDR10+: the log of the refusal says so.
   */
  bool ModeCommitWithout() const { return !(m_modeCommitSeen && m_modeCommitCarried); }
  //! ... a commit of the mode of this video went out (with or without a payload)
  bool ModeCommitSeen() const { return m_modeCommitSeen; }

  /*!
   * \brief Output::withMode of a frame: the request is the one the hold released (HeldModeReleased()),
   *        with the modeset still pending and the HDR metadata of the video in it (hdrMetadata: the
   *        value of HDR_OUTPUT_METADATA in the request). Not any other commit with a modeset that
   *        turns HDR on: where the change of mode was not held, the payload comes a commit later,
   *        alone, as before.
   */
  bool WithMode(bool modesetPending, std::optional<uint64_t> hdrMetadata) const
  {
    return m_heldMode && modesetPending && hdrMetadata.value_or(0) != 0;
  }

  /*!
   * \brief A value of HDR10PLUS_VSIF that a previous session left on the connector (Kodi killed
   *        or crashed while it sent HDR10+) is staged as 0 for the first commit of this one: the
   *        driver would otherwise send that InfoFrame with every frame, over SDR and HDR10 too,
   *        and the Dolby Vision tunnel is refused while it is set. True when there was one.
   */
  template<typename Drm, typename Connector>
  static bool ClearLeftover(Drm& drm, Connector& connector)
  {
    if (!connector.SupportsProperty(PROPERTY) ||
        connector.GetPropertyValue(PROPERTY).value_or(0) == 0)
      return false;
    return drm.AddProperty(&connector, PROPERTY, 0);
  }
  //! A transactional flip can be retried without its fence. Carry the same blob
  //! (including a clear) with the same frame. Nothing to requeue for an unchanged scene.
  std::optional<uint64_t> PendingValue() const
  {
    if (!m_pending)
      return std::nullopt;
    return m_recent[(m_next + m_recent.size() - 1) % m_recent.size()];
  }

  //! A rejected flip discarded the request. Its packet was never submitted.
  //! A refusal of the entire frame is not a refusal of HDR10+ by the display.
  void Discarded()
  {
    if (m_pending)
    {
      m_pending = false;
      m_retry = true;
    }
  }
  bool RetryNeeded() const { return m_retry; }
  bool Active() const { return m_queued.has_value(); }
  bool NeedsClear() const { return !m_queued && m_retry; }
  void ClearFailed() { m_retry = true; }

private:
  std::optional<Payload> m_queued;
  std::array<uint64_t, 4> m_recent{UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
  std::array<std::optional<Payload>, 4> m_recentPayloads{}; //!< Hades: the payload of each (Sent())
  std::size_t m_next = 0;
  bool m_pending = false;
  bool m_retry = false;
  unsigned int m_unseen = 0;
  bool m_refused = false;
  int m_testError = 0;
  bool m_heldMode = false;
  bool m_modeCommitSeen = false; //!< Hades: see ModeCommitWithout()
  bool m_modeCommitCarried = false;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
