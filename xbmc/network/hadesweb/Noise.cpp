/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Noise.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <memory>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace HADESWEB
{
namespace
{
constexpr size_t TAG = 16;

struct Free
{
  void operator()(EVP_MD_CTX* c) const { EVP_MD_CTX_free(c); }
  void operator()(EVP_PKEY* k) const { EVP_PKEY_free(k); }
  void operator()(EVP_PKEY_CTX* c) const { EVP_PKEY_CTX_free(c); }
  void operator()(EVP_CIPHER_CTX* c) const { EVP_CIPHER_CTX_free(c); }
};

std::array<uint8_t, 12> Nonce(uint64_t n)
{
  std::array<uint8_t, 12> out{};
  for (size_t i = 0; i < 8; ++i)
    out[4 + i] = static_cast<uint8_t>(n >> (8 * i));
  return out;
}

std::string_view Name(CHandshake::Pattern pattern)
{
  switch (pattern)
  {
    case CHandshake::Pattern::KK:
      return "Noise_KK_25519_ChaChaPoly_SHA256";
    case CHandshake::Pattern::XX:
      return "Noise_XX_25519_ChaChaPoly_SHA256";
    case CHandshake::Pattern::XXPSK0:
      break;
  }
  return "Noise_XXpsk0_25519_ChaChaPoly_SHA256";
}
} // namespace

namespace CRYPTO
{
bool Random(std::span<uint8_t> out)
{
  return out.size() <= INT_MAX && RAND_bytes(out.data(), static_cast<int>(out.size())) == 1;
}

bool Sha256(std::initializer_list<View> parts, Key& out)
{
  const std::unique_ptr<EVP_MD_CTX, Free> c(EVP_MD_CTX_new());
  if (!c || EVP_DigestInit_ex(c.get(), EVP_sha256(), nullptr) != 1)
    return false;
  for (const View part : parts)
    if (EVP_DigestUpdate(c.get(), part.data(), part.size()) != 1)
      return false;
  unsigned int size = 0;
  return EVP_DigestFinal_ex(c.get(), out.data(), &size) == 1 && size == out.size();
}

bool HmacSha256(View key, std::initializer_list<View> parts, Key& out)
{
  Bytes data;
  for (const View part : parts)
    data.insert(data.end(), part.begin(), part.end());
  size_t size = 0;
  const bool made = EVP_Q_mac(nullptr, "HMAC", nullptr, "SHA256", nullptr, key.data(), key.size(),
                              data.data(), data.size(), out.data(), out.size(), &size) != nullptr;
  Wipe(data);
  return made && size == out.size();
}

bool Hkdf(View salt, View secret, std::span<Key> out)
{
  Key prk{};
  bool good = HmacSha256(salt, {secret}, prk);
  View before{};
  for (size_t i = 0; good && i < out.size(); ++i)
  {
    const uint8_t counter = static_cast<uint8_t>(i + 1);
    good = HmacSha256(prk, {before, View(&counter, 1)}, out[i]);
    before = out[i];
  }
  Wipe(prk);
  return good;
}

bool PublicKey(const Key& secret, Key& pub)
{
  const std::unique_ptr<EVP_PKEY, Free> k(
      EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, secret.data(), secret.size()));
  size_t size = pub.size();
  return k && EVP_PKEY_get_raw_public_key(k.get(), pub.data(), &size) == 1 && size == pub.size();
}

bool SharedSecret(const Key& secret, const Key& pub, Key& shared)
{
  const std::unique_ptr<EVP_PKEY, Free> own(
      EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, secret.data(), secret.size()));
  const std::unique_ptr<EVP_PKEY, Free> other(
      EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, pub.data(), pub.size()));
  if (!own || !other)
    return false;
  const std::unique_ptr<EVP_PKEY_CTX, Free> c(EVP_PKEY_CTX_new(own.get(), nullptr));
  size_t size = shared.size();
  // (OpenSSL refuses the secret of zeros that a key of low order gives; asked again here all the same)
  return c && EVP_PKEY_derive_init(c.get()) == 1 && EVP_PKEY_derive_set_peer(c.get(), other.get()) == 1 &&
         EVP_PKEY_derive(c.get(), shared.data(), &size) == 1 && size == shared.size() &&
         !Same(shared, Key{});
}

bool Seal(const Key& key, uint64_t nonce, View ad, View plain, Bytes& out)
{
  if (plain.size() > INT_MAX - TAG || ad.size() > INT_MAX)
    return false;
  const std::unique_ptr<EVP_CIPHER_CTX, Free> c(EVP_CIPHER_CTX_new());
  const auto iv = Nonce(nonce);
  const size_t at = out.size();
  out.resize(at + plain.size() + TAG);
  int size = 0;
  const bool good =
      c && EVP_EncryptInit_ex(c.get(), EVP_chacha20_poly1305(), nullptr, key.data(), iv.data()) == 1 &&
      (ad.empty() || EVP_EncryptUpdate(c.get(), nullptr, &size, ad.data(), static_cast<int>(ad.size())) == 1) &&
      (plain.empty() ||
       (EVP_EncryptUpdate(c.get(), out.data() + at, &size, plain.data(), static_cast<int>(plain.size())) == 1 &&
        static_cast<size_t>(size) == plain.size())) &&
      EVP_EncryptFinal_ex(c.get(), out.data() + at + plain.size(), &size) == 1 && size == 0 &&
      EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_AEAD_GET_TAG, TAG, out.data() + at + plain.size()) == 1;
  if (!good)
    out.resize(at);
  return good;
}

bool Open(const Key& key, uint64_t nonce, View ad, View sealed, Bytes& out)
{
  out.clear();
  if (sealed.size() < TAG || sealed.size() > INT_MAX || ad.size() > INT_MAX)
    return false;
  const std::unique_ptr<EVP_CIPHER_CTX, Free> c(EVP_CIPHER_CTX_new());
  const auto iv = Nonce(nonce);
  const size_t length = sealed.size() - TAG;
  std::array<uint8_t, TAG> tag;
  std::copy(sealed.end() - TAG, sealed.end(), tag.begin());
  // (one more than it needs, for the pointer to be one with an empty message too)
  out.resize(length + 1);
  int size = 0;
  const bool good =
      c && EVP_DecryptInit_ex(c.get(), EVP_chacha20_poly1305(), nullptr, key.data(), iv.data()) == 1 &&
      (ad.empty() || EVP_DecryptUpdate(c.get(), nullptr, &size, ad.data(), static_cast<int>(ad.size())) == 1) &&
      (!length || (EVP_DecryptUpdate(c.get(), out.data(), &size, sealed.data(), static_cast<int>(length)) == 1 &&
                   static_cast<size_t>(size) == length)) &&
      EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_AEAD_SET_TAG, TAG, tag.data()) == 1 &&
      EVP_DecryptFinal_ex(c.get(), out.data() + length, &size) == 1;
  // (nothing of a message that is not authentic leaves here)
  if (!good)
    Wipe(out);
  out.resize(good ? length : 0);
  return good;
}

bool Same(View a, View b)
{
  return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

void Wipe(std::span<uint8_t> data)
{
  if (!data.empty())
    OPENSSL_cleanse(data.data(), data.size());
}
} // namespace CRYPTO

bool KeyPair::Make()
{
  return CRYPTO::Random(secret) && CRYPTO::PublicKey(secret, pub);
}

CHandshake::CHandshake(
    Pattern pattern, bool initiator, View prologue, const KeyPair& own, const Key* remote, const Key* psk)
  : m_pattern(pattern), m_initiator(initiator), m_own(own)
{
  const View name = AsView(Name(pattern));
  if (name.size() > m_hash.size())
    m_failed = !CRYPTO::Sha256({name}, m_hash);
  else
    std::copy(name.begin(), name.end(), m_hash.begin());
  m_chain = m_hash;
  if ((pattern == Pattern::KK) != (remote != nullptr) || (pattern == Pattern::XXPSK0) != (psk != nullptr))
    m_failed = true;
  if (remote)
    m_remote = *remote;
  if (psk)
    m_psk = *psk;
  if (!MixHash(prologue))
    m_failed = true;
  // the keys known before: the initiator's first
  if (pattern == Pattern::KK &&
      (!MixHash(initiator ? m_own.pub : m_remote) || !MixHash(initiator ? m_remote : m_own.pub)))
    m_failed = true;
}

CHandshake::~CHandshake()
{
  CRYPTO::Wipe(m_psk);
  CRYPTO::Wipe(m_chain);
  CRYPTO::Wipe(m_key);
}

bool CHandshake::Fail()
{
  m_failed = true;
  return false;
}

std::vector<CHandshake::Token> CHandshake::Tokens() const
{
  if (m_pattern == Pattern::KK)
    return m_turn == 0 ? std::vector{Token::E, Token::ES, Token::SS}
                       : std::vector{Token::E, Token::EE, Token::SE};
  if (m_turn == 0)
    return m_pattern == Pattern::XXPSK0 ? std::vector{Token::PSK, Token::E} : std::vector{Token::E};
  return m_turn == 1 ? std::vector{Token::E, Token::EE, Token::S, Token::ES}
                     : std::vector{Token::S, Token::SE};
}

bool CHandshake::MixHash(View data)
{
  return CRYPTO::Sha256({m_hash, data}, m_hash);
}

bool CHandshake::MixKey(View secret)
{
  std::array<Key, 2> out;
  if (!CRYPTO::Hkdf(m_chain, secret, out))
    return false;
  m_chain = out[0];
  m_key = out[1];
  m_hasKey = true;
  m_nonce = 0;
  CRYPTO::Wipe(out[0]);
  CRYPTO::Wipe(out[1]);
  return true;
}

//! The tokens that only mix a secret in
bool CHandshake::Mix(Token token)
{
  if (token == Token::PSK)
  {
    std::array<Key, 3> out;
    if (!CRYPTO::Hkdf(m_chain, m_psk, out) || !MixHash(out[1]))
      return false;
    m_chain = out[0];
    m_key = out[2];
    m_hasKey = true;
    m_nonce = 0;
    for (Key& key : out)
      CRYPTO::Wipe(key);
    return true;
  }
  // the first letter is of the initiator's key and the second of the responder's
  const bool ownEphemeral = token == Token::EE || token == (m_initiator ? Token::ES : Token::SE);
  const bool remoteEphemeral = token == Token::EE || token == (m_initiator ? Token::SE : Token::ES);
  Key shared{};
  const bool good = CRYPTO::SharedSecret(ownEphemeral ? m_ephemeral.secret : m_own.secret,
                                         remoteEphemeral ? m_remoteEphemeral : m_remote, shared) &&
                    MixKey(shared);
  CRYPTO::Wipe(shared);
  return good;
}

bool CHandshake::EncryptAndHash(View plain, Bytes& message)
{
  const size_t at = message.size();
  if (!m_hasKey)
    message.insert(message.end(), plain.begin(), plain.end());
  else if (!CRYPTO::Seal(m_key, m_nonce++, m_hash, plain, message))
    return false;
  return MixHash(View(message).subspan(at));
}

bool CHandshake::DecryptAndHash(View sealed, Bytes& plain)
{
  if (!m_hasKey)
    plain.assign(sealed.begin(), sealed.end());
  else if (!CRYPTO::Open(m_key, m_nonce++, m_hash, sealed, plain))
    return false;
  return MixHash(sealed);
}

bool CHandshake::Write(View payload, Bytes& message)
{
  message.clear();
  if (m_failed || m_turn >= Turns() || (m_turn % 2 == 0) != m_initiator)
    return Fail();
  for (const Token token : Tokens())
  {
    if (token == Token::E)
    {
      if (!m_ephemeral.Make() || !MixHash(m_ephemeral.pub))
        return Fail();
      message.insert(message.end(), m_ephemeral.pub.begin(), m_ephemeral.pub.end());
      // (Noise, 9.2: with a psk, the ephemeral key is mixed into the key too)
      if (m_pattern == Pattern::XXPSK0 && !MixKey(m_ephemeral.pub))
        return Fail();
    }
    else if (token == Token::S ? !EncryptAndHash(m_own.pub, message) : !Mix(token))
      return Fail();
  }
  if (!EncryptAndHash(payload, message))
    return Fail();
  ++m_turn;
  return true;
}

bool CHandshake::Read(View message, Bytes& payload)
{
  payload.clear();
  if (m_failed || m_turn >= Turns() || (m_turn % 2 == 0) == m_initiator)
    return Fail();
  for (const Token token : Tokens())
  {
    if (token == Token::E)
    {
      if (message.size() < m_remoteEphemeral.size())
        return Fail();
      std::copy_n(message.begin(), m_remoteEphemeral.size(), m_remoteEphemeral.begin());
      message = message.subspan(m_remoteEphemeral.size());
      if (!MixHash(m_remoteEphemeral) || (m_pattern == Pattern::XXPSK0 && !MixKey(m_remoteEphemeral)))
        return Fail();
    }
    else if (token == Token::S)
    {
      const size_t size = m_remote.size() + (m_hasKey ? TAG : 0);
      Bytes key;
      if (message.size() < size || !DecryptAndHash(message.first(size), key) || key.size() != m_remote.size())
        return Fail();
      std::copy(key.begin(), key.end(), m_remote.begin());
      message = message.subspan(size);
    }
    else if (!Mix(token))
      return Fail();
  }
  if (!DecryptAndHash(message, payload))
    return Fail();
  ++m_turn;
  return true;
}

std::optional<CHandshake::Keys> CHandshake::Split()
{
  std::array<Key, 2> out;
  if (!Finished() || !CRYPTO::Hkdf(m_chain, {}, out))
    return std::nullopt;
  Keys keys;
  keys.toResponder = out[0];
  keys.toInitiator = out[1];
  keys.hash = m_hash;
  CRYPTO::Wipe(out[0]);
  CRYPTO::Wipe(out[1]);
  m_failed = true; // (it is used up)
  return keys;
}

} // namespace HADESWEB
