/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "drm/DRMModesetRetry.h"
#include "utils/DisplayInfo.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief The HDR signalling of the output, as CWinSystemGbm::SetHDR() asks for it
 *
 * Kodi took the EOTF of a picture as the one of the output before it looked at whether the
 * display declares it, released the blob of the metadata only where it made a new one, and did
 * not look at whether the property was added to the request. So GetEotf() said HLG for an HLG
 * video on a display that declares PQ only, with nothing sent: its PGS subtitles were not
 * converted to sRGB (ShouldConvertPQPaletteToSRGB()), a capture was tagged HLG, and the depth of
 * an HDR output was asked of an SDR one. The same with a display whose EDID, read again when a
 * video starts, no longer declares HDR, and with a blob that the driver did not make. And
 * SetHDR() said that HDR goes out for metadata that was not queued.
 *
 * Here the state (the EOTF that GetEotf() says, the blob of the metadata, the value that a
 * modeset queues again) changes only with what the request carries:
 * - the metadata of a picture is made and queued where the connector and the display take its
 *   EOTF; then, and only then, the state is the picture's;
 * - otherwise the output signals no HDR for it: metadata of another picture that is still
 *   queued is taken away (where none is, nothing is queued: no modeset that changes nothing);
 * - where not even that can be queued, the state stays as it was, since it is what the kernel
 *   still has, and the blob stays alive while its id may be queued again.
 * Whether a commit that carries the request is then accepted is not known here: a commit that the
 * driver refuses, or whose test it refuses (the frame then goes out with the request before it:
 * CDRMAtomic), leaves the output as it was. So the state before a change is kept (Before), with
 * its blob, until the request that carries the change is finished; then the state is what the
 * kernel has (Settle()): the change, or the state before it again.
 *
 * Nothing of DRM is here: a test runs it on the host, with doubles of the request and the blob.
 */
class CHDRSignal
{
public:
  //! Why the output signals HDR for a picture, or does not
  enum class Reason
  {
    SENT, //!< its metadata is queued: the output signals its EOTF
    NOT_HDR, //!< no picture, or one that is neither PQ nor HLG
    NO_PROPERTY, //!< the connector has no HDR_OUTPUT_METADATA
    NO_DISPLAY_INFO, //!< no EDID of the display could be read
    NO_STATIC_HDR, //!< the display declares no HDR static metadata (type 1)
    NO_EOTF, //!< ... or not the EOTF of the picture (HLG on a display that declares PQ only)
    NO_BLOB, //!< the driver did not make the blob of the metadata
    NOT_QUEUED, //!< the property could not be added to the request
  };

  //! What the connector and the display take, as read for the picture
  struct Display
  {
    bool property = false; //!< the connector has HDR_OUTPUT_METADATA
    bool info = false; //!< display information from an EDID
    bool staticHdr = false; //!< ... that declares HDR static metadata, type 1
    bool eotf = false; //!< ... with the EOTF of the picture
  };

  //! What a request did
  struct Outcome
  {
    Reason reason = Reason::NOT_HDR;
    bool cleared = false; //!< metadata of another picture was taken away
    bool kept = false; //!< ... or could not be: the state stays the one before
    bool Sent() const { return reason == Reason::SENT; }
  };

  /*!
   * \brief The state before changes that are not known to have gone out yet: what GetEotf() said,
   *        the blob (alive: the kernel may still have its id, and a modeset queues it again), the
   *        value queued, and the generation of the request that carries the changes
   *        (CDRMAtomic::RequestGeneration())
   */
  template<typename Blob>
  struct Before
  {
    UTILS::Eotf eotf = UTILS::Eotf::TRADITIONAL_SDR;
    Blob blob;
    std::optional<uint64_t> queued;
    uint64_t request = 0;
  };

  //! What Settle() found
  enum class Settled
  {
    NOTHING, //!< no change waits, or its request is not finished yet
    TAKEN, //!< the kernel has the change (or could not be asked: taken as made)
    REFUSED, //!< the kernel has the state before it: the commit did not carry it
    OTHER, //!< the kernel has neither: the state is what it has
  };

  //! Whether the output can be asked for the HDR of a picture: SENT where it can
  static Reason Admit(const Display& display)
  {
    if (!display.property)
      return Reason::NO_PROPERTY;
    if (!display.info)
      return Reason::NO_DISPLAY_INFO;
    if (!display.staticHdr)
      return Reason::NO_STATIC_HDR;
    if (!display.eotf)
      return Reason::NO_EOTF;
    return Reason::SENT;
  }

  /*!
   * \brief Asks the output for the HDR signalling of a picture, or for none
   * \param eotf, blob, queued the state: what GetEotf() says, the blob of the metadata queued, and
   *        the value queued last for HDR_OUTPUT_METADATA (what a modeset queues again)
   * \param want the EOTF of the picture, PQ or HLG; nothing for no picture or one of no HDR
   * \param display what the connector and the display take (only the property, without want)
   * \param always without want, no HDR metadata is queued even where none is known to be: no
   *        picture (Kodi's start, the end of a video)
   * \param out the request. Make() makes the blob of the picture's metadata (an invalid one when
   *        the driver does not); Queue(value) adds HDR_OUTPUT_METADATA = value to it, false when
   *        it was not; Modeset() makes its commit a modeset; Along() queues what goes with HDR
   *        metadata of a picture.
   * \param before where the state before a change that is queued is kept until Settle(), and
   *        request the generation of the request that it goes in (none: the state changes for good)
   */
  template<typename Blob, typename Out>
  static Outcome Request(UTILS::Eotf& eotf,
                         Blob& blob,
                         std::optional<uint64_t>& queued,
                         std::optional<UTILS::Eotf> want,
                         const Display& display,
                         bool always,
                         Out& out,
                         std::optional<Before<Blob>>* before = nullptr,
                         uint64_t request = 0)
  {
    Outcome outcome;
    if (want)
    {
      outcome.reason = Admit(display);
      if (outcome.reason == Reason::SENT)
      {
        // The blob before stays until this one is queued: its id is still the one to queue
        // again if this one is not
        Blob made = out.Make();
        if (!made.IsValid())
          outcome.reason = Reason::NO_BLOB;
        else if (!out.Queue(made.Get()))
          outcome.reason = Reason::NOT_QUEUED;
        else
        {
          out.Along();
          out.Modeset();
          Remember(eotf, blob, queued, before, request);
          queued = made.Get();
          blob = std::move(made);
          eotf = *want;
          return outcome;
        }
      }
    }

    // No HDR for this picture. A connector without the property signals none.
    if (!display.property)
    {
      eotf = UTILS::Eotf::TRADITIONAL_SDR;
      return outcome;
    }
    const bool signalled = queued && *queued != 0;
    if (!always && !signalled)
    {
      eotf = UTILS::Eotf::TRADITIONAL_SDR;
      return outcome;
    }
    if (!out.Queue(0))
    {
      // What was queued is what the kernel keeps
      outcome.kept = signalled;
      if (!signalled)
        eotf = UTILS::Eotf::TRADITIONAL_SDR;
      return outcome;
    }
    out.Modeset();
    Remember(eotf, blob, queued, before, request);
    queued = 0;
    blob.Reset();
    eotf = UTILS::Eotf::TRADITIONAL_SDR;
    outcome.cleared = signalled;
    return outcome;
  }

  //! Hades: what is known of the output for the HDR InfoFrame that says SDR (SdrSignal())
  struct SdrFacts
  {
    bool hdrDisplay = false; //!< the settings have an HDR display (Use HDR display capabilities)
    bool driverTells = false; //!< the driver tells the display SDR itself at the end of HDR (NVKMS)
  };

  /*!
   * \brief Hades: the display told SDR by an HDR InfoFrame of the EOTF of SDR while an SDR picture
   *        goes out in BT.2020, or no longer (CWinSystemGbm::SetSdrSignal() says why)
   * \param on an SDR picture goes out in BT.2020 now; false: it goes out no more
   * \param eotf, blob, queued the state, as for Request()
   * \param id the id of that HDR_OUTPUT_METADATA while it may be queued or kept by the kernel; 0
   *        once something else has the property for good (SdrSignalSettled())
   * \param display what the connector and the display take, as Request() reads it, for the EOTF of
   *        SDR (TRADITIONAL_SDR): its HDR static metadata of type 1 and that EOTF
   * \param out the request, as for Request(); its Make() makes the blob of that InfoFrame (the
   *        metadata of type 1, EOTF 0, everything else zero)
   * \return why it is not sent, where it is asked for and is not; nullptr otherwise
   *
   * Sent only where nothing has the property (an HDR picture keeps its own metadata), the settings
   * have an HDR display and the driver does not tell the display SDR itself; taken away only where
   * it is the one queued.
   */
  template<typename Blob, typename Out>
  static const char* SdrSignal(bool on,
                               UTILS::Eotf& eotf,
                               Blob& blob,
                               std::optional<uint64_t>& queued,
                               uint64_t& id,
                               const SdrFacts& facts,
                               const Display& display,
                               Out& out,
                               std::optional<Before<Blob>>* before = nullptr,
                               uint64_t request = 0)
  {
    if (!on)
    {
      if (id != 0 && queued.value_or(0) == id)
        Request(eotf, blob, queued, std::nullopt, display, true, out, before, request);
      return nullptr;
    }
    if (queued.value_or(0) != 0)
      return nullptr;
    if (!facts.hdrDisplay)
      return "the settings have no HDR display (Use HDR display capabilities is off)";
    if (facts.driverTells)
      return "the driver tells the display SDR itself when HDR ends (NVKMS)";
    const Outcome outcome = Request(eotf, blob, queued, UTILS::Eotf::TRADITIONAL_SDR, display, false,
                                    out, before, request);
    if (!outcome.Sent())
    {
      if (outcome.reason == Reason::NO_EOTF)
        return "the display does not declare the EOTF of SDR (traditional gamma)";
      return Why(outcome.reason);
    }
    id = queued.value_or(0);
    return nullptr;
  }

  //! Hades: the id of the HDR InfoFrame that says SDR goes once neither the request nor what waits
  //! for it (waiting: a change not settled yet) holds it
  static void SdrSignalSettled(uint64_t& id, bool waiting, std::optional<uint64_t> queued)
  {
    if (id != 0 && !waiting && queued.value_or(0) != id)
      id = 0;
  }

  //! What was queued last is queued again, in another request (a modeset, or after a refused
  //! commit): a change that waits is carried by that one now
  template<typename Blob>
  static void Requeued(std::optional<Before<Blob>>& before, uint64_t request)
  {
    if (before)
      before->request = request;
  }

  /*!
   * \brief Once the request that carried a change is finished, the state is what the kernel has
   * \param request the generation of the request that is being filled now
   * \param read reads HDR_OUTPUT_METADATA of the connector from the kernel (nothing where it
   *        cannot be read: the change is taken as made, as before there was this)
   */
  template<typename Blob, typename Read>
  static Settled Settle(UTILS::Eotf& eotf,
                        Blob& blob,
                        std::optional<uint64_t>& queued,
                        std::optional<Before<Blob>>& before,
                        uint64_t request,
                        Read read)
  {
    if (!before || before->request == request)
      return Settled::NOTHING;
    Before<Blob> was = std::move(*before);
    before.reset();
    const std::optional<uint64_t> kernel = read();
    // (the blob before goes with was: the kernel has the new one, or holds its own reference)
    if (!kernel || *kernel == queued.value_or(0))
      return Settled::TAKEN;
    if (*kernel == was.queued.value_or(0))
    {
      // the commit did not carry the change: the blob of the change goes, the one before stays
      eotf = was.eotf;
      blob = std::move(was.blob);
      queued = was.queued;
      return Settled::REFUSED;
    }
    // Neither (another request carried something else): what the output signals is what the
    // kernel has. A blob that is not the kernel's would not be queued again.
    if (blob.Get() != *kernel)
      blob.Reset();
    queued = *kernel;
    if (*kernel == 0)
      eotf = UTILS::Eotf::TRADITIONAL_SDR;
    return Settled::OTHER;
  }

  /*!
   * \brief Whether why a picture of HDR goes out without it is written to the log: once for the
   *        same reason, until HDR goes out or a request without HDR comes (the end of a video)
   * \param told the reason written last
   */
  static bool Tell(std::optional<UTILS::Eotf> want,
                   const Outcome& outcome,
                   std::optional<Reason>& told)
  {
    if (!want || outcome.Sent())
    {
      told.reset();
      return false;
    }
    if (told == outcome.reason)
      return false;
    told = outcome.reason;
    return true;
  }

  /*!
   * \brief Hades: the end of the HDR signalling that the driver refused is asked for again, bounded
   *
   * A commit that carries the end of a video's HDR signalling (HDR_OUTPUT_METADATA taken away:
   * SetHDR() without a picture) and that the driver refuses, or whose test it refuses (CDRMAtomic
   * then sends the frame with the request before it), leaves the display in HDR. Settle() then
   * makes the state of Kodi what the kernel has, HDR, and nothing asked for the end again: the GUI
   * went on with HDR signalling until the next video. That is likelier where a video stops during a
   * change of the resolution, whose commit carries both: the end of the signalling waits for the
   * change of mode to the GUI (CModeChangeHold, STOP), and on a dual-mode DisplayPort connector a
   * change of mode goes out with the head turned off and on. A change of mode that the driver
   * refused is asked for again alone (CModesetRetry), without what the refused request carried
   * with it. (CroqueMr's R1.0.0 RC3 Preview, update 2, fixed a case of the same outcome in his own
   * clean-up after a video; this one is Hades'.)
   *
   * Here the end is asked for again (CWinSystemGbm::AskHDREndAgain()) with the pacing of a refused
   * change of mode: with the next two frames, then every two seconds, six commits of it in all.
   * Not while a change of mode waits to be asked for again (the mode goes out alone first, then the
   * end of the signalling: a driver that refuses both in one commit takes each alone), nor while
   * native Dolby Vision has the output (its end restores the output its own way), nor while the
   * output is meant to be off. A request of SetHDR() with a picture (a video that starts) stops it,
   * as one that finds nothing to take away does. Another request of the end while a refused one
   * waits to be asked for again (the renderer of the video that goes, right after the refusal that
   * a settle in its own SetHDR() found) is that end asked for once more: its refusals go on, and the
   * log says how many it took when it goes out, or that it is given up, six commits of it in all.
   * This class only decides.
   */
  class EndRetry
  {
  public:
    using Clock = CModesetRetry::Clock;
    enum class Then
    {
      NOTHING, //!< nothing that is followed here
      TAKEN, //!< the kernel has no HDR signalling
      AGAIN, //!< refused: asked for again later
      GIVEN_UP, //!< refused the last time: not asked for again until the next end
    };

    //! A request of SetHDR() (not the one that asks for the end again): picture, it has one;
    //! cleared, it takes the HDR signalling away (Outcome::cleared)
    void Requested(bool picture, bool cleared)
    {
      m_waiting = false;
      if (!picture && cleared)
      {
        // Hades: a refused end that waits to be asked for again is the one that this request
        // carries: its refusals are kept (started again, the end that went out after them said
        // nothing, as one taken at once), and nothing asks for it before this one is settled
        if (m_retry.Pending())
          m_waiting = true;
        else
          m_retry.Asked();
      }
      else
        m_retry.Forget();
    }

    //! What Settle() found once the request that carried a change was finished: asked, the value
    //! that the request queued (m_queuedHdrMetadata before Settle()); kernel, the one after it
    Then Found(Settled settled,
               std::optional<uint64_t> asked,
               std::optional<uint64_t> kernel,
               Clock::time_point now)
    {
      if (settled == Settled::NOTHING)
        return Then::NOTHING;
      m_waiting = false;
      if (asked.value_or(0) != 0)
      {
        // (a request with HDR settled: no end is followed)
        m_retry.Forget();
        return Then::NOTHING;
      }
      switch (m_retry.Result(kernel.value_or(0) == 0, now))
      {
        case CModesetRetry::Outcome::TAKEN:
          return Then::TAKEN;
        case CModesetRetry::Outcome::AGAIN:
          return Then::AGAIN;
        case CModesetRetry::Outcome::GIVEN_UP:
          return Then::GIVEN_UP;
        case CModesetRetry::Outcome::NONE:
          break;
      }
      return Then::NOTHING;
    }

    //! Whether the end is asked for again with the frame that is about to be committed: nativeOutput,
    //! native Dolby Vision has the output; active, the output is meant to be on; modeWaits, a
    //! change of mode that the driver refused waits to be asked for again (CModesetRetry::Pending())
    bool AsksAgain(Clock::time_point now, bool nativeOutput, bool active, bool modeWaits) const
    {
      return !m_waiting && !nativeOutput && active && !modeWaits && m_retry.Due(now);
    }

    //! The end was asked for again; queued: a change of HDR_OUTPUT_METADATA is in the request
    //! (none could be queued: nothing more is asked)
    void AskedAgain(bool queued)
    {
      if (queued)
        m_waiting = true;
      else
        m_retry.Forget();
    }

    unsigned int Refusals() const { return m_retry.Refusals(); }

  private:
    CModesetRetry m_retry;
    bool m_waiting = false; //!< asked for again, and not settled yet
  };

private:
  // The state before a change, unless one is kept already (the kernel still has that one); the
  // change goes in the request of this generation
  template<typename Blob>
  static void Remember(UTILS::Eotf& eotf,
                       Blob& blob,
                       std::optional<uint64_t>& queued,
                       std::optional<Before<Blob>>* before,
                       uint64_t request)
  {
    if (!before)
      return;
    if (!*before)
      *before = Before<Blob>{eotf, std::move(blob), queued, request};
    else
      (*before)->request = request;
  }

public:
  //! The reason, for the log
  static const char* Why(Reason reason)
  {
    switch (reason)
    {
      case Reason::SENT:
        return "its HDR metadata is queued";
      case Reason::NOT_HDR:
        return "it is no PQ or HLG video";
      case Reason::NO_PROPERTY:
        return "the driver has no HDR_OUTPUT_METADATA on this connector";
      case Reason::NO_DISPLAY_INFO:
        return "no EDID of the display could be read";
      case Reason::NO_STATIC_HDR:
        return "the display declares no HDR (no HDR static metadata in its EDID)";
      case Reason::NO_EOTF:
        return "the display does not declare this transfer function in its EDID";
      case Reason::NO_BLOB:
        return "the driver did not make the blob of its HDR metadata";
      case Reason::NOT_QUEUED:
        return "its HDR metadata could not be added to the request";
    }
    return "";
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
