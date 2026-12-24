/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "TimingConstants.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/inputstream/demux_packet.h"

#define DMX_SPECIALID_STREAMINFO DEMUX_SPECIALID_STREAMINFO
#define DMX_SPECIALID_STREAMCHANGE DEMUX_SPECIALID_STREAMCHANGE

#ifdef __cplusplus
extern "C"
{
#endif /* __cplusplus */

  struct DemuxPacket : DEMUX_PACKET
  {
    DemuxPacket()
    {
      pData = nullptr;
      iSize = 0;
      iStreamId = -1;
      demuxerId = -1;
      iGroupId = -1;

      pSideData = nullptr;
      iSideDataElems = 0;

      pts = DVD_NOPTS_VALUE;
      dts = DVD_NOPTS_VALUE;
      duration = 0;
      dispTime = 0;
      recoveryPoint = false;

      cryptoInfo = nullptr;
    }

    //! @brief PTS offset correction applied to the PTS and DTS.
    double m_ptsOffsetCorrection{0};
    //! @brief The sum of all the corrections applied to the PTS and DTS of this packet.
    double m_ptsOffset{0};
    //! @brief Hades: the picture of this packet is decoded for the pictures that are predicted
    //! from it, and not presented (a Blu-ray picture before the IN time of its play item:
    //! DVDInputStreams/BlurayPreroll.h)
    bool decodeOnly{false};

    //! @brief Hades: FFmpeg's demuxer gives this packet as one that decoding can start at
    //! (AV_PKT_FLAG_KEY), for FFmpeg's decoders: those of formats without a frame type of their
    //! own take their key frames from it (Microsoft RLE, QuickTime Graphics, Bink and others), and
    //! some decode a key packet differently (Flash Screen Video 2, ZeroCodec, PDV, APNG).
    bool keyFrame{false};

    //! @brief Empty packet replacing input the demuxer read and dropped.
    bool m_inputDropped{false};

    //! @brief Hades: the time of this packet on the timeline of its title (a Blu-ray playlist as a
    //! reference player shows it: the time a subtitle file made for the film is timed to), less
    //! its time as the demuxer gives it (pts, else dts); DVD_NOPTS_VALUE where the input does not
    //! know it. With the disc's menus the packets keep the clock of their clip, and the two differ.
    double titleShift{DVD_NOPTS_VALUE};

    //! @brief Hades: the times of this packet as the demuxer gave it, when the player took them away because
    //! it does not know yet whether they jumped (CVideoPlayer::CheckContinuity()); DVD_NOPTS_VALUE otherwise:
    //! then they are pts and dts with m_ptsOffset added. For what has to know which picture of the stream
    //! this is, and not when it is shown (DVDCodecs/Video/DVPairingTime.h).
    double unsurePts{DVD_NOPTS_VALUE};
    double unsureDts{DVD_NOPTS_VALUE};
  };

#ifdef __cplusplus
} /* extern "C" */
#endif /* __cplusplus */
