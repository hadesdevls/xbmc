/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

//! Hades: the cryptography of the page for a phone. Nothing here is of its own making: X25519 (RFC 7748),
//! ChaCha20-Poly1305 (RFC 8439), SHA-256 and HMAC are OpenSSL's, and the way that two sides agree on keys with them
//! is the Noise Protocol Framework, revision 34 (CHandshake).
namespace HADESWEB
{

using Bytes = std::vector<uint8_t>;
using View = std::span<const uint8_t>;
using Key = std::array<uint8_t, 32>;

inline View AsView(std::string_view text)
{
  return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

namespace CRYPTO
{
//! \return false: there is no randomness; nothing that needs it may go on
bool Random(std::span<uint8_t> out);
bool Sha256(std::initializer_list<View> parts, Key& out);
bool HmacSha256(View key, std::initializer_list<View> parts, Key& out);
//! HKDF as Noise uses it (RFC 5869 with an empty info): two or three keys
bool Hkdf(View salt, View secret, std::span<Key> out);
bool PublicKey(const Key& secret, Key& pub);
//! \return false too where the other key gives no secret (a point of low order)
bool SharedSecret(const Key& secret, const Key& pub, Key& shared);
//! The message and its tag of 16 bytes
bool Seal(const Key& key, uint64_t nonce, View ad, View plain, Bytes& out);
bool Open(const Key& key, uint64_t nonce, View ad, View sealed, Bytes& out);
bool Same(View a, View b);
void Wipe(std::span<uint8_t> data);
} // namespace CRYPTO

//! A key pair, or half of one; the secret is wiped when it goes
struct KeyPair
{
  Key secret{};
  Key pub{};

  KeyPair() = default;
  KeyPair(const KeyPair&) = default;
  KeyPair& operator=(const KeyPair&) = default;
  ~KeyPair() { CRYPTO::Wipe(secret); }

  bool Make();
};

/*!
 * \brief A handshake of the Noise Protocol Framework with 25519, ChaChaPoly and SHA256
 *
 * KK: a phone that is known already and Kodi, both with their key; it says nothing before both have proved it.
 * XX: a phone that is not known yet; each side learns the other's key, which the number that both show vouches for.
 * XXpsk0: the same, with the secret of the QR code of the TV in the first message.
 */
class CHandshake
{
public:
  enum class Pattern
  {
    KK,
    XX,
    XXPSK0,
  };
  struct Keys
  {
    Key toResponder{};
    Key toInitiator{};
    Key hash{}; //!< of all that was said (channel binding)
    ~Keys()
    {
      CRYPTO::Wipe(toResponder);
      CRYPTO::Wipe(toInitiator);
    }
  };

  //! remote: the other side's key, where the pattern has it known (KK); psk: of XXpsk0
  CHandshake(Pattern pattern,
             bool initiator,
             View prologue,
             const KeyPair& own,
             const Key* remote,
             const Key* psk);
  ~CHandshake();
  CHandshake(const CHandshake&) = delete;
  CHandshake& operator=(const CHandshake&) = delete;

  //! The next message, which has to be this side's turn
  bool Write(View payload, Bytes& message);
  //! \return false: it is not what the other side of this handshake sends; the handshake is over
  bool Read(View message, Bytes& payload);
  bool Finished() const { return !m_failed && m_turn == Turns(); }
  //! Once it is finished
  std::optional<Keys> Split();
  const Key& Remote() const { return m_remote; }

private:
  enum class Token
  {
    E,
    S,
    EE,
    ES,
    SE,
    SS,
    PSK,
  };
  size_t Turns() const { return m_pattern == Pattern::KK ? 2 : 3; }
  std::vector<Token> Tokens() const;
  bool Mix(Token token);
  bool MixKey(View secret);
  bool MixHash(View data);
  bool EncryptAndHash(View plain, Bytes& message);
  bool DecryptAndHash(View sealed, Bytes& plain);
  bool Fail();

  Pattern m_pattern;
  bool m_initiator;
  bool m_failed{false};
  bool m_hasKey{false};
  size_t m_turn{0};
  uint64_t m_nonce{0};
  KeyPair m_own;
  KeyPair m_ephemeral;
  Key m_remote{};
  Key m_remoteEphemeral{};
  Key m_psk{};
  Key m_chain{};
  Key m_hash{};
  Key m_key{};
};

} // namespace HADESWEB
