/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Channel.h"

#include "Actions.h"

#include <algorithm>
#include <utility>

namespace HADESWEB
{
namespace
{
constexpr std::string_view PROLOGUE = "hades-web 1";

// with the porter
constexpr uint8_t CALL = 1, STREAM = 2, GONE = 3, LINE = 4;
constexpr uint8_t REPLY = 1, PART = 2, END = 3;
// from a phone
constexpr uint8_t HELLO = 1, CODE = 2, NUMBER = 3, NAME = 4, ORDER = 5, LISTEN = 6;
// to a phone
constexpr uint8_t HELLO_BACK = 17, MEET_BACK = 18, ANSWER = 21, REFUSED = 31;
// in a sealed message of a phone, besides the orders (Op)
constexpr uint8_t NONCE = 0xF0, LEAVE = 0xF1;
// the two ways in which Kodi numbers what it seals
constexpr uint8_t PARTS = 0, ANSWERS = 1;

constexpr size_t SID = 16;
constexpr size_t HEAD = 1 + SID; // what is sealed too: the type and the session
constexpr size_t FILL = 64;
constexpr size_t MOST_SAID = CChannel::MOST_PACKET - 2 * FILL; // of JSON in a part, before it is filled
constexpr size_t MOST_NAME = 256;
constexpr size_t MOST_MEETINGS = 4;
constexpr int MOST_WAITING = 4;
constexpr double HANDSHAKES_A_SECOND = 5.0;
constexpr double HANDSHAKES_AT_ONCE = 20.0;
// of a line of a key for home automation: how far its time may be from Kodi's, and how many are remembered meanwhile
constexpr int64_t LINE_SECONDS = 60;
constexpr size_t MOST_LINES = 512;

template<typename T>
void Put(Bytes& out, T value)
{
  for (size_t i = 0; i < sizeof(T); ++i)
    out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

template<typename T>
T Get(View data)
{
  T value = 0;
  for (size_t i = 0; i < sizeof(T); ++i)
    value |= static_cast<T>(data[i]) << (8 * i);
  return value;
}

//! What a phone sealed, out of its length and its zeros
std::optional<View> Unfill(View plain)
{
  if (plain.size() < 2 || plain.size() % FILL)
    return std::nullopt;
  const size_t size = Get<uint16_t>(plain);
  if (size > plain.size() - 2 || std::ranges::any_of(plain.subspan(2 + size), [](uint8_t b) { return b != 0; }))
    return std::nullopt;
  return plain.subspan(2, size);
}
} // namespace

bool SecretKey(View secret, Key& psk)
{
  return CRYPTO::HmacSha256(secret, {AsView("hades-web code")}, psk);
}

uint32_t NumberOf(const Key& hash, View phoneNonce, View ownNonce)
{
  Key out{};
  if (!CRYPTO::HmacSha256(hash, {AsView("hades-web number"), phoneNonce, ownNonce}, out))
    return 0;
  return static_cast<uint32_t>(Get<uint64_t>(out) % 1000000);
}

bool Commitment(const Key& hash, const Key& ownNonce, Key& out)
{
  return CRYPTO::HmacSha256(ownNonce, {AsView("hades-web commitment"), hash}, out);
}

std::string JsonString(std::string_view text)
{
  constexpr std::string_view digits = "0123456789abcdef";
  std::string out = "\"";
  for (const char c : text)
  {
    const uint8_t b = static_cast<uint8_t>(c);
    if (c == '"' || c == '\\')
      (out += '\\') += c;
    else if (b < 0x20)
      ((out += "\\u00") += digits[b >> 4]) += digits[b & 15];
    else
      out += c;
  }
  return out += '"';
}

// ---------------------------------------------------------------------------------------------- with the porter

void CChannel::Send(uint8_t kind, uint32_t exchange, View data)
{
  Bytes packet;
  packet.reserve(5 + data.size());
  packet.push_back(kind);
  Put(packet, exchange);
  packet.insert(packet.end(), data.begin(), data.end());
  m_host.ToPorter(std::move(packet));
}

void CChannel::Refuse(uint32_t exchange, Refusal why)
{
  const std::array<uint8_t, 2> box{REFUSED, static_cast<uint8_t>(why)};
  Send(REPLY, exchange, box);
}

void CChannel::FromPorter(View packet, int64_t now)
{
  m_now = now;
  if (packet.size() < 5 || packet.size() > MOST_PACKET + 5)
    return;
  const uint32_t exchange = Get<uint32_t>(packet.subspan(1));
  const View box = packet.subspan(5);
  if (exchange == NO_EXCHANGE)
    return;
  if (packet[0] == CALL)
    Call(exchange, box, now);
  else if (packet[0] == STREAM)
    Stream(exchange, box, now);
  else if (packet[0] == LINE)
    Act(exchange, box, now);
  else if (packet[0] == GONE)
  {
    for (const auto& session : m_sessions)
    {
      if (session->stream != exchange)
        continue;
      session->stream = NO_EXCHANGE;
      session->used = now;
      // who asked to be let in and left is not asked about
      if (session->stranger)
        DropCandidate();
      break;
    }
  }
}

void CChannel::PorterGone()
{
  for (const auto& session : m_sessions)
  {
    session->stream = NO_EXCHANGE;
    session->used = m_now;
  }
  m_waiting.clear();
  for (const auto& session : m_sessions)
    session->waiting = 0;
  if (m_window && m_window->candidate)
    DropCandidate();
}

void CChannel::End()
{
  CloseWindow();
  m_sessions.clear();
  m_waiting.clear();
  m_sections.clear();
  m_lines.clear();
}

void CChannel::Call(uint32_t exchange, View box, int64_t now)
{
  switch (box.empty() ? 0 : box[0])
  {
    case HELLO:
      return Hello(exchange, box.subspan(1), now);
    case CODE:
      return Meet(exchange, box.subspan(1), true, now);
    case NUMBER:
      return Meet(exchange, box.subspan(1), false, now);
    case NAME:
      return Name(exchange, box.subspan(1), now);
    case ORDER:
      return Ordered(exchange, box, now);
    default:
      return Refuse(exchange, Refusal::FORM);
  }
}

bool CChannel::HandshakeAllowed(Budget& budget, int64_t now)
{
  if (!std::exchange(budget.started, true))
    budget.left = HANDSHAKES_AT_ONCE;
  else
    budget.left = std::min(HANDSHAKES_AT_ONCE, budget.left + HANDSHAKES_A_SECOND * static_cast<double>(now - budget.at) / 1000.0);
  budget.at = now;
  if (budget.left < 1.0)
    return false;
  budget.left -= 1.0;
  return true;
}

// ---------------------------------------------------------------------------------------------- a phone that is known

void CChannel::Hello(uint32_t exchange, View box, int64_t now)
{
  PhoneId id;
  if (box.size() < id.size())
    return Refuse(exchange, Refusal::FORM);
  std::copy_n(box.begin(), id.size(), id.begin());
  const Phone* phone = m_phones.Find(id);
  if (phone && HasEnded(*phone, m_host.Time(), m_host.Watching()))
  {
    DropPhone(id, "ended");
    phone = nullptr;
  }
  if (!phone || !m_phones.HasKey())
    return Refuse(exchange, Refusal::UNKNOWN);
  if (!HandshakeAllowed(m_hellos[id], now))
    return Refuse(exchange, Refusal::BUSY);

  Bytes prologue(PROLOGUE.begin(), PROLOGUE.end());
  prologue.insert(prologue.end(), id.begin(), id.end());
  CHandshake handshake(CHandshake::Pattern::KK, false, prologue, m_phones.Own(), &phone->pub, nullptr);
  Bytes payload, message;
  if (!handshake.Read(box.subspan(id.size()), payload) || !payload.empty())
    return Refuse(exchange, Refusal::UNKNOWN);
  SessionId sid;
  if (!CRYPTO::Random(sid) || !handshake.Write({}, message))
    return Refuse(exchange, Refusal::BUSY);
  auto keys = handshake.Split();
  if (!keys || !AddSession(sid, id, std::move(*keys), now))
    return Refuse(exchange, Refusal::BUSY);
  Bytes reply{HELLO_BACK};
  reply.insert(reply.end(), sid.begin(), sid.end());
  reply.insert(reply.end(), message.begin(), message.end());
  Send(REPLY, exchange, reply);
}

CChannel::Session* CChannel::AddSession(const SessionId& sid, const PhoneId& phone, CHandshake::Keys&& keys, int64_t now)
{
  // One that never proved itself may be the first message of another day played back: it takes the place of no
  // session that did. Those of the same phone make room first, then the one unused for longest.
  const auto worst = [this](const PhoneId* of) -> Session*
  {
    Session* out = nullptr;
    for (const auto& s : m_sessions)
    {
      if (s->stranger || (of && s->phone != *of))
        continue;
      const auto rank = [](const Session& x) { return std::tuple(x.proved, x.stream != NO_EXCHANGE, x.used); };
      if (!out || rank(*s) < rank(*out))
        out = s.get();
    }
    return out;
  };
  const auto unproved = std::ranges::count_if(m_sessions, [&phone](const auto& s) { return s->phone == phone && !s->proved; });
  if (unproved >= static_cast<long>(MOST_OF_A_PHONE))
    if (Session* old = worst(&phone))
      Drop(old->sid, nullptr);
  if (m_sessions.size() >= MOST_SESSIONS)
  {
    Session* old = worst(nullptr);
    if (!old || old->proved)
      return nullptr;
    Drop(old->sid, nullptr);
  }
  auto session = std::make_unique<Session>();
  session->sid = sid;
  session->phone = phone;
  session->keys = keys;
  session->used = now;
  m_sessions.push_back(std::move(session));
  return m_sessions.back().get();
}

CChannel::Session* CChannel::Find(const SessionId& sid)
{
  const auto session = std::ranges::find_if(m_sessions, [&sid](const auto& s) { return s->sid == sid; });
  return session == m_sessions.end() ? nullptr : session->get();
}

//! The session of a sealed message, opened; none: it is refused, and nothing of it was looked at
CChannel::Session* CChannel::Opened(View box, uint8_t type, Bytes& plain, int64_t now)
{
  if (box.size() < HEAD + 8 + 16 || box[0] != type)
    return nullptr;
  SessionId sid;
  std::copy_n(box.begin() + 1, SID, sid.begin());
  Session* session = Find(sid);
  if (!session)
    return nullptr;
  const uint64_t n = Get<uint64_t>(box.subspan(HEAD));
  if (n < session->in || n >> 56 ||
      !CRYPTO::Open(session->keys.toResponder, n, box.first(HEAD), box.subspan(HEAD + 8), plain))
    return nullptr;
  session->in = n + 1;
  session->used = now;
  if (!session->proved)
  {
    session->proved = true;
    // now that it is the phone itself: its sessions of before, but the last one, go
    if (!session->stranger)
    {
      for (;;)
      {
        Session* old = nullptr;
        size_t count = 0;
        for (const auto& s : m_sessions)
        {
          if (s->phone != session->phone || !s->proved || s->stranger)
            continue;
          ++count;
          if (s.get() != session && (!old || s->used < old->used))
            old = s.get();
        }
        if (count <= MOST_OF_A_PHONE || !old)
          break;
        Drop(old->sid, "other");
      }
    }
  }
  if (!session->stranger)
  {
    const Phone* phone = m_phones.Find(session->phone);
    if (!phone || HasEnded(*phone, m_host.Time(), m_host.Watching()))
    {
      DropPhone(session->phone, "ended");
      return nullptr;
    }
    if (m_phones.Used(session->phone, m_host.Time()))
      m_host.PhonesChanged();
  }
  return session;
}

// ---------------------------------------------------------------------------------------------- what is sealed

bool CChannel::Seal(Session& session, uint8_t type, uint8_t way, View plain, Bytes& box)
{
  Bytes ad{type};
  ad.insert(ad.end(), session.sid.begin(), session.sid.end());
  const uint64_t n = static_cast<uint64_t>(way) << 56 | session.out[way]++;
  Put(box, n);
  return CRYPTO::Seal(session.keys.toInitiator, n, ad, plain, box);
}

void CChannel::Answer(Session& session, uint32_t exchange, View plain)
{
  Bytes box{ANSWER};
  if (Seal(session, ANSWER, ANSWERS, plain, box))
    Send(REPLY, exchange, box);
  else
    Refuse(exchange, Refusal::BUSY);
}

void CChannel::Say(Session& session, std::string json, int64_t now)
{
  if (session.stream == NO_EXCHANGE)
    return;
  json.resize((json.size() / FILL + 1) * FILL, ' ');
  Bytes part;
  Put(part, static_cast<uint32_t>(8 + json.size() + 16));
  if (Seal(session, LISTEN, PARTS, AsView(json), part))
    Send(PART, session.stream, part);
  session.said = now;
}

// ---------------------------------------------------------------------------------------------- orders

void CChannel::Ordered(uint32_t exchange, View box, int64_t now)
{
  Bytes plain;
  Session* session = Opened(box, ORDER, plain, now);
  if (!session)
    return Refuse(exchange, Refusal::SESSION);
  const uint64_t n = session->in - 1;
  const auto message = Unfill(plain);
  if (!message)
    return Refuse(exchange, Refusal::FORM);
  if (session->stranger)
    return Compare(*session, exchange, *message, now);

  const auto result = [&](Result r) { AnswerWith(*session, exchange, n, r); };
  if (message->size() == 1 && (*message)[0] == LEAVE)
  {
    result(Result::DONE);
    return DropPhone(PhoneId(session->phone), "left");
  }
  auto order = ParseOrder(*message);
  if (!order)
    return Refuse(exchange, Refusal::FORM);
  const Phone* phone = m_phones.Find(session->phone);
  if (!phone || !May(phone->level, order->op))
    return result(Result::LEVEL);
  if (order->op == Op::MORE || order->op == Op::MORE_OF)
  {
    // (the first four bytes of the number are enough to tell the few that there are; without one, it is the last)
    auto& rests = session->rests;
    const auto rest = order->op == Op::MORE ? rests.end() - (rests.empty() ? 0 : 1)
                                            : std::ranges::find_if(rests, [&order](const Rest& one)
                                                                   { return static_cast<int32_t>(one.of & INT32_MAX) == order->number; });
    return rest == rests.end() ? result(Result::NOTHING) : AnswerWithRest(*session, exchange, n, rest);
  }
  if (order->op == Op::UPLOAD && !m_host.TakesFiles())
    return result(Result::NOTHING);
  if (order->op == Op::UPLOAD)
  {
    // (one file at a time, from its beginning: the first piece leaves the one before)
    const auto at = static_cast<size_t>(order->number);
    if (at == 0)
      session->upload = Bytes(); // (and its memory)
    if (at != session->upload.size() || at + order->piece.size() > MOST_UPLOAD)
      return result(Result::NOT_THAT);
    size_t kept = order->piece.size();
    for (const auto& s : m_sessions)
      kept += s->upload.size();
    if (kept > MOST_KEPT)
      return result(Result::BUSY);
    session->uploadAt = now;
    session->upload.insert(session->upload.end(), order->piece.begin(), order->piece.end());
    return result(Result::DONE);
  }
  const bool live = order->op == Op::LIVE;
  // (of those that wait for something new there is one: another one is of a page that shows something else now)
  if (live && session->live)
    Done(session->live, Result::NOTHING);
  if (!live && session->waiting >= MOST_WAITING)
    return result(Result::BUSY);
  if (const uint32_t most = FindRule(static_cast<uint8_t>(order->op))->takes)
  {
    order->file = std::make_shared<const Bytes>(std::exchange(session->upload, {}));
    if (order->file->size() > most)
      return result(Result::NOT_THAT);
  }
  order->level = phone->level;
  order->from = phone->id;
  order->by = phone->name;
  const uint64_t ticket = ++m_ticket;
  if (live)
    session->live = ticket;
  else
    ++session->waiting;
  m_waiting[ticket] = {session->sid, exchange, n};
  m_host.Carry(ticket, phone->level, *order);
}

void CChannel::AnswerWith(Session& session, uint32_t exchange, uint64_t n, Result result)
{
  Answer(session, exchange, AsView("j{\"re\":" + std::to_string(n) + ",\"result\":\"" + ResultName(result) + "\"}"));
}

//! The next piece of what this phone asked for
void CChannel::AnswerWithRest(Session& session, uint32_t exchange, uint64_t n, std::vector<Rest>::iterator rest)
{
  const size_t size = std::min(rest->data.size() - rest->at, MOST_PACKET - 64);
  const bool more = rest->at + size < rest->data.size();
  Bytes plain{'d'};
  plain.reserve(10 + size);
  Put(plain, n);
  plain.push_back(more ? 1 : 0);
  const auto from = rest->data.begin() + static_cast<std::ptrdiff_t>(rest->at);
  plain.insert(plain.end(), from, from + static_cast<std::ptrdiff_t>(size));
  rest->at += size;
  rest->since = m_now;
  if (!more)
    session.rests.erase(rest);
  Answer(session, exchange, plain);
}

void CChannel::Done(uint64_t ticket, Result result, Bytes&& given, What what)
{
  const auto waiting = m_waiting.find(ticket);
  if (waiting == m_waiting.end())
    return;
  const Waiting order = waiting->second;
  m_waiting.erase(waiting);
  if (order.line)
    return AnswerLine(order.exchange, result);
  Session* session = Find(order.sid);
  if (!session)
    return Refuse(order.exchange, Refusal::SESSION);
  if (session->live == ticket)
    session->live = 0;
  else
    --session->waiting;
  if (result == Result::DONE && what == What::DATA && given.size() <= MOST_DATA)
  {
    // (one that a page did not ask for to its end, as it does when it is cut, leaves its place)
    if (session->rests.size() >= MOST_RESTS)
      session->rests.erase(session->rests.begin());
    session->rests.push_back({order.n, std::move(given), 0, m_now});
    return AnswerWithRest(*session, order.exchange, order.n, session->rests.end() - 1);
  }
  if (result == Result::DONE && !given.empty() && given.size() <= MOST_PACKET - 64)
  {
    Bytes plain{'i'};
    Put(plain, order.n);
    plain.insert(plain.end(), given.begin(), given.end());
    return Answer(*session, order.exchange, plain);
  }
  AnswerWith(*session, order.exchange, order.n, result);
}

// ---------------------------------------------------------------------------------------------- what the phones are told

// ---------------------------------------------------------------------------------------------- home automation

void CChannel::AnswerLine(uint32_t exchange, Result result)
{
  Send(REPLY, exchange, AsView(std::string(ResultName(result)) + "\n"));
}

void CChannel::Act(uint32_t exchange, View box, int64_t now)
{
  const auto line = ParseLine({reinterpret_cast<const char*>(box.data()), box.size()});
  const ActionKey* key = line ? m_phones.FindKey(line->key) : nullptr;
  Key mac{}, theirs{};
  // (one answer for all that is not of a key: it says nothing to who tries)
  const auto no = [&] { return Send(REPLY, exchange, AsView("no\n")); };
  if (!key || !Unhex(line->mac, theirs) || !CRYPTO::HmacSha256(key->secret, {AsView(line->of)}, mac) ||
      !CRYPTO::Same(mac, theirs))
    return no();
  const int64_t time = m_host.Time();
  if (time < CLOCK_IS_SET || line->time < time - LINE_SECONDS || line->time > time + LINE_SECONDS)
    return Send(REPLY, exchange, AsView("clock\n"));
  std::erase_if(m_lines, [now](const auto& one) { return one.second <= now; });
  if (m_lines.contains(std::string(line->mac)))
    return Send(REPLY, exchange, AsView("again\n"));
  if (m_lines.size() >= MOST_LINES)
    return AnswerLine(exchange, Result::BUSY);
  m_lines[std::string(line->mac)] = now + 2 * LINE_SECONDS * 1000 + 1000;
  const auto action = FindAction(line->action);
  if (!action || std::ranges::find(key->may, line->action) == key->may.end())
    return AnswerLine(exchange, Result::LEVEL);
  Order order;
  order.op = action->op;
  order.number = action->number;
  // (a moment was chosen, with what is in it, by who made the key)
  order.level = action->op == Op::MOMENT ? Level::PICTURE : Level::REMOTE;
  order.by = key->name;
  const uint64_t ticket = ++m_ticket;
  m_waiting[ticket] = {{}, exchange, 0, true};
  m_host.Carry(ticket, order.level, order);
}

bool CChannel::AddKey(const ActionKey& key)
{
  if (!m_phones.AddKey(key))
    return false;
  m_host.PhonesChanged();
  return true;
}

void CChannel::RemoveKey(const std::string& id)
{
  if (m_phones.RemoveKey(id))
    m_host.PhonesChanged();
}

void CChannel::Stream(uint32_t exchange, View box, int64_t now)
{
  Bytes plain;
  Session* session = Opened(box, LISTEN, plain, now);
  const auto message = session ? Unfill(plain) : std::nullopt;
  if (!message || !message->empty() || (session->stranger && !session->compared))
    return Refuse(exchange, session ? Refusal::FORM : Refusal::SESSION);
  // (one at a time: the one before is a connection that died without a word)
  if (session->stream != NO_EXCHANGE)
    Send(END, session->stream, {});
  session->stream = exchange;
  session->told.clear();
  session->me.clear();
  session->said = now;
  if (!session->stranger)
    return Update(*session, now);
  Say(*session, "{\"asked\":true}", now);
  // (with a key there is nobody who takes his time: the answer comes at once, and it is there to hear it)
  if (m_window && m_window->byKey && m_window->sid == session->sid && !m_window->asked)
  {
    m_window->asked = true;
    m_host.Ask(*m_window->candidate);
  }
}

void CChannel::Tell(std::string_view section, Level least, std::string json, std::optional<std::pair<Level, std::string>> more)
{
  // (one that does not go in a packet, or is nothing, would take the rest with it: nobody is told that one)
  for (std::string* one : {&json, more ? &more->second : &json})
    if (one->empty() || one->size() > MOST_SAID - MOST_NAME)
      *one = "null";
  Section& s = m_sections[std::string(section)];
  if (s.revision && s.json == json && s.least == least && s.more == more)
    return;
  s.json = std::move(json);
  s.more = std::move(more);
  s.least = least;
  s.revision = ++m_revision;
}

//! What changed since this session was told: in one message, or as many as it takes
void CChannel::Update(Session& session, int64_t now)
{
  const Phone* phone = m_phones.Find(session.phone);
  if (session.stream == NO_EXCHANGE || session.stranger || !phone)
    return;
  std::string out;
  const auto add = [&](std::string_view name, std::string_view json)
  {
    const std::string key = JsonString(name);
    if (!out.empty() && out.size() + key.size() + json.size() + 3 > MOST_SAID)
      Say(session, std::exchange(out, {}) + "}", now);
    out += out.empty() ? "{" : ",";
    out += key;
    out += ':';
    out += json;
  };
  std::string me =
      "{\"level\":" + std::to_string(static_cast<int>(phone->level)) + ",\"name\":" + JsonString(phone->name);
  // (a guest knows from the beginning when it ends)
  if (phone->level == Level::GUEST && phone->since >= CLOCK_IS_SET)
    me += ",\"until\":" + std::to_string(phone->since + GUEST_LASTS);
  me += "}";
  if (me != session.me)
  {
    add("me", me);
    // (the clock of the times in what it is told, so that it can work out how far a film is by itself)
    add("clock", std::to_string(now));
    session.me = me;
  }
  for (const auto& [name, section] : m_sections)
  {
    const auto told = session.told.find(name);
    if (phone->level < section.least)
    {
      // (what it may not know any longer goes from its screen too)
      if (told != session.told.end())
      {
        add(name, "null");
        session.told.erase(told);
      }
    }
    else
    {
      const bool more = section.more && phone->level >= section.more->first;
      if (const uint64_t revision = 2 * section.revision + more; told == session.told.end() || told->second != revision)
      {
        add(name, more ? section.more->second : section.json);
        session.told[name] = revision;
      }
    }
  }
  if (!out.empty())
    Say(session, out + "}", now);
  else if (now - session.said >= PULSE_MS)
    Say(session, "{}", now);
}

void CChannel::Flush(int64_t now)
{
  m_now = now;
  for (const auto& session : m_sessions)
    Update(*session, now);
}

bool CChannel::Listened() const
{
  return std::ranges::any_of(m_sessions, [](const auto& s) { return !s->stranger && s->stream != NO_EXCHANGE; });
}

// ---------------------------------------------------------------------------------------------- letting a phone in

std::optional<std::array<uint8_t, 16>> CChannel::OpenWindow(int64_t now)
{
  CloseWindow();
  Window window;
  if ((!m_phones.HasKey() && !m_phones.MakeKey()) || !CRYPTO::Random(window.secret))
    return std::nullopt;
  m_host.PhonesChanged();
  window.until = now + WINDOW_MS;
  m_window = window;
  m_now = now;
  return m_window->secret;
}

bool CChannel::OpenWindow(const std::array<uint8_t, 16>& secret)
{
  CloseWindow();
  if (!m_phones.HasKey() && !m_phones.MakeKey())
    return false;
  Window window;
  window.secret = secret;
  window.byKey = true;
  m_window = window;
  CRYPTO::Wipe(window.secret);
  return true;
}

void CChannel::CloseWindow()
{
  if (!m_window)
    return;
  const bool asked = m_window->candidate.has_value();
  const SessionId sid = m_window->sid;
  CRYPTO::Wipe(m_window->secret);
  m_window.reset();
  m_meetings.clear();
  if (asked)
    Drop(sid, "no");
}

int64_t CChannel::WindowLeft(int64_t now) const
{
  return m_window ? std::max<int64_t>(0, m_window->until - now) : 0;
}

//! The phone that asked went away: one try for each time that the window is opened. Of who tries again with a key there is
//! nothing to be afraid of: its secret is not a number of six digits
void CChannel::DropCandidate()
{
  if (!m_window || !m_window->candidate)
    return;
  if (m_window->byKey)
  {
    m_window->candidate.reset();
    m_window->asked = false;
    Drop(SessionId(m_window->sid), "no");
  }
  else
    CloseWindow();
  m_host.CandidateGone();
}

void CChannel::Meet(uint32_t exchange, View box, bool scanned, int64_t now)
{
  // One phone for each time the window is opened; but who read the code on the TV goes before who only wrote the
  // address, which anybody in the network could.
  if (!m_window || (m_window->byKey && !scanned) || (m_window->candidate && (m_window->candidate->scanned || !scanned)))
    return Refuse(exchange, Refusal::CLOSED);
  if (!scanned && !HandshakeAllowed(m_numbers, now))
    return Refuse(exchange, Refusal::BUSY);
  Key psk{};
  if (scanned && !SecretKey(m_window->secret, psk))
    return Refuse(exchange, Refusal::BUSY);
  Meeting meeting;
  meeting.handshake =
      std::make_unique<CHandshake>(scanned ? CHandshake::Pattern::XXPSK0 : CHandshake::Pattern::XX, false,
                                   AsView(PROLOGUE), m_phones.Own(), nullptr, scanned ? &psk : nullptr);
  CRYPTO::Wipe(psk);
  meeting.scanned = scanned;
  meeting.since = now;
  Bytes payload, message;
  if (!meeting.handshake->Read(box, payload) || !payload.empty())
    return Refuse(exchange, scanned ? Refusal::CLOSED : Refusal::FORM);
  // (of those with the code only what comes next is work, and what did not open is of somebody who does not have it)
  if (scanned && !HandshakeAllowed(m_codes, now))
    return Refuse(exchange, Refusal::BUSY);
  if (!CRYPTO::Random(meeting.sid) || !meeting.handshake->Write({}, message))
    return Refuse(exchange, Refusal::BUSY);
  Bytes reply{MEET_BACK};
  reply.insert(reply.end(), meeting.sid.begin(), meeting.sid.end());
  reply.insert(reply.end(), message.begin(), message.end());
  if (m_meetings.size() >= MOST_MEETINGS)
  {
    // (those that read the code are not thrown out by those that did not)
    const auto old = std::ranges::min_element(m_meetings, {}, [](const Meeting& m) { return std::pair(m.scanned, m.since); });
    if (old->scanned && !scanned)
      return Refuse(exchange, Refusal::BUSY);
    m_meetings.erase(old);
  }
  m_meetings.push_back(std::move(meeting));
  Send(REPLY, exchange, reply);
}

void CChannel::Name(uint32_t exchange, View box, int64_t now)
{
  SessionId sid;
  if (box.size() < sid.size() || box.size() > MOST_NAME + 128)
    return Refuse(exchange, Refusal::FORM);
  std::copy_n(box.begin(), sid.size(), sid.begin());
  const auto found = std::ranges::find_if(m_meetings, [&sid](const Meeting& m) { return m.sid == sid; });
  if (!m_window || found == m_meetings.end())
    return Refuse(exchange, Refusal::CLOSED);
  const Meeting meeting = std::move(*found);
  m_meetings.erase(found);
  if (m_window->candidate && (m_window->candidate->scanned || !meeting.scanned))
    return Refuse(exchange, Refusal::CLOSED);
  Bytes name;
  std::optional<CHandshake::Keys> keys;
  if (!meeting.handshake->Read(box.subspan(sid.size()), name) || name.size() > MOST_NAME ||
      !(keys = meeting.handshake->Split()))
    return Refuse(exchange, Refusal::FORM);
  Key commitment{};
  Key nonce{};
  if (!CRYPTO::Random(nonce) || !Commitment(keys->hash, nonce, commitment))
    return Refuse(exchange, Refusal::BUSY);

  // it takes the place of one that only wrote the address
  if (m_window->candidate)
    Drop(SessionId(m_window->sid), "no");
  // (beside the sessions of the phones that are in: they do not push it out, nor it them)
  auto session = std::make_unique<Session>();
  session->sid = sid;
  session->keys = *keys;
  session->used = now;
  session->stranger = true;
  session->ownNonce = nonce;
  m_window->sid = sid;
  m_window->pub = meeting.handshake->Remote();
  m_window->asked = false;
  Candidate candidate;
  candidate.serial = ++m_serial;
  candidate.name = CleanName(std::string_view(reinterpret_cast<const char*>(name.data()), name.size()));
  candidate.scanned = meeting.scanned;
  m_window->candidate = candidate;
  m_sessions.push_back(std::move(session));
  Bytes plain{'c'};
  plain.insert(plain.end(), commitment.begin(), commitment.end());
  Answer(*m_sessions.back(), exchange, plain);
}

//! The phone's own nonce, once it has Kodi's commitment: now Kodi's, and the number on both
void CChannel::Compare(Session& session, uint32_t exchange, View message, int64_t now)
{
  if (!m_window || !m_window->candidate || m_window->sid != session.sid || session.compared ||
      message.size() != 1 + session.ownNonce.size() || message[0] != NONCE)
    return Refuse(exchange, Refusal::FORM);
  session.compared = true;
  m_window->candidate->number = NumberOf(session.keys.hash, message.subspan(1), session.ownNonce);
  m_window->asked = !m_window->byKey;
  m_window->until = now + WINDOW_MS;
  Bytes plain{'n'};
  plain.insert(plain.end(), session.ownNonce.begin(), session.ownNonce.end());
  Answer(session, exchange, plain);
  if (m_window->asked)
    m_host.Ask(*m_window->candidate);
}

bool CChannel::Answer(uint64_t serial, std::optional<Level> level)
{
  if (!m_window || !m_window->asked || !m_window->candidate || m_window->candidate->serial != serial)
    return false;
  bool in = false;
  Session* session = Find(m_window->sid);
  if (session && level && m_phones.Add(m_window->pub, m_window->candidate->name, *level, m_host.Time()))
  {
    // (what it could do before as the phone that it was, if it was one, was with another permission)
    const PhoneId id = IdOf(m_window->pub);
    Say(*session, "{\"in\":" + std::to_string(static_cast<int>(*level)) + "}", m_now);
    const SessionId sid = session->sid;
    m_window->candidate.reset();
    Drop(sid, nullptr);
    std::vector<SessionId> before;
    for (const auto& s : m_sessions)
      if (s->phone == id && !s->stranger)
        before.push_back(s->sid);
    for (const SessionId& s : before)
      Drop(s, "other");
    m_host.PhonesChanged();
    in = true;
  }
  CloseWindow();
  return in;
}

// ---------------------------------------------------------------------------------------------- the end of a session

//! why: said to who listens; none: nothing is said
void CChannel::Drop(const SessionId& sid, const char* why)
{
  const auto found = std::ranges::find_if(m_sessions, [&sid](const auto& s) { return s->sid == sid; });
  if (found == m_sessions.end())
    return;
  // (off the list first: nothing else is said in it)
  const std::unique_ptr<Session> session = std::move(*found);
  m_sessions.erase(found);
  if (session->stream != NO_EXCHANGE)
  {
    if (why)
      Say(*session, std::string("{\"bye\":\"") + why + "\"}", m_now);
    Send(END, session->stream, {});
  }
}

void CChannel::DropPhone(const PhoneId& which, const char* why)
{
  // (it may be that of one of the sessions that end here)
  const PhoneId id = which;
  std::vector<SessionId> sessions;
  for (const auto& s : m_sessions)
    if (s->phone == id && !s->stranger)
      sessions.push_back(s->sid);
  for (const SessionId& sid : sessions)
    Drop(sid, why);
  m_hellos.erase(id);
  if (m_phones.Remove(id))
    m_host.PhonesChanged();
}

void CChannel::Remove(const PhoneId& id)
{
  DropPhone(PhoneId(id), "removed");
}

void CChannel::RemoveAll(const char* why)
{
  while (!m_phones.All().empty())
    DropPhone(PhoneId(m_phones.All().front().id), why);
}

void CChannel::SetLevel(const PhoneId& id, Level level)
{
  if (!m_phones.SetLevel(id, level, m_host.Time()))
    return;
  m_host.PhonesChanged();
  Flush(m_now);
}

void CChannel::SetName(const PhoneId& id, std::string_view name)
{
  if (!m_phones.SetName(id, name))
    return;
  m_host.PhonesChanged();
  Flush(m_now);
}

void CChannel::Tick(int64_t now)
{
  m_now = now;
  std::erase_if(m_meetings, [now](const Meeting& m) { return now - m.since >= HANDSHAKE_MS; });
  if (m_window)
  {
    Session* session = m_window->candidate ? Find(m_window->sid) : nullptr;
    // who asks has to go on, and to stay: without its stream it is not there
    if (m_window->candidate && (!session || (session->stream == NO_EXCHANGE && now - session->used >= HANDSHAKE_MS)))
      DropCandidate();
    else if (!m_window->byKey && now >= m_window->until)
    {
      const bool asked = m_window->candidate.has_value();
      CloseWindow();
      if (asked)
        m_host.CandidateGone();
    }
  }
  std::vector<SessionId> old;
  std::vector<PhoneId> ended;
  for (const auto& s : m_sessions)
  {
    if (s->stranger)
      continue;
    if (s->stream == NO_EXCHANGE && now - s->used >= (s->proved ? UNUSED_MS : HANDSHAKE_MS))
      old.push_back(s->sid);
    else if (const Phone* phone = m_phones.Find(s->phone))
    {
      // who listens uses it
      if (s->stream != NO_EXCHANGE && phone->level != Level::GUEST && m_phones.Used(s->phone, m_host.Time()))
        m_host.PhonesChanged();
      if (HasEnded(*phone, m_host.Time(), m_host.Watching()))
        ended.push_back(s->phone);
    }
  }
  for (const SessionId& sid : old)
    Drop(sid, nullptr);
  for (const PhoneId& id : ended)
    DropPhone(id, "ended");
  for (const auto& s : m_sessions)
  {
    // (a file that did not go on, and that no order took)
    if (!s->upload.empty() && now - s->uploadAt >= UNUSED_MS)
      s->upload = Bytes();
    std::erase_if(s->rests, [now](const Rest& rest) { return now - rest.since >= REST_MS; });
    if (now - s->said >= PULSE_MS)
      s->stranger ? Say(*s, "{}", now) : Update(*s, now);
  }
}

std::optional<int64_t> CChannel::NextTick(int64_t now) const
{
  std::optional<int64_t> next;
  const auto by = [&next](int64_t when) { next = next ? std::min(*next, when) : when; };
  if (m_window && !m_window->byKey)
    by(m_window->until);
  for (const Meeting& m : m_meetings)
    by(m.since + HANDSHAKE_MS);
  for (const auto& s : m_sessions)
    by(s->stream != NO_EXCHANGE ? s->said + PULSE_MS : s->used + (s->proved ? UNUSED_MS : HANDSHAKE_MS));
  if (!next)
    return std::nullopt;
  return std::max<int64_t>(0, *next - now);
}

} // namespace HADESWEB
