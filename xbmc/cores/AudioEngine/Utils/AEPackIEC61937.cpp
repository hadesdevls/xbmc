/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPackIEC61937.h"

#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string.h>

#define IEC61937_PREAMBLE1  0xF872
#define IEC61937_PREAMBLE2  0x4E1F

namespace
{
// Hades: a frame of `size` bytes, rounded up to a whole word as it is packed, fits the payload of a
// burst of `burst` bytes (the burst less its preamble), and the burst fits the destination
// (MAX_IEC61937_PACKET). Otherwise the byte swap writes past the payload and the padding after it
// gets an unsigned length that wraps to about 4 GB. Frame sizes come from a stream parser, so a
// damaged or misread header is enough. An assert() stood for this in three packers: out of a
// release build, and against the whole burst, which lets the last IEC61937_DATA_OFFSET bytes past.
// A frame that does not fit is dropped (0, as PackDTS() says of a stream it cannot pack), and said
// once for each size and burst: a damaged stream repeats it at every frame, on the audio thread.
bool FrameFitsBurst(unsigned int size, unsigned int burst, const char* packer)
{
  if (burst <= MAX_IEC61937_PACKET && burst >= IEC61937_DATA_OFFSET &&
      size + (size & 0x1) <= burst - IEC61937_DATA_OFFSET)
    return true;

  static std::atomic<uint64_t> lastSaid{0};
  const uint64_t said = (static_cast<uint64_t>(burst) << 32) | size;
  if (lastSaid.exchange(said) != said)
    CLog::Log(LOGERROR, "CAEPackIEC61937::{} - {} byte frame does not fit a {} byte burst, dropped",
              packer, size, burst);
  return false;
}
} // namespace

inline void SwapEndian(uint16_t* dst, const uint16_t* src, unsigned int size)
{
  for (unsigned int i = 0; i < size; ++i, ++dst, ++src)
    *dst = ((*src & 0xFF00) >> 8) | ((*src & 0x00FF) << 8);
}

// Hades: byte-swaps the 16-bit words of a frame of `size` bytes into dst (which may be src) and
// returns the size written, rounded up to a whole word. A frame of an odd size ends in half a word:
// its last byte is swapped with a zero, as the byte after the frame is not the frame's to read.
inline unsigned int SwapEndianFrame(uint8_t* dst, const uint8_t* src, unsigned int size)
{
  const uint8_t last = (size & 0x1) ? src[size - 1] : 0;
  SwapEndian(reinterpret_cast<uint16_t*>(dst), reinterpret_cast<const uint16_t*>(src), size >> 1);
  if (size & 0x1)
  {
    dst[size - 1] = 0;
    dst[size] = last;
    ++size;
  }
  return size;
}

int CAEPackIEC61937::PackAC3(uint8_t *data, unsigned int size, uint8_t *dest)
{
  if (!FrameFitsBurst(size, OUT_FRAMESTOBYTES(AC3_FRAME_SIZE), "PackAC3"))
    return 0;
  struct IEC61937Packet *packet = (struct IEC61937Packet*)dest;

  packet->m_preamble1 = IEC61937_PREAMBLE1;
  packet->m_preamble2 = IEC61937_PREAMBLE2;
  packet->m_length    = size << 3;

  if (data == NULL)
    data = packet->m_data;
#ifdef __BIG_ENDIAN__
  else
    memcpy(packet->m_data, data, size);
#else

  int bitstream_mode  = data[5] & 0x7;
  packet->m_type      = IEC61937_TYPE_AC3 | (bitstream_mode << 8);

  size = SwapEndianFrame(packet->m_data, data, size);
#endif

  memset(packet->m_data + size, 0, OUT_FRAMESTOBYTES(AC3_FRAME_SIZE) - IEC61937_DATA_OFFSET - size);
  return OUT_FRAMESTOBYTES(AC3_FRAME_SIZE);
}

int CAEPackIEC61937::PackEAC3(uint8_t *data, unsigned int size, uint8_t *dest)
{
  if (!FrameFitsBurst(size, OUT_FRAMESTOBYTES(EAC3_FRAME_SIZE), "PackEAC3"))
    return 0;
  struct IEC61937Packet *packet = (struct IEC61937Packet*)dest;

  packet->m_preamble1 = IEC61937_PREAMBLE1;
  packet->m_preamble2 = IEC61937_PREAMBLE2;
  packet->m_type      = IEC61937_TYPE_EAC3;
  packet->m_length    = size;

  if (data == NULL)
    data = packet->m_data;
#ifdef __BIG_ENDIAN__
  else
    memcpy(packet->m_data, data, size);
#else
  size = SwapEndianFrame(packet->m_data, data, size);
#endif

  memset(packet->m_data + size, 0, OUT_FRAMESTOBYTES(EAC3_FRAME_SIZE) - IEC61937_DATA_OFFSET - size);
  return OUT_FRAMESTOBYTES(EAC3_FRAME_SIZE);
}

int CAEPackIEC61937::PackDTS_512(uint8_t *data, unsigned int size, uint8_t *dest, bool littleEndian)
{
  return PackDTS(data, size, dest, littleEndian, OUT_FRAMESTOBYTES(DTS1_FRAME_SIZE), IEC61937_TYPE_DTS1);
}

int CAEPackIEC61937::PackDTS_1024(uint8_t *data, unsigned int size, uint8_t *dest, bool littleEndian)
{
  return PackDTS(data, size, dest, littleEndian, OUT_FRAMESTOBYTES(DTS2_FRAME_SIZE), IEC61937_TYPE_DTS2);
}

int CAEPackIEC61937::PackDTS_2048(uint8_t *data, unsigned int size, uint8_t *dest, bool littleEndian)
{
  return PackDTS(data, size, dest, littleEndian, OUT_FRAMESTOBYTES(DTS3_FRAME_SIZE), IEC61937_TYPE_DTS3);
}

int CAEPackIEC61937::PackTrueHD(const uint8_t* data, unsigned int size, uint8_t* dest)
{
  if (size == 0)
    return OUT_FRAMESTOBYTES(TRUEHD_FRAME_SIZE);

  if (!FrameFitsBurst(size, OUT_FRAMESTOBYTES(TRUEHD_FRAME_SIZE), "PackTrueHD"))
    return 0;
  struct IEC61937Packet *packet = (struct IEC61937Packet*)dest;
  packet->m_preamble1 = IEC61937_PREAMBLE1;
  packet->m_preamble2 = IEC61937_PREAMBLE2;
  packet->m_type = IEC61937_TYPE_TRUEHD;
  packet->m_length = 61424;

  if (data == NULL)
    data = packet->m_data;
#ifdef __BIG_ENDIAN__
  else
    memcpy(packet->m_data, data, size);
#else
  size = SwapEndianFrame(packet->m_data, data, size);
#endif

  memset(packet->m_data + size, 0, OUT_FRAMESTOBYTES(TRUEHD_FRAME_SIZE) - IEC61937_DATA_OFFSET - size);
  return OUT_FRAMESTOBYTES(TRUEHD_FRAME_SIZE);
}

int CAEPackIEC61937::PackDTSHD(uint8_t *data, unsigned int size, uint8_t *dest, unsigned int period)
{
  unsigned int subtype;
  switch (period)
  {
    case   512: subtype = 0; break;
    case  1024: subtype = 1; break;
    case  2048: subtype = 2; break;
    case  4096: subtype = 3; break;
    case  8192: subtype = 4; break;
    case 16384: subtype = 5; break;

    default:
      return 0;
  }

  /* The payload must fit the burst, and the burst the destination buffer. Otherwise the padding
   * memset below gets a negative length, i.e. about 4 GB. Drop the burst instead. */
  const unsigned int burstsize = period << 2;
  if (!FrameFitsBurst(size, burstsize, "PackDTSHD"))
    return 0;

  struct IEC61937Packet *packet = (struct IEC61937Packet*)dest;
  packet->m_preamble1 = IEC61937_PREAMBLE1;
  packet->m_preamble2 = IEC61937_PREAMBLE2;
  packet->m_type      = IEC61937_TYPE_DTSHD | (subtype << 8);

  /* Align so that (length_code & 0xf) == 0x8. This is reportedly needed
   * with some receivers, but the exact requirement is unconfirmed. */
  packet->m_length    = ((size + 0x17) &~ 0x0f) - 0x08;

  if (data == NULL)
    data = packet->m_data;
#ifdef __BIG_ENDIAN__
  else
    memcpy(packet->m_data, data, size);
#else
  size = SwapEndianFrame(packet->m_data, data, size);
#endif

  memset(packet->m_data + size, 0, burstsize - IEC61937_DATA_OFFSET - size);
  return burstsize;
}

int CAEPackIEC61937::PackDTS(uint8_t *data, unsigned int size, uint8_t *dest, bool littleEndian,
                             unsigned int frameSize, uint16_t type)
{
  // (a frame larger than frameSize is neither sent as it is nor packed: the last case below)

  /* BE is the standard endianness, byteswap needed if LE */
  bool byteSwapNeeded = littleEndian;

#ifndef __BIG_ENDIAN__
  /* on LE systems we want LE output, byteswap needed */
  byteSwapNeeded ^= true;
#endif

  struct IEC61937Packet *packet = (struct IEC61937Packet*)dest;
  uint8_t *dataTo;

  if (size == frameSize)
  {
    /* No packing possible or needed, DTS stream is suitable for direct output */
    dataTo = dest;
  }
  else if (size <= frameSize - IEC61937_DATA_OFFSET)
  {
    /* Fits to IEC61937, perform packing */
    packet->m_preamble1 = IEC61937_PREAMBLE1;
    packet->m_preamble2 = IEC61937_PREAMBLE2;
    packet->m_type      = type;
    packet->m_length    = size << 3;

    dataTo = packet->m_data;
  }
  else
  {
    /* Stream is unsuitable for both packing and direct output */
    return 0;
  }

  if (data == NULL)
    data = dataTo;
  else if (!byteSwapNeeded)
    memcpy(dataTo, data, size);

  if (byteSwapNeeded)
    size = SwapEndianFrame(dataTo, data, size);

  if (size != frameSize)
    memset(packet->m_data + size, 0, frameSize - IEC61937_DATA_OFFSET - size);

  return frameSize;
}

int CAEPackIEC61937::PackPause(uint8_t* dest,
                               double millis,
                               unsigned int framesize,
                               unsigned int samplerate,
                               unsigned int rep_period,
                               unsigned int encodedRate)
{
  int periodInBytes = rep_period * framesize;
  // Hades: as long as the pause asked, to the frame of the output: as many pause bursts as fit,
  // and the frames left over (less than one burst) zeros, which IEC 61937 allows between bursts.
  // In whole bursts of whole ms, a pause for a frame of DTS (10.667 ms) was 10 ms long, and one
  // of 32 ms at 192 kHz could be a burst short, the division of the two falling under 1536.
  // A partial final period contains only zeros. Keep those output frames
  // even when the request fills the buffer (4096 frames of 8 channels).
  const int maxFrames = MAX_IEC61937_PACKET / static_cast<int>(framesize);
  const int frames =
      std::clamp(static_cast<int>(std::lround(millis * samplerate / 1000)), 0, maxFrames);
  const int periodsNeeded = frames / static_cast<int>(rep_period);
  uint16_t gap = static_cast<uint16_t>(std::lround(encodedRate * millis / 1000));
  memset(dest, 0, frames * framesize);
  if (periodsNeeded == 0)
    return frames * framesize;

  struct IEC61937Packet *packet = (struct IEC61937Packet*)dest;
  packet->m_preamble1 = IEC61937_PREAMBLE1;
  packet->m_preamble2 = IEC61937_PREAMBLE2;
  packet->m_type = 3;
  packet->m_length = 32;
  memset(packet->m_data, 0, periodInBytes - 8);

  for (int i=1; i<periodsNeeded; i++)
  {
    memcpy(dest+i*periodInBytes, dest, periodInBytes);
  }

  uint16_t *gapPtr = reinterpret_cast<uint16_t*>(packet->m_data);
  *gapPtr = gap;

  return frames * framesize;
}
