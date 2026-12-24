/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "utils/DisplayIdentity.h"

#include <string>
#include <vector>

typedef std::vector<unsigned int> AESampleRateList;
typedef std::vector<enum AEDataFormat> AEDataFormatList;
typedef std::vector<CAEStreamInfo::DataType> AEDataTypeList;

enum AEDeviceType {
  AE_DEVTYPE_PCM,
  AE_DEVTYPE_IEC958,
  AE_DEVTYPE_HDMI,
  AE_DEVTYPE_DP
};

/**
 * This classt provides the details of what the audio output hardware is capable of
 */
class CAEDeviceInfo
{
public:
  std::string m_deviceName;	/* the driver device name */
  std::string m_displayName;	/* the friendly display name */
  std::string m_displayNameExtra;	/* additional display name info, ie, monitor name from ELD */
  enum AEDeviceType m_deviceType;	/* the device type, PCM, IEC958 or HDMI */
  CAEChannelInfo m_channels;		/* the channels the device is capable of rendering */
  AESampleRateList m_sampleRates;	/* the samplerates the device is capable of rendering */
  AEDataFormatList m_dataFormats;	/* the dataformats the device is capable of rendering */
  AEDataTypeList m_streamTypes;

  bool m_wantsIECPassthrough;           /* if sink supports passthrough encapsulation is done when set to true */

  bool m_onlyPassthrough{false}; // sink only only should be used for passthrough (audio PT device)
  bool m_onlyPCM{false}; // sink only should be used for PCM (audio device)

  //! Whether a display is attached to an HDMI or DisplayPort output, for the sinks that can tell.
  //! ABSENT is positive knowledge (the driver publishes the display's audio capabilities, and
  //! there are none); an output whose driver says nothing stays UNKNOWN.
  enum class Display
  {
    UNKNOWN,
    ABSENT,
    PRESENT,
  };
  Display m_display{Display::UNKNOWN};

  //! Hades: the most channels of linear PCM that the display of an HDMI or DisplayPort output
  //! takes, by its audio data (ELD; AE::PCM::MaxChannelsOfEld()); 0 when not known
  unsigned int m_maxPcmChannels{0};
  //! Hades: the most channels of Dolby Digital and of Dolby Digital Plus that it declares; 0, none
  unsigned int m_maxAc3Channels{0};
  unsigned int m_maxEac3Channels{0};
  //! Hades: the most bits per sample of linear PCM that it declares (AE::PCM::MaxBitsOfSads()); 0
  //! when not known
  unsigned int m_maxPcmBits{0};
  //! Hades: the sample rates of linear PCM that it declares (AE::PCM::PcmRatesOfSads(): the bits of
  //! AE::PCM::SAD_RATES); 0 when not known
  unsigned int m_maxPcmRates{0};
  //! Hades: who the display of an HDMI or DisplayPort output is, by its audio data (ELD:
  //! KODI::UTILS::IdentityOfEld()); maker 0 when not known
  KODI::UTILS::DisplayIdentity m_displayIdentity;
  //! Hades: its ELD as ALSA gave it (empty when it has none), for what the display or receiver
  //! declares of its speakers (KODI::UTILS::SPEAKER_PLAN::AudioOfEld())
  std::vector<uint8_t> m_eld;

  //! Hades: where the sound card of the output is, for the windowing system, which keeps on the
  //! graphics output whose sound is in use (KODI::UTILS::CSoundOutputsInUse): the PCI address of
  //! the device of the card ("0000:01:00.1"; CAESinkALSA, from sysfs), empty when not known
  std::string m_cardDevice;
  //! Hades: the PCI addresses of the devices that the card's device is a consumer of (the device
  //! link that the i915 audio component adds from an Intel HD Audio controller to the graphics)
  std::vector<std::string> m_cardSuppliers;
  //! Hades: the card is a USB device, a USB sound card (CAESinkALSA, from sysfs): AR glasses on USB-C
  //! play their sound so (ActiveAE::INTERNAL::UsbOutputOfDisplay())
  bool m_cardOnUsb{false};
  //! Hades: whether the PCM of the output has an ELD control, which ALSA gives the PCMs of HDMI
  //! and DisplayPort outputs: YES, it plays to a graphics output; NO, it does not; UNKNOWN where
  //! it could not be asked (no card or no PCM device known, or a sink that is not ALSA)
  enum class DisplayPcm
  {
    UNKNOWN,
    NO,
    YES,
  };
  DisplayPcm m_displayPcm{DisplayPcm::UNKNOWN};

  operator std::string();
  static std::string DeviceTypeToString(enum AEDeviceType deviceType);
  std::string GetFriendlyName() const;
  std::string ToDeviceString(const std::string& driver) const;
};

typedef std::vector<CAEDeviceInfo> AEDeviceInfoList;
