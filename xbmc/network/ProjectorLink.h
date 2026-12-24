/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: network control of a home-cinema projector (ProjectorControl.h): the protocols, over
 *        one TCP connection that Hades opens to the address the user gave. Nothing here listens, and
 *        nothing here uses Kodi: a host test runs it against a simulator of each projector
 *        (tools/regress, kodi-host, stage projector).
 *
 * Written from the published descriptions of each protocol, read as data (no code taken):
 *  - JVC D-ILA, TCP 20554. The projector greets with "PJ_OK" ("PJ_NG": busy with another
 *    connection); Hades answers "PJREQ", or "PJREQ_" and the network password (padded with NUL to 16
 *    bytes) where one is set; "PJACK" lets it in, "PJNAK" refuses. The models of 2024 on take the
 *    password as the SHA-256, in hexadecimal, of the password followed by "JVCKWPJ": after a "PJNAK"
 *    that form is sent once, on the same connection (as the pyjvcprojector library does, MIT,
 *    jvcprojector/device.py). An operation is "!" 0x89 0x01, its code, its value and "\n", answered by
 *    0x06 0x89 0x01, the first two letters of the code and "\n"; a reference is "?" in place of "!",
 *    answered by that and then "@" 0x89 0x01, the two letters, the value and "\n". Codes used: PW
 *    (power: 0 standby, 1 on, 2 cooling, 3 warming, 4 error), MD (model, "ILAFPJ -- B8A2"), INML
 *    (installation mode, the lens memory: "0" for memory 1 to "9" for memory 10), PMPM (picture
 *    mode, two hexadecimal digits) and INVS (anamorphic: "0" off, "1" A, "2" B, "3" C, "4" D, as
 *    JVC's External Command Communication Specification gives it for the NZ800 and NZ900, Ver. 2.0
 *    of 8 Oct 2025, table 4-58, and for the NZ500 and NZ700, Ver. 1.0 of 6 Nov 2024; the models of
 *    2018 have A to C, those of 2015 A and B: a model ignores a value it has not, and the command
 *    then gets no answer). An installation mode is answered once the lens has moved (up to a
 *    minute), a picture mode and an anamorphic mode within ten seconds.
 *  - Sony, ADCP, TCP 53595 (VPL-XW and the VPL-VW models that have it). The projector sends a line:
 *    "NOKEY" without a password, otherwise a random string; Hades answers the SHA-256, in hexadecimal,
 *    of that string followed by the password, and "ok" lets it in ("err_auth" refuses). Commands are
 *    lines that end in "\r\n": power_status ?, modelname ?, pic_pos_sel "2.35_1" (the picture
 *    position, the lens memory), picture_mode "cinema_film1"; answered "ok", a value in quotes, or
 *    err_cmd, err_val, err_option, err_inactive, err_internal1 or err_internal2. One command a
 *    connection, as the integrations that use it do (ucr-integration-sonyADCP, GPL-3.0: protocol
 *    facts only).
 *  - Sony, SDCP, TCP 53484 (VPL-VW). A request is 0x02 0x0A, the community (four letters, "SONY"
 *    unless the user changed it on the projector: it is the password field here), 0x01 to read or
 *    0x00 to set, the item (two bytes), the length of the data and the data (two bytes); the answer
 *    has the same header, 0x01 (done) or 0x00 (not done, and an error code as its data). Items:
 *    0x0102 power status (0 standby, 1 and 2 starting, 3 on, 4 to 8 cooling or saving), 0x0066
 *    picture position (0 to 4: 1.85:1, 2.35:1, custom 1 to 3), 0x0002 calibration preset (the
 *    picture mode). From the protocol manual of the VPL-VW320 and VW520 as the pySDCP library (MIT)
 *    and openHAB's binding (EPL-2.0) give it: protocol facts only.
 *  - Epson, ESC/VP.net, TCP 3629. Hades sends a header of 16 bytes: "ESC/VP.net", 0x10 (version
 *    1.0), 0x03 (connect), two reserved bytes, 0x00 (a request) and the count of the headers after
 *    it: none, or one of 18 bytes with the password (0x01, 0x01 and the password padded with NUL to
 *    16 bytes). The projector answers with the same header and a status: 0x20 done, 0x41 a password
 *    is needed, 0x43 the password is wrong, 0x53 busy. Then ESC/VP21 commands end in "\r", and the
 *    projector's answer ends in ":": "PWR?" (00 or 04 standby, 01 on, 02 warming, 03 cooling, 05
 *    abnormal standby), "POPLP 01" (load lens memory 1, up to "0A"), "CMODE 15" (colour mode, two
 *    hexadecimal digits); "ERR" is a command refused. From the epson-projector library (MIT): protocol
 *    facts only.
 *
 * Every byte sent and received is said through the log callback, in printable form (bytes outside
 * ASCII as \xNN), except a password and what is made of it, which are said as "(password)"; and with
 * what it is of (Line), so that a log at its normal level need not have every question.
 */

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace PROJECTOR
{

//! The protocol of the projector (the value of the setting videoscreen.hadesprojector)
enum class Brand
{
  NONE = 0,
  JVC = 1,
  SONY_ADCP = 2,
  SONY_SDCP = 3,
  EPSON = 4,
};
Brand BrandOf(int value);
const char* BrandName(Brand brand);
uint16_t DefaultPort(Brand brand);

enum class Power
{
  UNKNOWN,
  ON,
  STANDBY,
  WARMING,
  COOLING,
  ERROR,
};
const char* PowerName(Power power);

enum class Failure
{
  NONE,
  ADDRESS, //!< not an IP address
  UNREACHABLE, //!< no connection (refused, timed out, no route)
  BUSY, //!< the projector serves another connection
  PASSWORD_NEEDED, //!< it asks for a password and none is set
  PASSWORD_REFUSED, //!< the password set is not its own
  NO_ANSWER, //!< connected, and it did not answer in time
  REJECTED, //!< it answered that it does not take the command
  PROTOCOL, //!< it answered something that is not this protocol
  NOT_AVAILABLE, //!< the protocol has no such command, or the projector no such memory or mode
  STOPPED, //!< Kodi is stopping
};
const char* FailureName(Failure failure);

struct Result
{
  Failure failure = Failure::NONE;
  std::string detail;
  bool Ok() const { return failure == Failure::NONE; }
};

//! A picture mode of a protocol: its code and the name the projector shows for it
struct ModeName
{
  int code;
  const char* name;
};
//! The picture modes Hades offers for a protocol (JVC: of all its series; a model takes those it has)
const std::vector<ModeName>& ModesOf(Brand brand);
const char* ModeNameOf(Brand brand, int code);
//! How many lens memories the protocol can select (1 to that number)
int MemoriesOf(Brand brand);
//! The name the projector gives a lens memory where it has one of its own ("2.35:1"), or ""
const char* MemoryOwnName(Brand brand, int memory);
//! Hades: the anamorphic modes the protocol can select, 0 to that number less one (JVC: 5, Off and
//! A to D); 0 where it has none (Sony and Epson: no such command in what Hades sends)
int AnamorphicModesOf(Brand brand);
//! ... and the name the projector gives one ("Off", "A" to "D"), or "" for another value
const char* AnamorphicName(int value);

//! An address as the user wrote it: an IPv4 or IPv6 literal (no name: nothing is looked up), and
//! whether it is of a home network (RFC 1918, link-local, IPv6 unique local or link-local)
struct Address
{
  bool valid = false;
  bool home = false;
};
Address ReadAddress(const std::string& text);

struct Row; //!< Hades: a command of ProjectorCommands.h
enum class LensMove : uint8_t;

//! Hades: what a line of the log is of
enum class Line : uint8_t
{
  LINK, //!< the connection: opened, closed
  CHANGE, //!< what is sent to change something, and its answer
  QUESTION, //!< what is only asked, and its answer; and what is said to be let in
};
using Log = std::function<void(Line kind, const std::string& line)>;
using Sha256Hex = std::function<std::string(const std::string& data)>;

struct Timeouts
{
  int connectMs = 3000;
  int answerMs = 5000;
  int modeMs = 10000;
  int lensMs = 60000;
  //! the least time between two commands (a projector takes the next one only after the last)
  int gapMs = 1000;
};

/*!
 * \brief Hades: how long the test of the connection is waited for, at most, in ms: the longest talk that the thread of
 *        the control can be in when it is asked (connected and let in, its power, a picture mode, a lens memory, whose
 *        answer a JVC gives once the lens has moved, and an anamorphic mode), and then the test's own (connected and
 *        let in, its power and its model), with their gaps; the settings show it as a progress with Cancel
 */
constexpr int TestWaitMs(const Timeouts& t)
{
  return (t.connectMs + 2 * t.answerMs + t.modeMs + t.lensMs + t.modeMs + 4 * t.gapMs) +
         (t.connectMs + 3 * t.answerMs + 2 * t.gapMs);
}

/*!
 * \brief One talk with the projector: Open(), then commands, then Close() (or the destructor). Each
 *        call blocks for at most its timeout, and returns at once when *stop becomes true. Not thread
 *        safe.
 */
class CSession
{
public:
  CSession(Brand brand,
           std::string address,
           uint16_t port,
           std::string password,
           Sha256Hex sha256,
           Log log,
           const std::atomic<bool>* stop,
           Timeouts timeouts = {});
  ~CSession();
  CSession(const CSession&) = delete;
  CSession& operator=(const CSession&) = delete;

  //! connected and let in (for the protocols of one command a connection, that it lets in)
  Result Open();
  Result GetPower(Power& power);
  //! the model, where the protocol says it (JVC, Sony ADCP); NOT_AVAILABLE elsewhere
  Result GetModel(std::string& model);
  //! the lens memory (1 to MemoriesOf())
  Result SetLensMemory(int memory);
  //! the picture mode (a code of ModesOf())
  Result SetPictureMode(int code);
  //! Hades: the anamorphic mode (0 to AnamorphicModesOf() less one); NOT_AVAILABLE elsewhere
  Result SetAnamorphic(int value);

  // Hades: what else a projector has, by the commands of ProjectorCommands.h (JVC and Epson). A JVC says nothing to what
  // it does not take, and its answers name only the two first letters of a command: after a silence, or an answer that
  // is not the one awaited, these close the connection, so that one that comes late answers nothing else
  //! turned on or off; done also where the projector says so only once it has warmed up or cooled down (Epson)
  Result SetPower(bool on);
  //! (what does not change the signal path is done sooner than a picture mode, and a value that is not taken is waited
  //! for all of this)
  static constexpr int ITEM_MS = 5000;
  Result SetItem(const Row& row, const std::string& value);
  Result GetItem(const Row& row, std::string& value, int timeoutMs);
  Result MoveLens(LensMove move);
  //! nothing waits beyond this moment of the steady clock, in ms (0: no such moment)
  void EndBy(int64_t ms) { m_endByMs = ms; }
  bool IsOpen() const { return m_open; }

  void Close();

  //! JVC: the hashed form of the password was the one let in (known for the next session)
  bool UsedHashedPassword() const { return m_hashed; }
  void PreferHashedPassword(bool hashed) { m_preferHashed = hashed; }

private:
  // the connection
  Result Connect();
  void Disconnect();
  Result Send(const std::string& bytes, const std::string& said);
  //! what has come, added to the buffer (at least a byte), or the failure by endMs
  Result Fill(int64_t endMs);
  //! exactly n bytes, or up to and including one of the bytes of `until` (at most max bytes)
  Result ReadExact(size_t n, int timeoutMs, std::string& out);
  Result ReadUntil(const std::string& until, size_t max, int timeoutMs, std::string& out);
  Result Wait(short events, int timeoutMs);
  void Gap();
  void Say(const std::string& line) const;
  void Say(Line kind, const std::string& line) const;

  // the protocols
  Result OpenJvc();
  Result JvcOperation(const std::string& code, const std::string& value, int timeoutMs);
  Result JvcReference(const std::string& code, std::string& value, int timeoutMs = 0);
  //! Hades: the connection closed where what comes next could be the answer to this
  Result Settled(Result result);
  Result AdcpCommand(const std::string& command, int timeoutMs, std::string& answer);
  Result SdcpRequest(bool set, uint16_t item, uint16_t data, int timeoutMs, uint16_t& answer);
  Result OpenEpson();
  Result EpsonCommand(const std::string& command, int timeoutMs, std::string& answer);

  Brand m_brand;
  std::string m_address;
  uint16_t m_port;
  std::string m_password;
  Sha256Hex m_sha256;
  Log m_log;
  const std::atomic<bool>* m_stop;
  Timeouts m_timeouts;
  int m_fd = -1;
  std::string m_buffer;
  bool m_open = false;
  bool m_hashed = false;
  bool m_preferHashed = false;
  Line m_saying = Line::QUESTION; //!< Hades: what is said now is of this
  int64_t m_nextSendMs = 0;
  int64_t m_endByMs = 0; //!< Hades: EndBy()
};

//! Hades: of what a projector says, no more than this many bytes are said
constexpr size_t MOST_SAID = 96;
//! bytes as they are said in the log: printable ASCII as it is, the rest as \xNN. (Hades: also what a text of Kodi takes
//! for an order, "[B]", "$INFO[...]" or "{0}", as the reason of a failure is shown in one; and no more than MOST_SAID)
std::string Printable(const std::string& bytes);

constexpr size_t MOST_MODEL = 32;
constexpr size_t MOST_NAME = 16;
/*!
 * \brief Hades: a name that a projector gives (its model, a lens memory), as it is kept, shown and written. Whoever
 *        answers at that address chooses it: only printable ASCII, which is what the documents have, nothing that a
 *        text of Kodi takes for an order, and no more than `most` letters.
 */
std::string NameSaid(std::string_view said, size_t most);

} // namespace PROJECTOR
