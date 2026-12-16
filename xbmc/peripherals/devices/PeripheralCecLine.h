/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

namespace PERIPHERALS
{
namespace CEC_LINE
{

/*!
 * \brief Hades: whether the CEC line of an adapter of the kernel answers at all
 *
 * libCEC opens an adapter of the kernel (/dev/cecN) and, before its open returns, claims a logical
 * address, asks the TV for its vendor and sends what a new device sends; each message that gets no
 * result waits for the kernel's timeout, and is sent again. On a line where no message gets a
 * result at all (issue 24: the CEC adapter of a DisplayPort output whose converter passes no CEC,
 * every message "timed out" in the kernel log, every logical address "polling ... failed with
 * tx_status=0x00a0"), the open did not return for minutes: Kodi did not try the adapter again,
 * and the thread of the adapter, stopped at sleep or at the end of Kodi, held those up until it
 * returned (11 s at the end of Kodi in that report).
 *
 * So before libCEC opens it, the line is asked: a poll from the unregistered address to the
 * TV (the message 0xf0, which the kernel sends on an adapter that has no logical address yet). A
 * result of the line, an acknowledgement or a negative one (no TV), says that it works, and libCEC
 * opens it as before. Neither, only a timeout, an error or lost arbitration after the retries of the
 * kernel, says that nothing answers. Anything else (the kernel refuses the poll, the adapter goes
 * away) says nothing, and libCEC opens it as before.
 */
enum class Line
{
  ALIVE, //!< the poll got a result of the line: an acknowledgement, or a negative one
  DEAD, //!< it got no result of the line at all
  UNKNOWN, //!< the poll could not be asked, or ended without saying (aborted)
  //! Hades: an adapter that needs the hot-plug of its display has no physical address yet: it can
  //! send nothing, and libCEC is not asked to open it until it has one (PollPlan::NO_ADDRESS)
  NO_ADDRESS,
};

//! The bits of tx_status of the kernel's struct cec_msg (linux/cec.h), here so that this is tested
//! without it
inline constexpr uint8_t TX_OK = 1u << 0;
inline constexpr uint8_t TX_ARB_LOST = 1u << 1;
inline constexpr uint8_t TX_NACK = 1u << 2;
inline constexpr uint8_t TX_LOW_DRIVE = 1u << 3;
inline constexpr uint8_t TX_ERROR = 1u << 4;
inline constexpr uint8_t TX_MAX_RETRIES = 1u << 5;
inline constexpr uint8_t TX_ABORTED = 1u << 6;
inline constexpr uint8_t TX_TIMEOUT = 1u << 7;

//! \param transmitted the kernel took the poll (CEC_TRANSMIT returned 0)
//! \param status its tx_status
constexpr Line Of(bool transmitted, uint8_t status)
{
  if (!transmitted)
    return Line::UNKNOWN;
  if (status & (TX_OK | TX_NACK))
    return Line::ALIVE;
  if (status & TX_ABORTED)
    return Line::UNKNOWN;
  if (status & (TX_TIMEOUT | TX_ERROR | TX_ARB_LOST | TX_LOW_DRIVE))
    return Line::DEAD;
  return Line::UNKNOWN;
}

/*!
 * \brief How the line of an adapter is asked (CPeripheralCecAdapter::AskLine())
 *
 * The kernel refuses every message of an adapter that needs the hot-plug of its display
 * (CEC_CAP_NEEDS_HPD: the adapters of DisplayPort outputs, drm_dp_cec.c, which issue 24 is about)
 * while it has no logical address, the poll of the unregistered address too (cec_transmit_msg_fh():
 * "adapter is unconfigured and needs HPD", -ENONET). So in 1.2 the poll of such an adapter said
 * nothing, and libCEC opened the line of issue 24 as before. Such an adapter is given the
 * unregistered address first (CEC_LOG_ADDR_TYPE_UNREGISTERED, which the kernel takes without
 * polls, as libCEC's own open does), asked, and left as it was; without a physical address it can
 * send nothing at all, and it is not opened until it has one.
 */
enum class PollPlan
{
  AS_IS, //!< the poll of the unregistered address, as it is
  CLAIM_FIRST, //!< the unregistered address first, the poll, and the address taken away again
  NO_ADDRESS, //!< no physical address on an adapter that needs one: nothing can be sent yet
  IN_USE, //!< logical addresses set by someone (libCEC, another program): not asked
};

//! \param needsHpd CEC_CAP_NEEDS_HPD of the adapter
//! \param physicalAddress its physical address (CEC_ADAP_G_PHYS_ADDR); 0xffff for none
//! \param logicalAddresses num_log_addrs of CEC_ADAP_G_LOG_ADDRS
//! \param claimed log_addr_mask of CEC_ADAP_G_LOG_ADDRS
constexpr PollPlan PlanPoll(bool needsHpd,
                            uint16_t physicalAddress,
                            unsigned int logicalAddresses,
                            uint16_t claimed)
{
  if (logicalAddresses != 0 || claimed != 0)
    return PollPlan::IN_USE;
  if (!needsHpd)
    return PollPlan::AS_IS;
  return physicalAddress == 0xffff ? PollPlan::NO_ADDRESS : PollPlan::CLAIM_FIRST;
}

//! How long the thread of the adapter waits between two looks at an adapter without a physical
//! address (PollPlan::NO_ADDRESS), in seconds
inline constexpr int NO_ADDRESS_SECONDS = 1;

//! A line is given up on (libCEC is not asked to open it) after this many polls in a row that got no
//! result: one may be a line that is busy
inline constexpr int DEAD_IN_ROW = 2;

//! How long the thread of the adapter waits before it asks a line that answered nothing again, in
//! seconds: a TV switched on, or a cable put in, is found then
inline constexpr int AGAIN_SECONDS = 30;

constexpr bool GivenUp(int deadInRow)
{
  return deadInRow >= DEAD_IN_ROW;
}

//! How long the thread of the adapter waits between two polls of one look at a line, in seconds
inline constexpr int BETWEEN_SECONDS = 1;

/*!
 * \brief One look at the line before libCEC is asked to open it: polls in a row (\p ask), until one
 *        gets anything but no result, and at most DEAD_IN_ROW of them (GivenUp()), with \p pause
 *        between two
 *
 * The polls of one look are made one after the other, and libCEC is asked to open the line only
 * after a look that is not DEAD: never between two of its polls. An open of libCEC on a line where
 * nothing answers is what did not return in issue 24 (the second open there; the first ended after
 * 12 s), so a line given up only after a poll, an open and another poll was not given up at all
 * where the first open was the one that did not return.
 * \param pause waits between two polls; false where the thread stops meanwhile, and the look then
 *        ends DEAD, so that libCEC is not asked to open the line on the way out
 * \param[out] asked the polls made
 */
template<typename Ask, typename Pause>
Line AskInRow(Ask ask, Pause pause, int& asked)
{
  asked = 0;
  while (true)
  {
    const Line line = ask();
    ++asked;
    if (line != Line::DEAD || GivenUp(asked))
      return line;
    if (!pause())
      return Line::DEAD;
  }
}

} // namespace CEC_LINE
} // namespace PERIPHERALS
