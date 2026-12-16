/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEChannelInfo.h"
#include "AEPackIEC61937.h"

#include <list>
#include <stdint.h>
#include <vector>

class CAEStreamInfo;

class CAEBitstreamPacker
{
public:
  CAEBitstreamPacker();
  ~CAEBitstreamPacker();

  void Pack(CAEStreamInfo &info, uint8_t* data, int size);
  bool PackPause(CAEStreamInfo& info, double millis, bool iecBursts);
  //! Clears what was packed; that a frame of the stream was packed is kept (HasPackedAudio())
  void Reset();
  //! Hades: whether a frame of the stream was packed since the packer was made (a pause of zeros
  //! does not change it)
  bool HasPackedAudio() const { return m_packedAudio; }
  uint8_t* GetBuffer();
  unsigned int GetSize() const;
  static unsigned int GetOutputRate(const CAEStreamInfo& info);
  static CAEChannelInfo GetOutputChannelMap(const CAEStreamInfo& info);

private:
  void PackDTSHD(CAEStreamInfo &info, uint8_t* data, int size);

  std::vector<uint8_t> m_dtsHD;
  unsigned int m_dtsHDSize = 0;

  unsigned int  m_dataSize = 0;
  uint8_t       m_packedBuffer[MAX_IEC61937_PACKET];
  double m_pauseDuration = 0;
  bool m_pauseBursts = false; // (Hades) the last pause is pause bursts, not zeros
  bool m_packedAudio = false; // (Hades)
};

