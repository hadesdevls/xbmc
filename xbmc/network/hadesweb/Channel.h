/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Noise.h"
#include "Orders.h"
#include "Phones.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * Hades: the channel between Kodi and the phones that control it from their browser.
 *
 * Kodi opens no port for it. A program of its own, the porter (hades-web: a user with no rights, that reads no file and
 * reaches no network), answers the browsers, and hands Kodi what they send through a local socket without being able to
 * read it: each message is closed with a key that only that phone and Kodi have. What is here opens them, asks what the
 * phone is allowed, and hands on one of the orders of Orders.h, or nothing. It knows nothing else of Kodi (IHost), and
 * a phone that was not let in gets no further than the first check of its first message.
 *
 * With the porter, in packets: a byte that says what it is, the number of the exchange (4 bytes, little endian) and the
 * rest. An exchange is one request of a browser.
 *
 *   from the porter  1 CALL a request with its body; 2 STREAM the same, whose answer stays open; 3 GONE it went away
 *   to the porter    1 REPLY the whole answer; 2 PART some of the answer that stays open; 3 END its end
 *
 * With a phone, in the body of a request (numbers little endian, sid: the 16 bytes that name a session):
 *
 *   1 HELLO   id of the phone (16), first message of Noise KK    answer 17: sid, second message
 *   2 CODE    first message of Noise XXpsk0                      answer 18: sid, second message
 *   3 NUMBER  first message of Noise XX                          answer 18: sid, second message
 *   4 NAME    sid, third message, with the name of the phone     answer 21 (below): 'c' and a commitment (32)
 *   5 ORDER   sid, n (8), sealed                                 answer 21: n (8), sealed (below)
 *   6 LISTEN  sid, n (8), sealed, empty (a STREAM)               parts: length (4), n (8), sealed
 *   any of them, where it is not taken: 31 and why (Refusal), which nobody signs: the phone only tells it
 *
 * Sealed: ChaCha20-Poly1305 with the key of that direction of the session, n as its nonce, and the type and the sid as
 * its additional data. The n of a phone only goes up; those of Kodi start at 0 in LISTEN and at 2^56 in the answers, one
 * by one. What a phone seals is its length (2) and itself, filled up with zeros to a multiple of 64: a key and a letter
 * look the same from outside.
 *
 * What Kodi seals for an order is 'j' and what came of it, in JSON; or 'i', the n of the order (8) and a picture; or
 * 'd', the n of the order (8), whether there is more (1) and data. What does not go in one packet is asked for with
 * MORE. A file of the phone comes before the order that takes it, in pieces (UPLOAD).
 *
 * Besides, a line of who has a key for home automation (Actions.h), and a line back: "done", or why not.
 */
namespace HADESWEB
{

using SessionId = std::array<uint8_t, 16>;

enum class Refusal : uint8_t
{
  UNKNOWN = 1, //!< a phone that is not let in, or no longer
  CLOSED = 2, //!< nobody at the TV is letting a phone in
  BUSY = 3,
  FORM = 4, //!< it is not a message of these
  SESSION = 5, //!< a session that there is not (any longer): say hello again
};

//! A phone that asks to be let in
struct Candidate
{
  uint64_t serial{0}; //!< of it, for the answer
  std::string name;
  uint32_t number{0}; //!< the six digits that the phone shows too
  bool scanned{false}; //!< it read the code on the TV
};

class IHost
{
public:
  virtual ~IHost() = default;

  virtual void ToPorter(Bytes&& packet) = 0;
  //! An order of a phone that may give it. It is checked again where it is carried out (Windows.h Check()), and
  //! CChannel::Done() says what came of it, now or later
  virtual void Carry(uint64_t ticket, Level level, const Order& order) = 0;
  //! Shows the question on the TV, in place of the one before if there is one; CChannel::Answer()
  virtual void Ask(const Candidate& candidate) = 0;
  //! The phone that was asked about is not there any more
  virtual void CandidateGone() = 0;
  //! The phones changed: to be saved
  virtual void PhonesChanged() = 0;
  //! The time, in seconds since 1970, and when the video that plays began (0: none)
  virtual int64_t Time() = 0;
  virtual int64_t Watching() = 0;
  //! There is somebody here for the files that phones send: with nobody, none is kept
  virtual bool TakesFiles() { return true; }
};

//! Of one thread, the one that has the socket of the porter
class CChannel
{
public:
  static constexpr size_t MOST_PACKET = 64 * 1024;
  static constexpr size_t MOST_SESSIONS = 12;
  static constexpr size_t MOST_OF_A_PHONE = 2;
  static constexpr size_t MOST_KEPT = 80 * 1024 * 1024; //!< of the files that came in pieces, of all the sessions
  static constexpr int64_t WINDOW_MS = 120 * 1000; //!< to let a phone in
  static constexpr int64_t HANDSHAKE_MS = 10 * 1000;
  static constexpr int64_t UNUSED_MS = 60 * 1000; //!< a session that nobody listens to
  static constexpr int64_t REST_MS = 20 * 1000; //!< the rest of a long answer that nobody asks for
  static constexpr size_t MOST_RESTS = 3; //!< long answers of a session on the way at once
  static constexpr int64_t PULSE_MS = 10 * 1000; //!< something is said to who listens at least this often

  CChannel(IHost& host, CPhones& phones) : m_host(host), m_phones(phones) {}

  //! What the porter sent, whoever it is; now: a clock in ms that goes forward
  void FromPorter(View packet, int64_t now);
  //! The porter went away, and its exchanges with it
  void PorterGone();
  //! It is turned off: nobody is told anything, and nothing of the sessions is kept
  void End();
  void Tick(int64_t now);
  //! In how many ms Tick() has something to do; none: nothing until something else happens
  std::optional<int64_t> NextTick(int64_t now) const;

  //! Opens the window to let one phone in, which closes the one before. \return the secret for the code on the TV; none:
  //! it could not be made
  std::optional<std::array<uint8_t, 16>> OpenWindow(int64_t now);
  /*!
   * \brief ... with the secret of a key that was made on another computer (rescue/Key.h)
   *
   * Nobody is at the TV to compare a number, so only a phone that has the secret is talked to. It stays open until one is
   * in: a phone that is lost on the way does not spend the key. It is asked about (IHost::Ask()) once it listens.
   * \return false: there is no key of this side, and none could be made
   */
  bool OpenWindow(const std::array<uint8_t, 16>& secret);
  void CloseWindow();
  bool WindowOpen() const { return m_window.has_value(); }
  int64_t WindowLeft(int64_t now) const;
  //! What who is at the TV said of the phone with that serial; level: none is no. \return it is let in: a yes can come
  //! when the phone has gone, or when there are too many
  bool Answer(uint64_t serial, std::optional<Level> level);

  //! A part of what the phones are told, in JSON; least: who may know it. \param more what a phone is told in its place
  //! that may know that too, and from which permission on
  void Tell(std::string_view section, Level least, std::string json, std::optional<std::pair<Level, std::string>> more = {});
  void Flush(int64_t now);
  bool Listened() const;

  enum class What
  {
    PICTURE,
    DATA, //!< of any size up to MOST_DATA
  };
  static constexpr size_t MOST_DATA = 4 * 1024 * 1024;
  void Done(uint64_t ticket, Result result, Bytes&& given = {}, What what = What::PICTURE);

  void Remove(const PhoneId& id);
  //! All of them; why: what they are told
  void RemoveAll(const char* why);
  void SetLevel(const PhoneId& id, Level level);
  void SetName(const PhoneId& id, std::string_view name);
  bool AddKey(const ActionKey& key);
  void RemoveKey(const std::string& id);

private:
  static constexpr uint32_t NO_EXCHANGE = 0;

  struct Rest
  {
    uint64_t of{0}; //!< the n of the order
    Bytes data;
    size_t at{0}; //!< what was given already
    int64_t since{0}; //!< ... and when
  };
  struct Session
  {
    SessionId sid{};
    PhoneId phone{};
    CHandshake::Keys keys;
    uint64_t in{0}; //!< the n that comes next, at least
    uint64_t out[2]{0, 0}; //!< of the parts, and of the answers
    int64_t used{0};
    bool proved{false}; //!< the phone sent something with the keys of this session
    uint32_t stream{NO_EXCHANGE};
    int64_t said{0};
    int waiting{0}; //!< orders that are being carried out
    uint64_t live{0}; //!< ... but that of Op::LIVE, that waits for something new: its ticket
    std::map<std::string, uint64_t, std::less<>> told; //!< the revision of each section, twice, and one where it was more
    std::string me;
    std::vector<Rest> rests; //!< of the answers that did not go in one packet, the last one at the end
    Bytes upload; //!< a file that came in pieces, for the order that takes it
    int64_t uploadAt{0}; //!< ... when its last one did
    // of a phone that asks to be let in
    bool stranger{false};
    Key ownNonce{};
    bool compared{false};
  };
  struct Meeting //!< a handshake with a phone that is not known, before its last message
  {
    SessionId sid{};
    std::unique_ptr<CHandshake> handshake;
    bool scanned{false};
    int64_t since{0};
  };
  struct Window
  {
    std::array<uint8_t, 16> secret{};
    int64_t until{0};
    std::optional<Candidate> candidate;
    SessionId sid{}; //!< of the candidate
    Key pub{};
    bool asked{false};
    bool byKey{false}; //!< its secret is of a key that was made on another computer
  };
  struct Section
  {
    Level least{Level::GUEST};
    std::string json;
    std::optional<std::pair<Level, std::string>> more;
    uint64_t revision{0};
  };
  struct Waiting
  {
    SessionId sid{};
    uint32_t exchange{0};
    uint64_t n{0};
    bool line{false}; //!< of a key for home automation, that has no session
  };

  void Call(uint32_t exchange, View box, int64_t now);
  void Stream(uint32_t exchange, View box, int64_t now);
  void Hello(uint32_t exchange, View box, int64_t now);
  void Meet(uint32_t exchange, View box, bool scanned, int64_t now);
  void Name(uint32_t exchange, View box, int64_t now);
  void Ordered(uint32_t exchange, View box, int64_t now);
  void Compare(Session& session, uint32_t exchange, View message, int64_t now);
  void Act(uint32_t exchange, View line, int64_t now);
  void AnswerLine(uint32_t exchange, Result result);

  void Send(uint8_t kind, uint32_t exchange, View data);
  void Refuse(uint32_t exchange, Refusal why);
  bool Seal(Session& session, uint8_t type, uint8_t way, View plain, Bytes& box);
  void Answer(Session& session, uint32_t exchange, View plain);
  void AnswerWith(Session& session, uint32_t exchange, uint64_t n, Result result);
  void AnswerWithRest(Session& session, uint32_t exchange, uint64_t n, std::vector<Rest>::iterator rest);
  void Say(Session& session, std::string json, int64_t now);
  void Update(Session& session, int64_t now);
  Session* Opened(View box, uint8_t type, Bytes& plain, int64_t now);
  Session* Find(const SessionId& sid);
  Session* AddSession(const SessionId& sid, const PhoneId& phone, CHandshake::Keys&& keys, int64_t now);
  void Drop(const SessionId& sid, const char* why);
  void DropPhone(const PhoneId& id, const char* why);
  void DropCandidate();
  //! How many handshakes are worked on, of those who ask alike: so many at once, and so many a second
  struct Budget
  {
    double left{0};
    int64_t at{0};
    bool started{false};
  };
  static bool HandshakeAllowed(Budget& budget, int64_t now);

  IHost& m_host;
  CPhones& m_phones;
  std::vector<std::unique_ptr<Session>> m_sessions;
  std::vector<Meeting> m_meetings;
  std::optional<Window> m_window;
  std::map<std::string, Section, std::less<>> m_sections;
  std::map<uint64_t, Waiting> m_waiting;
  std::map<std::string, int64_t> m_lines; //!< the last ones, by their mac: until when they could come again
  uint64_t m_revision{0};
  uint64_t m_ticket{0};
  uint64_t m_serial{0};
  // (what somebody in the network asks for without end takes nothing from the others: each phone that is known has its own,
  // and who has the code on the TV is not kept waiting by those who write the address)
  std::map<PhoneId, Budget> m_hellos;
  Budget m_codes, m_numbers;
  int64_t m_now{0};
};

//! The code of the TV as a key of Noise XXpsk0
bool SecretKey(View secret, Key& psk);
//! The six digits that both show: hash is of the handshake, the nonces are the phone's and Kodi's
uint32_t NumberOf(const Key& hash, View phoneNonce, View ownNonce);
//! What Kodi says of its nonce before the phone says its own
bool Commitment(const Key& hash, const Key& ownNonce, Key& out);

std::string JsonString(std::string_view text);

} // namespace HADESWEB
