/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AESinkALSA.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Sinks/alsa/ALSADeviceMonitor.h"
#ifndef HAVE_X11
#include "cores/AudioEngine/Sinks/alsa/ALSAHControlMonitor.h"
#endif
#include "cores/AudioEngine/Utils/AECardPlace.h"
#include "cores/AudioEngine/Utils/AEChannelsBeyondEld.h"
#include "cores/AudioEngine/Utils/AEELDParser.h"
#include "cores/AudioEngine/Utils/AEPackIEC61937.h"
#include "cores/AudioEngine/Utils/AEPcmChannels.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "platform/Platform.h"
#include "utils/StringUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cctype>
#include <limits.h>
#include <set>
#include <sstream>
#include <stdint.h>
#include <stdlib.h>
#include <string>
#include <string_view>
#include <vector>

#include <dirent.h>
#include <sys/utsname.h>

using namespace std::chrono_literals;

namespace
{
/*!
 * \brief Hades: where a sound card is, for the windowing system, which keeps on the graphics
 *        output whose sound is in use (KODI::UTILS::CSoundOutputsInUse)
 *
 * The PCI device of the card is the nearest one on the way of its device in sysfs, and onUsb says
 * whether a USB bus is on that way, between the device of the card and the PCI one (the USB
 * controller): AE::CARD_PLACE::PlaceOf(). The devices that the controller is a consumer of are the
 * links in its folder named "supplier:pci:<address>" (Linux, drivers/base/core.c,
 * devlink_add_symlinks()): the one that the i915 audio component adds to the Intel graphics
 * (intel_audio.c, device_link_add()). Only sysfs is read: no device is opened.
 */
void CardDeviceOf(int cardNr,
                  std::string& pci,
                  std::vector<std::string>& suppliers,
                  bool& onUsb)
{
  const std::string link = "/sys/class/sound/card" + std::to_string(cardNr) + "/device";
  char resolved[PATH_MAX];
  if (!realpath(link.c_str(), resolved))
    return;
  const AE::CARD_PLACE::Place place = AE::CARD_PLACE::PlaceOf(resolved);
  onUsb = place.onUsb;
  if (place.pciDevice.empty())
    return;
  pci = place.pciDevice.substr(place.pciDevice.find_last_of('/') + 1);

  if (DIR* folder = opendir(place.pciDevice.c_str()))
  {
    constexpr std::string_view PREFIX = "supplier:pci:";
    while (const dirent* entry = readdir(folder))
    {
      const std::string name = entry->d_name;
      if (name.starts_with(PREFIX) && AE::CARD_PLACE::IsPciAddress(name.substr(PREFIX.size())))
        suppliers.push_back(name.substr(PREFIX.size()));
    }
    closedir(folder);
    std::ranges::sort(suppliers);
  }
}

/*!
 * \brief Hades: whether the PCM of an output that is not named as an HDMI one has an ELD control
 *        (CAEDeviceInfo::m_displayPcm), and who its display is when it has one. Nothing else of
 *        the output is changed: what it takes stays as Kodi lists it.
 */
void AskDisplayPcm(int cardNr, int device, CAEDeviceInfo& info, snd_config_t* config)
{
  snd_ctl_t* ctlhandle = nullptr;
  const std::string hw = "hw:" + std::to_string(cardNr);
  if (snd_ctl_open_lconf(&ctlhandle, hw.c_str(), 0, config) != 0)
    return;
  snd_hctl_t* hctl = nullptr;
  if (snd_hctl_open_ctl(&hctl, ctlhandle) != 0)
  {
    snd_ctl_close(ctlhandle);
    return;
  }
  if (snd_hctl_load(hctl) == 0)
  {
    snd_ctl_elem_id_t* id;
    snd_ctl_elem_id_alloca(&id);
    memset(id, 0, snd_ctl_elem_id_sizeof());
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_PCM);
    snd_ctl_elem_id_set_name(id, "ELD");
    snd_ctl_elem_id_set_device(id, device);
    snd_hctl_elem_t* elem = snd_hctl_find_elem(hctl, id);
    info.m_displayPcm = elem ? CAEDeviceInfo::DisplayPcm::YES : CAEDeviceInfo::DisplayPcm::NO;
    snd_ctl_elem_info_t* einfo;
    snd_ctl_elem_info_alloca(&einfo);
    memset(einfo, 0, snd_ctl_elem_info_sizeof());
    snd_ctl_elem_value_t* control;
    snd_ctl_elem_value_alloca(&control);
    memset(control, 0, snd_ctl_elem_value_sizeof());
    if (elem && snd_hctl_elem_info(elem, einfo) == 0 && snd_ctl_elem_info_is_readable(einfo) &&
        snd_ctl_elem_info_get_type(einfo) == SND_CTL_ELEM_TYPE_BYTES &&
        snd_hctl_elem_read(elem, control) == 0 && snd_ctl_elem_info_get_count(einfo) > 0)
      info.m_displayIdentity = KODI::UTILS::IdentityOfEld(
          static_cast<const uint8_t*>(snd_ctl_elem_value_get_bytes(control)),
          snd_ctl_elem_info_get_count(einfo));
  }
  // (snd_hctl_close() also closes ctlhandle)
  snd_hctl_close(hctl);
}

/*!
 * rief Hades: reads or writes the "Playback Channels Beyond ELD" control of a PCM device of the
 *        HDA HDMI codec (AE::PCM::BEYOND_ELD_CONTROL, linux-9871)
 * \param write the value to write; nullptr to read it into value
 * eturn false when the card has no such control for that device, or it could not be read or
 *         written
 */
bool BeyondEldControl(int cardNr, int device, unsigned int& value, const unsigned int* write)
{
  snd_ctl_t* ctl = nullptr;
  const std::string hw = "hw:" + std::to_string(cardNr);
  if (snd_ctl_open(&ctl, hw.c_str(), 0) != 0)
    return false;
  snd_ctl_elem_value_t* control;
  snd_ctl_elem_value_alloca(&control);
  memset(control, 0, snd_ctl_elem_value_sizeof());
  snd_ctl_elem_value_set_interface(control, SND_CTL_ELEM_IFACE_PCM);
  snd_ctl_elem_value_set_name(control, AE::PCM::BEYOND_ELD_CONTROL);
  snd_ctl_elem_value_set_device(control, device);
  bool done;
  if (write)
  {
    snd_ctl_elem_value_set_integer(control, 0, *write);
    done = snd_ctl_elem_write(ctl, control) >= 0;
  }
  else
  {
    done = snd_ctl_elem_read(ctl, control) >= 0;
    if (done)
      value = static_cast<unsigned int>(std::max(0L, snd_ctl_elem_value_get_integer(control, 0)));
  }
  snd_ctl_close(ctl);
  return done;
}
} // unnamed namespace

#define ALSA_OPTIONS (SND_PCM_NO_AUTO_FORMAT | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_RESAMPLE)

#define ALSA_MAX_CHANNELS 16
static enum AEChannel LegacyALSAChannelMap[ALSA_MAX_CHANNELS + 1] = {
  AE_CH_FL      , AE_CH_FR      , AE_CH_BL      , AE_CH_BR      , AE_CH_FC      , AE_CH_LFE     , AE_CH_SL      , AE_CH_SR      ,
  AE_CH_UNKNOWN1, AE_CH_UNKNOWN2, AE_CH_UNKNOWN3, AE_CH_UNKNOWN4, AE_CH_UNKNOWN5, AE_CH_UNKNOWN6, AE_CH_UNKNOWN7, AE_CH_UNKNOWN8, /* for p16v devices */
  AE_CH_NULL
};

static enum AEChannel LegacyALSAChannelMap51Wide[ALSA_MAX_CHANNELS + 1] = {
  AE_CH_FL      , AE_CH_FR      , AE_CH_SL      , AE_CH_SR      , AE_CH_FC      , AE_CH_LFE     , AE_CH_BL      , AE_CH_BR      ,
  AE_CH_UNKNOWN1, AE_CH_UNKNOWN2, AE_CH_UNKNOWN3, AE_CH_UNKNOWN4, AE_CH_UNKNOWN5, AE_CH_UNKNOWN6, AE_CH_UNKNOWN7, AE_CH_UNKNOWN8, /* for p16v devices */
  AE_CH_NULL
};

static enum AEChannel ALSAChannelMapPassthrough[ALSA_MAX_CHANNELS + 1] = {
  AE_CH_RAW     , AE_CH_RAW     , AE_CH_RAW     , AE_CH_RAW     , AE_CH_RAW     , AE_CH_RAW     , AE_CH_RAW      , AE_CH_RAW      ,
  AE_CH_UNKNOWN1, AE_CH_UNKNOWN2, AE_CH_UNKNOWN3, AE_CH_UNKNOWN4, AE_CH_UNKNOWN5, AE_CH_UNKNOWN6, AE_CH_UNKNOWN7, AE_CH_UNKNOWN8, /* for p16v devices */
  AE_CH_NULL
};

static unsigned int ALSASampleRateList[] =
{
  5512,
  8000,
  11025,
  16000,
  22050,
  32000,
  44100,
  48000,
  64000,
  88200,
  96000,
  176400,
  192000,
  384000,
  0
};

namespace
{
struct SndConfigDeleter
{
  void operator()(snd_config_t* p) { snd_config_delete(p); }
};

inline std::unique_ptr<snd_config_t, SndConfigDeleter> SndConfigCopy(snd_config_t* original)
{
  snd_config_t* config;
  snd_config_copy(&config, original);
  return std::unique_ptr<snd_config_t, SndConfigDeleter>(config, SndConfigDeleter());
}
} // namespace

CAESinkALSA::CAESinkALSA() :
  m_pcm(NULL)
{
  /* ensure that ALSA has been initialized */
  if (!snd_config)
    snd_config_update();
}

CAESinkALSA::~CAESinkALSA()
{
  Deinitialize();
}

void CAESinkALSA::Register()
{
  AE::AESinkRegEntry entry;
  entry.sinkName = "ALSA";
  entry.createFunc = CAESinkALSA::Create;
  entry.enumerateFunc = CAESinkALSA::EnumerateDevicesEx;
  entry.cleanupFunc = CAESinkALSA::Cleanup;
  AE::CAESinkFactory::RegisterSink(entry);
}

std::unique_ptr<IAESink> CAESinkALSA::Create(std::string& device, AEAudioFormat& desiredFormat)
{
  auto sink = std::make_unique<CAESinkALSA>();
  if (sink->Initialize(desiredFormat, device))
    return sink;

  return {};
}

inline CAEChannelInfo CAESinkALSA::GetChannelLayoutRaw(const AEAudioFormat& format)
{
  unsigned int count = 0;

  switch (format.m_streamInfo.m_type)
  {
    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      count = 8;
      break;
    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
    case CAEStreamInfo::STREAM_TYPE_DTS_512:
    case CAEStreamInfo::STREAM_TYPE_DTS_1024:
    case CAEStreamInfo::STREAM_TYPE_DTS_2048:
    case CAEStreamInfo::STREAM_TYPE_AC3:
    case CAEStreamInfo::STREAM_TYPE_EAC3:
    case CAEStreamInfo::STREAM_TYPE_DTSHD:
      count = 2;
      break;
    default:
      count = 0;
      break;
  }

  CAEChannelInfo info;
  for (unsigned int i = 0; i < count; ++i)
    info += ALSAChannelMapPassthrough[i];

  return info;
}

inline CAEChannelInfo CAESinkALSA::GetChannelLayoutLegacy(const AEAudioFormat& format, unsigned int minChannels, unsigned int maxChannels)
{
  enum AEChannel* channelMap = LegacyALSAChannelMap;
  unsigned int count = 0;

  if (format.m_dataFormat == AE_FMT_RAW)
    return GetChannelLayoutRaw(format);

  // According to CEA-861-D only RL and RR are known. In case of a format having SL and SR channels
  // but no BR BL channels, we use the wide map in order to open only the num of channels really
  // needed.
  if (format.m_channelLayout.HasChannel(AE_CH_SL) && !format.m_channelLayout.HasChannel(AE_CH_BL))
  {
    channelMap = LegacyALSAChannelMap51Wide;
  }
  for (unsigned int c = 0; c < 8; ++c)
  {
    for (unsigned int i = 0; i < format.m_channelLayout.Count(); ++i)
    {
      if (format.m_channelLayout[i] == channelMap[c])
      {
        count = c + 1;
        break;
      }
    }
  }
  count = std::max(count, minChannels);
  count = std::min(count, maxChannels);

  CAEChannelInfo info;
  for (unsigned int i = 0; i < count; ++i)
    info += channelMap[i];

  return info;
}

inline CAEChannelInfo CAESinkALSA::GetChannelLayout(const AEAudioFormat& format, unsigned int channels)
{
  CAEChannelInfo info;
  std::string alsaMapStr("none");

  if (format.m_dataFormat == AE_FMT_RAW)
  {
    info = GetChannelLayoutRaw(format);
  }
  else
  {
    /* ask for the actual map */
    snd_pcm_chmap_t* actualMap = snd_pcm_get_chmap(m_pcm);
    if (actualMap)
    {
      alsaMapStr = ALSAchmapToString(actualMap);

      info = ALSAchmapToAEChannelMap(actualMap);

      /* Hades: HDMI may give a map of two channels without names (while the display's ELD is being
         refreshed, say): stereo would then have nowhere to go. The classic layout is used, and the
         log says so (the case is from CroqueMr's build; seen in no log of Hades so far) */
      if (channels == 2 && info.Count() == 2 && info[0] == AE_CH_UNKNOWN1 &&
          info[1] == AE_CH_UNKNOWN1 && format.m_channelLayout.HasChannel(AE_CH_FL) &&
          format.m_channelLayout.HasChannel(AE_CH_FR))
      {
        CLog::Log(LOGINFO,
                  "CAESinkALSA::GetChannelLayout - ALSA gave 2 channels without names ({}): FL, FR "
                  "are used",
                  alsaMapStr);
        info = GetChannelLayoutLegacy(format, 2, 2);
      }

      /* "fake" a compatible map if it is more suitable for AE */
      if (!info.ContainsChannels(format.m_channelLayout))
      {
        CAEChannelInfo infoAlternate = GetAlternateLayoutForm(info);
        if (infoAlternate.Count())
        {
          std::vector<CAEChannelInfo> alts;
          alts.push_back(info);
          alts.push_back(infoAlternate);
          if (format.m_channelLayout.BestMatch(alts) == 1)
            info = infoAlternate;
        }
      }

      /* add empty channels as needed (with e.g. FL,FR,LFE in 4ch) */
      while (info.Count() < channels)
        info += AE_CH_UNKNOWN1;

      free(actualMap);
    }
    else
    {
      info = GetChannelLayoutLegacy(format, channels, channels);
    }
  }

  CLog::Log(LOGDEBUG,
            "CAESinkALSA::GetChannelLayout - Input Channel Count: {} Output Channel Count: {}",
            format.m_channelLayout.Count(), info.Count());
  CLog::Log(LOGDEBUG, "CAESinkALSA::GetChannelLayout - Requested Layout: {}",
            std::string(format.m_channelLayout));
  CLog::Log(LOGDEBUG, "CAESinkALSA::GetChannelLayout - Got Layout: {} (ALSA: {})",
            std::string(info), alsaMapStr);

  return info;
}

AEChannel CAESinkALSA::ALSAChannelToAEChannel(unsigned int alsaChannel)
{
  AEChannel aeChannel;
  switch (alsaChannel)
  {
    case SND_CHMAP_FL:   aeChannel = AE_CH_FL; break;
    case SND_CHMAP_FR:   aeChannel = AE_CH_FR; break;
    case SND_CHMAP_FC:   aeChannel = AE_CH_FC; break;
    case SND_CHMAP_LFE:  aeChannel = AE_CH_LFE; break;
    case SND_CHMAP_RL:   aeChannel = AE_CH_BL; break;
    case SND_CHMAP_RR:   aeChannel = AE_CH_BR; break;
    case SND_CHMAP_FLC:  aeChannel = AE_CH_FLOC; break;
    case SND_CHMAP_FRC:  aeChannel = AE_CH_FROC; break;
    case SND_CHMAP_RC:   aeChannel = AE_CH_BC; break;
    case SND_CHMAP_SL:   aeChannel = AE_CH_SL; break;
    case SND_CHMAP_SR:   aeChannel = AE_CH_SR; break;
    case SND_CHMAP_TFL:  aeChannel = AE_CH_TFL; break;
    case SND_CHMAP_TFR:  aeChannel = AE_CH_TFR; break;
    case SND_CHMAP_TFC:  aeChannel = AE_CH_TFC; break;
    case SND_CHMAP_TC:   aeChannel = AE_CH_TC; break;
    case SND_CHMAP_TRL:  aeChannel = AE_CH_TBL; break;
    case SND_CHMAP_TRR:  aeChannel = AE_CH_TBR; break;
    case SND_CHMAP_TRC:  aeChannel = AE_CH_TBC; break;
    case SND_CHMAP_RLC:  aeChannel = AE_CH_BLOC; break;
    case SND_CHMAP_RRC:  aeChannel = AE_CH_BROC; break;
    default:             aeChannel = AE_CH_UNKNOWN1; break;
  }
  return aeChannel;
}

unsigned int CAESinkALSA::AEChannelToALSAChannel(AEChannel aeChannel)
{
  unsigned int alsaChannel;
  switch (aeChannel)
  {
    case AE_CH_FL:    alsaChannel = SND_CHMAP_FL; break;
    case AE_CH_FR:    alsaChannel = SND_CHMAP_FR; break;
    case AE_CH_FC:    alsaChannel = SND_CHMAP_FC; break;
    case AE_CH_LFE:   alsaChannel = SND_CHMAP_LFE; break;
    case AE_CH_BL:    alsaChannel = SND_CHMAP_RL; break;
    case AE_CH_BR:    alsaChannel = SND_CHMAP_RR; break;
    case AE_CH_FLOC:  alsaChannel = SND_CHMAP_FLC; break;
    case AE_CH_FROC:  alsaChannel = SND_CHMAP_FRC; break;
    case AE_CH_BC:    alsaChannel = SND_CHMAP_RC; break;
    case AE_CH_SL:    alsaChannel = SND_CHMAP_SL; break;
    case AE_CH_SR:    alsaChannel = SND_CHMAP_SR; break;
    case AE_CH_TFL:   alsaChannel = SND_CHMAP_TFL; break;
    case AE_CH_TFR:   alsaChannel = SND_CHMAP_TFR; break;
    case AE_CH_TFC:   alsaChannel = SND_CHMAP_TFC; break;
    case AE_CH_TC:    alsaChannel = SND_CHMAP_TC; break;
    case AE_CH_TBL:   alsaChannel = SND_CHMAP_TRL; break;
    case AE_CH_TBR:   alsaChannel = SND_CHMAP_TRR; break;
    case AE_CH_TBC:   alsaChannel = SND_CHMAP_TRC; break;
    case AE_CH_BLOC:  alsaChannel = SND_CHMAP_RLC; break;
    case AE_CH_BROC:  alsaChannel = SND_CHMAP_RRC; break;
    default:          alsaChannel = SND_CHMAP_UNKNOWN; break;
  }
  return alsaChannel;
}

CAEChannelInfo CAESinkALSA::ALSAchmapToAEChannelMap(snd_pcm_chmap_t* alsaMap)
{
  CAEChannelInfo info;

  for (unsigned int i = 0; i < alsaMap->channels; i++)
    info += ALSAChannelToAEChannel(alsaMap->pos[i]);

  return info;
}

snd_pcm_chmap_t* CAESinkALSA::AEChannelMapToALSAchmap(const CAEChannelInfo& info)
{
  int AECount = info.Count();
  snd_pcm_chmap_t* alsaMap = (snd_pcm_chmap_t*)malloc(sizeof(snd_pcm_chmap_t) + AECount * sizeof(int));

  alsaMap->channels = AECount;

  for (int i = 0; i < AECount; i++)
    alsaMap->pos[i] = AEChannelToALSAChannel(info[i]);

  return alsaMap;
}

snd_pcm_chmap_t* CAESinkALSA::CopyALSAchmap(snd_pcm_chmap_t* alsaMap)
{
  snd_pcm_chmap_t* copyMap = (snd_pcm_chmap_t*)malloc(sizeof(snd_pcm_chmap_t) + alsaMap->channels * sizeof(int));

  copyMap->channels = alsaMap->channels;
  memcpy(copyMap->pos, alsaMap->pos, alsaMap->channels * sizeof(int));

  return copyMap;
}

std::string CAESinkALSA::ALSAchmapToString(snd_pcm_chmap_t* alsaMap)
{
  char buf[128] = {};
  //! @bug ALSA bug - buffer overflow by a factor of 2 is possible
  //! http://mailman.alsa-project.org/pipermail/alsa-devel/2014-December/085815.html
  int err = snd_pcm_chmap_print(alsaMap, sizeof(buf) / 2, buf);
  if (err < 0)
    return "Error";
  return std::string(buf);
}

CAEChannelInfo CAESinkALSA::GetAlternateLayoutForm(const CAEChannelInfo& info)
{
  CAEChannelInfo altLayout;

  /* only handle symmetrical layouts */
  if (info.HasChannel(AE_CH_BL) == info.HasChannel(AE_CH_BR) &&
      info.HasChannel(AE_CH_SL) == info.HasChannel(AE_CH_SR) &&
      info.HasChannel(AE_CH_BLOC) == info.HasChannel(AE_CH_BROC))
  {
    /* CEA-861-D used by HDMI 1.x has 7.1 as back+back-x-of-center, not
     * side+back. Mangle it here. */
    if (info.HasChannel(AE_CH_SL) && info.HasChannel(AE_CH_BL) && !info.HasChannel(AE_CH_BLOC))
    {
      altLayout = info;
      altLayout.ReplaceChannel(AE_CH_BL, AE_CH_BLOC);
      altLayout.ReplaceChannel(AE_CH_BR, AE_CH_BROC);
      altLayout.ReplaceChannel(AE_CH_SL, AE_CH_BL);
      altLayout.ReplaceChannel(AE_CH_SR, AE_CH_BR);
    }
    /* same in reverse */
    else if (!info.HasChannel(AE_CH_SL) && info.HasChannel(AE_CH_BL) && info.HasChannel(AE_CH_BLOC))
    {
      altLayout = info;
      altLayout.ReplaceChannel(AE_CH_BL, AE_CH_SL);
      altLayout.ReplaceChannel(AE_CH_BR, AE_CH_SR);
      altLayout.ReplaceChannel(AE_CH_BLOC, AE_CH_BL);
      altLayout.ReplaceChannel(AE_CH_BROC, AE_CH_BR);
    }
    /* We have side speakers but no back speakers, allow map to back
     * speakers. */
    else if (info.HasChannel(AE_CH_SL) && !info.HasChannel(AE_CH_BL))
    {
      altLayout = info;
      altLayout.ReplaceChannel(AE_CH_SL, AE_CH_BL);
      altLayout.ReplaceChannel(AE_CH_SR, AE_CH_BR);
    }
    /* reverse */
    else if (!info.HasChannel(AE_CH_SL) && info.HasChannel(AE_CH_BL))
    {
      altLayout = info;
      altLayout.ReplaceChannel(AE_CH_BL, AE_CH_SL);
      altLayout.ReplaceChannel(AE_CH_BR, AE_CH_SR);
    }
  }
  return altLayout;
}

snd_pcm_chmap_t* CAESinkALSA::SelectALSAChannelMap(const CAEChannelInfo& info)
{
  snd_pcm_chmap_t* chmap = NULL;
  snd_pcm_chmap_query_t** supportedMaps;

  supportedMaps = snd_pcm_query_chmaps(m_pcm);

  if (!supportedMaps)
    return NULL;

  CAEChannelInfo infoAlternate = GetAlternateLayoutForm(info);

  /* for efficiency, first try to find an exact match, and only then fallback
   * to searching for less perfect matches */
  int i = 0;
  for (snd_pcm_chmap_query_t* supportedMap = supportedMaps[i++];
       supportedMap; supportedMap = supportedMaps[i++])
  {
    if (supportedMap->map.channels == info.Count())
    {
      CAEChannelInfo candidate = ALSAchmapToAEChannelMap(&supportedMap->map);
      const CAEChannelInfo* selectedInfo = &info;

      if (!candidate.ContainsChannels(info) || !info.ContainsChannels(candidate))
      {
        selectedInfo = &infoAlternate;
        if (!candidate.ContainsChannels(infoAlternate) || !infoAlternate.ContainsChannels(candidate))
          continue;
      }

      if (supportedMap->type == SND_CHMAP_TYPE_VAR)
      {
        /* device supports the AE map directly */
        chmap = AEChannelMapToALSAchmap(*selectedInfo);
        break;
      }
      else
      {
        /* device needs 1:1 remapping */
        chmap = CopyALSAchmap(&supportedMap->map);
        break;
      }
    }
  }

  /* if no exact chmap was found, fallback to best-effort */
  if (!chmap)
  {
    CAEChannelInfo allChannels;
    std::vector<CAEChannelInfo> supportedMapsAE;

    /* Convert the ALSA maps to AE maps. */
    int i = 0;
    for (snd_pcm_chmap_query_t* supportedMap = supportedMaps[i++];
        supportedMap; supportedMap = supportedMaps[i++])
      supportedMapsAE.push_back(ALSAchmapToAEChannelMap(&supportedMap->map));

    int score = 0;
    int best = info.BestMatch(supportedMapsAE, &score);

    /* see if we find a better result with the alternate form */
    if (infoAlternate.Count() && score < 0)
    {
      int scoreAlt = 0;
      int bestAlt = infoAlternate.BestMatch(supportedMapsAE, &scoreAlt);
      if (scoreAlt > score)
        best = bestAlt;
    }

    if (best > 0)
      chmap = CopyALSAchmap(&supportedMaps[best]->map);
  }

  if (chmap && CServiceBroker::GetLogging().CanLogComponent(LOGAUDIO))
    CLog::Log(LOGDEBUG, "CAESinkALSA::SelectALSAChannelMap - Selected ALSA map \"{}\"",
              ALSAchmapToString(chmap));

  snd_pcm_free_chmaps(supportedMaps);
  return chmap;
}

void CAESinkALSA::GetAESParams(const AEAudioFormat& format, std::string& params)
{
  if (m_passthrough)
    params = "AES0=0x06";
  else
    params = "AES0=0x04";

  params += ",AES1=0x82,AES2=0x00";

  if (m_passthrough && format.m_channelLayout.Count() == 8) params += ",AES3=0x09";
  else if (format.m_sampleRate == 192000) params += ",AES3=0x0e";
  else if (format.m_sampleRate == 176400) params += ",AES3=0x0c";
  else if (format.m_sampleRate ==  96000) params += ",AES3=0x0a";
  else if (format.m_sampleRate ==  88200) params += ",AES3=0x08";
  else if (format.m_sampleRate ==  48000) params += ",AES3=0x02";
  else if (format.m_sampleRate ==  44100) params += ",AES3=0x00";
  else if (format.m_sampleRate ==  32000) params += ",AES3=0x03";
  else params += ",AES3=0x01";
}

bool CAESinkALSA::Initialize(AEAudioFormat &format, std::string &device)
{
  m_initDevice = device;
  m_initFormat = format;
  ALSAConfig inconfig, outconfig;
  inconfig.format = format.m_dataFormat;
  inconfig.sampleRate = format.m_sampleRate;

  /*
   * We can't use the better GetChannelLayout() at this point as the device
   * is not opened yet, and we need inconfig.channels to select the correct
   * device... Legacy layouts should be accurate enough for device selection
   * in all cases, though.
   */
  inconfig.channels = GetChannelLayoutLegacy(format, 2, 8).Count();

  /* if we are raw, correct the data format */
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    inconfig.format   = AE_FMT_S16NE;
    m_passthrough     = true;
  }
  else
  {
    m_passthrough   = false;
  }

  if (inconfig.channels == 0)
  {
    CLog::Log(LOGERROR, "CAESinkALSA::Initialize - Unable to open the requested channel layout");
    return false;
  }

  AEDeviceType devType = AEDeviceTypeFromName(device);

  std::string AESParams;
  /* digital interfaces should have AESx set, though in practice most
   * receivers don't care */
  if (m_passthrough || devType == AE_DEVTYPE_HDMI || devType == AE_DEVTYPE_IEC958)
    GetAESParams(format, AESParams);

  CLog::Log(LOGINFO, "CAESinkALSA::Initialize - Attempting to open device \"{}\"", device);

  /* get the sound config */
  std::unique_ptr<snd_config_t, SndConfigDeleter> config = SndConfigCopy(snd_config);

  if (!OpenPCMDevice(device, AESParams, inconfig.channels, &m_pcm, config.get()))
  {
    CLog::Log(LOGERROR, "CAESinkALSA::Initialize - failed to initialize device \"{}\"", device);
    return false;
  }

  // Hades: "Multichannel PCM whatever the display declares" (AEChannelsBeyondEld.h): the kernel of
  // LibreELEC Hades reads the channels it may open an HDMI output for beyond its display when the
  // output is opened. Kodi writes them just before (opening the output again where the control held
  // another value at this first open), and 0 back once it is open; 0, the value that changes
  // nothing, is written back too where it held something else (Kodi stopped in between).
  int beyondCard = -1;
  int beyondDevice = -1;
  AE::PCM::BeyondEldSteps beyond;
  {
    snd_pcm_info_t* pcminfo;
    snd_pcm_info_alloca(&pcminfo);
    memset(pcminfo, 0, snd_pcm_info_sizeof());
    unsigned int held = 0;
    const unsigned int asked = m_passthrough ? 0 : AE::PCM::CChannelsBeyondEld::Get(m_initDevice);
    if (snd_pcm_info(m_pcm, pcminfo) == 0)
    {
      beyondCard = snd_pcm_info_get_card(pcminfo);
      beyondDevice = snd_pcm_info_get_device(pcminfo);
    }
    const bool there = beyondCard >= 0 && beyondDevice >= 0 &&
                       BeyondEldControl(beyondCard, beyondDevice, held, nullptr);
    beyond = AE::PCM::StepsForOpen(there, held, asked);
    if (asked > 0 && !there)
      CLog::Log(LOGINFO,
                "CAESinkALSA::Initialize - \"{}\" has no \"{}\" control (card {}, device {}): "
                "the kernel opens it for no more channels than its display declares",
                device, AE::PCM::BEYOND_ELD_CONTROL, beyondCard, beyondDevice);
    if (beyond.writeBefore)
    {
      if (BeyondEldControl(beyondCard, beyondDevice, held, &beyond.before))
      {
        CLog::Log(LOGINFO,
                  "CAESinkALSA::Initialize - \"{}\" of card {}, device {}, set to {} (it held "
                  "{}){}: opening \"{}\" again",
                  AE::PCM::BEYOND_ELD_CONTROL, beyondCard, beyondDevice, beyond.before, held,
                  beyond.before > 0 ? ", for PCM in more channels than the display declares"
                                    : ", which changes nothing",
                  device);
        snd_pcm_close(m_pcm);
        m_pcm = nullptr;
        if (!OpenPCMDevice(device, AESParams, inconfig.channels, &m_pcm, config.get()))
        {
          CLog::Log(LOGERROR, "CAESinkALSA::Initialize - failed to initialize device \"{}\"",
                    device);
          if (beyond.writeAfter)
          {
            const unsigned int zero = 0;
            BeyondEldControl(beyondCard, beyondDevice, held, &zero);
          }
          return false;
        }
      }
      else
      {
        CLog::Log(LOGWARNING,
                  "CAESinkALSA::Initialize - \"{}\" of card {}, device {}, could not be set to {}",
                  AE::PCM::BEYOND_ELD_CONTROL, beyondCard, beyondDevice, beyond.before);
        beyond = {};
      }
    }
  }
  // (the control back to 0 once the output is open, or did not open)
  const auto beyondBack = [&]
  {
    if (!beyond.writeAfter)
      return;
    unsigned int unused = 0;
    const unsigned int zero = 0;
    if (!BeyondEldControl(beyondCard, beyondDevice, unused, &zero))
      CLog::Log(LOGWARNING,
                "CAESinkALSA::Initialize - \"{}\" of card {}, device {}, could not be set back "
                "to 0",
                AE::PCM::BEYOND_ELD_CONTROL, beyondCard, beyondDevice);
    beyond.writeAfter = false;
  };

  /* get the actual device name that was used */
  device = snd_pcm_name(m_pcm);
  m_device = device;

  CLog::Log(LOGINFO, "CAESinkALSA::Initialize - Opened device \"{}\"", device);

  snd_pcm_chmap_t* selectedChmap = NULL;
  if (!m_passthrough)
  {
    selectedChmap = SelectALSAChannelMap(format.m_channelLayout);
    if (selectedChmap)
    {
      /* update wanted channel count according to the selected map */
      inconfig.channels = selectedChmap->channels;
    }
  }

  if (!InitializeHW(inconfig, outconfig) || !InitializeSW(outconfig))
  {
    beyondBack();
    free(selectedChmap);
    return false;
  }
  beyondBack();
  if (beyond.before > 0 && !m_passthrough)
    CLog::Log(LOGINFO,
              "CAESinkALSA::Initialize - \"{}\" opened for {} channels of PCM ({} asked beyond "
              "what its display declares)",
              device, outconfig.channels, beyond.before);

  if (selectedChmap)
  {
    /* failure is OK, that likely just means the selected chmap is fixed already */
    snd_pcm_set_chmap(m_pcm, selectedChmap);
    free(selectedChmap);
  }

  // we want it blocking
  snd_pcm_nonblock(m_pcm, 0);
  Prepare("Initialize");

  if (m_passthrough && inconfig.channels != outconfig.channels)
  {
    CLog::Log(LOGINFO, "CAESinkALSA::Initialize - could not open required number of channels");
    return false;
  }
  // adjust format to the configuration we got
  format.m_channelLayout = GetChannelLayout(format, outconfig.channels);
  // we might end up with an unusable channel layout that contains only UNKNOWN
  // channels, let's do a sanity check.
  if (!format.m_channelLayout.IsLayoutValid())
    return false;

  format.m_sampleRate = outconfig.sampleRate;
  format.m_frames = outconfig.periodSize;
  format.m_frameSize = outconfig.frameSize;
  format.m_dataFormat = outconfig.format;

  m_format              = format;
  m_formatSampleRateMul = 1.0 / (double)m_format.m_sampleRate;

  return true;
}

snd_pcm_format_t CAESinkALSA::AEFormatToALSAFormat(const enum AEDataFormat format)
{
  if (format == AE_FMT_RAW)
    return SND_PCM_FORMAT_S16;

  switch (format)
  {
    case AE_FMT_U8    : return SND_PCM_FORMAT_U8;
    case AE_FMT_S16NE : return SND_PCM_FORMAT_S16;
    case AE_FMT_S16LE : return SND_PCM_FORMAT_S16_LE;
    case AE_FMT_S16BE : return SND_PCM_FORMAT_S16_BE;
    case AE_FMT_S24NE4: return SND_PCM_FORMAT_S24;
#ifdef __BIG_ENDIAN__
    case AE_FMT_S24NE3: return SND_PCM_FORMAT_S24_3BE;
#else
    case AE_FMT_S24NE3: return SND_PCM_FORMAT_S24_3LE;
#endif
    case AE_FMT_S32NE : return SND_PCM_FORMAT_S32;
    case AE_FMT_FLOAT : return SND_PCM_FORMAT_FLOAT;

    default:
      return SND_PCM_FORMAT_UNKNOWN;
  }
}

bool CAESinkALSA::InitializeHW(const ALSAConfig &inconfig, ALSAConfig &outconfig)
{
  snd_pcm_hw_params_t *hw_params;

  snd_pcm_hw_params_alloca(&hw_params);
  memset(hw_params, 0, snd_pcm_hw_params_sizeof());

  snd_pcm_hw_params_any(m_pcm, hw_params);
  snd_pcm_hw_params_set_access(m_pcm, hw_params, SND_PCM_ACCESS_RW_INTERLEAVED);

  unsigned int sampleRate   = inconfig.sampleRate;
  snd_pcm_hw_params_set_rate_near    (m_pcm, hw_params, &sampleRate, NULL);

  unsigned int channelCount = inconfig.channels;
  /* select a channel count >=wanted, or otherwise the highest available */
  if (snd_pcm_hw_params_set_channels_min(m_pcm, hw_params, &channelCount) == 0)
    snd_pcm_hw_params_set_channels_first(m_pcm, hw_params, &channelCount);
  else
    snd_pcm_hw_params_set_channels_last(m_pcm, hw_params, &channelCount);

  /* ensure we opened X channels or more */
  if (inconfig.channels > channelCount)
  {
    CLog::Log(LOGINFO, "CAESinkALSA::InitializeHW - Unable to open the required number of channels");
  }

  /* update outconfig */
  outconfig.channels = channelCount;

  snd_pcm_format_t fmt = AEFormatToALSAFormat(inconfig.format);
  outconfig.format = inconfig.format;

  if (fmt == SND_PCM_FORMAT_UNKNOWN)
  {
    /* if we dont support the requested format, fallback to float */
    fmt = SND_PCM_FORMAT_FLOAT;
    outconfig.format = AE_FMT_FLOAT;
  }

  snd_pcm_hw_params_t *hw_params_copy;
  snd_pcm_hw_params_alloca(&hw_params_copy);
  snd_pcm_hw_params_copy(hw_params_copy, hw_params); // copy what we have

  /* try the data format */
  if (snd_pcm_hw_params_set_format(m_pcm, hw_params, fmt) < 0)
  {
    /* if the chosen format is not supported, try each one in descending order */
    CLog::Log(LOGINFO,
              "CAESinkALSA::InitializeHW - Your hardware does not support {}, trying other formats",
              CAEUtil::DataFormatToStr(outconfig.format));
    for (enum AEDataFormat i = AE_FMT_MAX; i > AE_FMT_INVALID; i = (enum AEDataFormat)((int)i - 1))
    {
      if (i == AE_FMT_RAW || i == AE_FMT_MAX)
        continue;

      if (m_passthrough && i != AE_FMT_S16BE && i != AE_FMT_S16LE)
	continue;

      // Hades: 16-bit PCM is asked for a display that takes PCM of fewer than 24 bits
      // (CActiveAE::ApplySettingsToFormat(), AE::PCM::PcmIn16Bits()): never met with more bits
      if (!m_passthrough && inconfig.format == AE_FMT_S16NE && CAEUtil::DataFormatToBits(i) > 16)
        continue;

      fmt = AEFormatToALSAFormat(i);
      if (fmt == SND_PCM_FORMAT_UNKNOWN)
        continue;

      snd_pcm_hw_params_copy(hw_params, hw_params_copy); // restore from copy
      if (snd_pcm_hw_params_set_format(m_pcm, hw_params, fmt) < 0)
      {
        fmt = SND_PCM_FORMAT_UNKNOWN;
        continue;
      }

      int fmtBits = CAEUtil::DataFormatToBits(i);
      int bits    = snd_pcm_hw_params_get_sbits(hw_params);

      // skip bits check when alsa reports invalid sbits value
      if (bits > 0 && bits != fmtBits)
      {
        /* if we opened in 32bit and only have 24bits, signal it accordingly */
        if (fmt == SND_PCM_FORMAT_S32 && bits == 24)
          i = AE_FMT_S24NE4MSB;
        else if (fmt == SND_PCM_FORMAT_S24 && bits == 24)
          i = AE_FMT_S24NE4;
        else
          continue;
      }

      /* record that the format fell back to X */
      outconfig.format = i;
      CLog::Log(LOGINFO, "CAESinkALSA::InitializeHW - Using data format {}",
                CAEUtil::DataFormatToStr(outconfig.format));
      break;
    }

    /* if we failed to find a valid output format */
    if (fmt == SND_PCM_FORMAT_UNKNOWN)
    {
      CLog::Log(LOGERROR, "CAESinkALSA::InitializeHW - Unable to find a suitable output format");
      return false;
    }
  }

  snd_pcm_uframes_t periodSize, bufferSize;
  snd_pcm_hw_params_get_buffer_size_max(hw_params, &bufferSize);
  snd_pcm_hw_params_get_period_size_max(hw_params, &periodSize, NULL);

  /*
   We want to make sure, that we have max 200 ms Buffer with
   a periodSize of approx 50 ms. Choosing a higher bufferSize
   will cause problems with menu sounds. Buffer will be increased
   after those are fixed.
  */
  periodSize  = std::min(periodSize, (snd_pcm_uframes_t) sampleRate / 20);
  bufferSize  = std::min(bufferSize, (snd_pcm_uframes_t) sampleRate / 5);

  /*
   According to upstream we should set buffer size first - so make sure it is always at least
   4x period size to not get underruns (some systems seem to have issues with only 2 periods)
  */
  periodSize = std::min(periodSize, bufferSize / 4);

  CLog::Log(LOGDEBUG, "CAESinkALSA::InitializeHW - Request: periodSize {}, bufferSize {}",
            periodSize, bufferSize);

  snd_pcm_hw_params_copy(hw_params_copy, hw_params); // copy what we have and is already working

  // Make sure to not initialize too large to not cause underruns
  snd_pcm_uframes_t periodSizeMax = bufferSize / 3;
  if(snd_pcm_hw_params_set_period_size_max(m_pcm, hw_params_copy, &periodSizeMax, NULL) != 0)
  {
    snd_pcm_hw_params_copy(hw_params_copy, hw_params); // restore working copy
    CLog::Log(LOGDEBUG, "CAESinkALSA::InitializeHW - Request: Failed to limit periodSize to {}",
              periodSizeMax);
  }

  // first trying bufferSize, PeriodSize
  // for more info see here:
  // http://mailman.alsa-project.org/pipermail/alsa-devel/2009-September/021069.html
  // the last three tries are done as within pulseaudio

  // backup periodSize and bufferSize first. Restore them after every failed try
  snd_pcm_uframes_t periodSizeTemp, bufferSizeTemp;
  periodSizeTemp = periodSize;
  bufferSizeTemp = bufferSize;
  if (snd_pcm_hw_params_set_buffer_size_near(m_pcm, hw_params_copy, &bufferSize) != 0
    || snd_pcm_hw_params_set_period_size_near(m_pcm, hw_params_copy, &periodSize, NULL) != 0
    || snd_pcm_hw_params(m_pcm, hw_params_copy) != 0)
  {
    bufferSize = bufferSizeTemp;
    periodSize = periodSizeTemp;
    // retry with PeriodSize, bufferSize
    snd_pcm_hw_params_copy(hw_params_copy, hw_params); // restore working copy
    if (snd_pcm_hw_params_set_period_size_near(m_pcm, hw_params_copy, &periodSize, NULL) != 0
      || snd_pcm_hw_params_set_buffer_size_near(m_pcm, hw_params_copy, &bufferSize) != 0
      || snd_pcm_hw_params(m_pcm, hw_params_copy) != 0)
    {
      // try only periodSize
      periodSize = periodSizeTemp;
      snd_pcm_hw_params_copy(hw_params_copy, hw_params); // restore working copy
      if(snd_pcm_hw_params_set_period_size_near(m_pcm, hw_params_copy, &periodSize, NULL) != 0
        || snd_pcm_hw_params(m_pcm, hw_params_copy) != 0)
      {
        // try only BufferSize
        bufferSize = bufferSizeTemp;
        snd_pcm_hw_params_copy(hw_params_copy, hw_params); // restore working copy
        if (snd_pcm_hw_params_set_buffer_size_near(m_pcm, hw_params_copy, &bufferSize) != 0
          || snd_pcm_hw_params(m_pcm, hw_params_copy) != 0)
        {
          // set default that Alsa would choose
          CLog::Log(LOGWARNING, "CAESinkAlsa::InitializeHW - Using default alsa values - set failed");
          if (snd_pcm_hw_params(m_pcm, hw_params) != 0)
          {
            CLog::Log(LOGDEBUG, "CAESinkALSA::InitializeHW - Could not init a valid sink");
            return false;
          }
        }
      }
      // reread values when alsa default was kept
      snd_pcm_get_params(m_pcm, &bufferSize, &periodSize);
    }
  }

  CLog::Log(LOGDEBUG, "CAESinkALSA::InitializeHW - Got: periodSize {}, bufferSize {}", periodSize,
            bufferSize);

  /* set the format parameters */
  outconfig.sampleRate   = sampleRate;

  /* if periodSize is too small Audio Engine might starve */
  unsigned int fragments = 1;
  if (periodSize < AE_MIN_PERIODSIZE)
  {
    fragments = std::ceil((double) AE_MIN_PERIODSIZE / periodSize);
    CLog::Log(LOGDEBUG, "Audio Driver reports too low periodSize {} - will use {} fragments",
              (int)periodSize, (int)fragments);
  }

  m_originalPeriodSize   = periodSize;
  outconfig.periodSize   = fragments * periodSize;
  outconfig.frameSize    = snd_pcm_frames_to_bytes(m_pcm, 1);

  m_bufferSize = (unsigned int)bufferSize;
  m_timeout    = std::ceil((double)(bufferSize * 1000) / (double)sampleRate);

  CLog::Log(LOGDEBUG, "CAESinkALSA::InitializeHW - Setting timeout to {} ms", m_timeout);

  return true;
}

bool CAESinkALSA::InitializeSW(const ALSAConfig &inconfig)
{
  snd_pcm_sw_params_t *sw_params;
  snd_pcm_uframes_t boundary;

  snd_pcm_sw_params_alloca(&sw_params);
  memset(sw_params, 0, snd_pcm_sw_params_sizeof());

  snd_pcm_sw_params_current              (m_pcm, sw_params);
  snd_pcm_sw_params_set_start_threshold  (m_pcm, sw_params, INT_MAX);
  snd_pcm_sw_params_set_silence_threshold(m_pcm, sw_params, 0);
  snd_pcm_sw_params_get_boundary         (sw_params, &boundary);
  snd_pcm_sw_params_set_silence_size     (m_pcm, sw_params, boundary);
  snd_pcm_sw_params_set_avail_min        (m_pcm, sw_params, inconfig.periodSize);

  if (snd_pcm_sw_params(m_pcm, sw_params) < 0)
  {
    CLog::Log(LOGERROR, "CAESinkALSA::InitializeSW - Failed to set the parameters");
    return false;
  }

  return true;
}

void CAESinkALSA::Deinitialize()
{
  // Hades: what GetDelay() still had to tell
  if (m_delayEvents)
    TellDelayEvents(true);
  if (m_pcm)
  {
    Stop();
    snd_pcm_close(m_pcm);
    m_pcm = NULL;
  }
}

void CAESinkALSA::Stop()
{
  if (!m_pcm)
    return;
  snd_pcm_drop(m_pcm);
  m_started = false;
}

void CAESinkALSA::GetDelay(AEDelayStatus& status)
{
  if (!m_pcm)
  {
    status.SetDelay(0);
    return;
  }
  snd_pcm_sframes_t frames = 0;
  // Hades: what the device says, and when it played past the data written (an underrun: the
  // sound cut out for that long, and the data is skipped ahead), are told (TellDelayEvents())
  const int error = snd_pcm_delay(m_pcm, &frames);
  if (error < 0)
  {
    ++m_delayEvents;
    m_delayError = error;
    frames = 0;
  }

  if (frames < 0)
  {
    ++m_delayEvents;
    m_delayPastMs += static_cast<double>(-frames) * m_formatSampleRateMul * 1000.0;
    snd_pcm_forward(m_pcm, -frames);
    frames = 0;
  }
  if (m_delayEvents)
    TellDelayEvents(false);

  status.SetDelay((double)frames * m_formatSampleRateMul);
}

void CAESinkALSA::TellDelayEvents(bool force)
{
  const auto now = std::chrono::steady_clock::now();
  if (!force && now - m_delayToldAt < std::chrono::seconds(1))
    return;
  m_delayToldAt = now;
  CLog::Log(LOGWARNING,
            "CAESinkALSA - {} times since the last line, the device{}{}{} ({}): the sound {} cut "
            "out",
            m_delayEvents,
            m_delayPastMs > 0 ? StringUtils::Format(" had played {:.1f} ms past the data written "
                                                    "(an underrun), skipped ahead",
                                                    m_delayPastMs)
                              : "",
            m_delayPastMs > 0 && m_delayError ? ", and" : "",
            m_delayError ? StringUtils::Format(" could not tell its delay (the last time: {})",
                                               snd_strerror(m_delayError))
                         : "",
            m_passthrough ? "passthrough" : "PCM", m_delayPastMs > 0 ? "" : "may have");
  m_delayEvents = 0;
  m_delayPastMs = 0;
  m_delayError = 0;
}

double CAESinkALSA::GetCacheTotal()
{
  return (double)m_bufferSize * m_formatSampleRateMul;
}

namespace
{
constexpr unsigned int MAX_RECOVERY_ATTEMPTS{4};

// ActiveAE keeps the packed buffer until it has written the entire
// packet. After prepare(), an incomplete payload needs its preamble
// again, even when the packet spans several AddPackets() calls. Once
// the payload is complete, sending the padding must not repeat audio.
size_t RestartFrame(const uint8_t* data, size_t frame, const AEAudioFormat& format)
{
  const size_t width = format.m_frameSize;
  if (!frame || (width != 4 && width != 16))
    return frame;

  // There is at least one preceding frame and one still to write.
  // The sink can receive either byte order, including for cached pauses.
  const bool be = data[0] == 0xf8;
  const auto word = [data, be](size_t i)
  {
    return be ? (data[i] << 8) | data[i + 1] : (data[i + 1] << 8) | data[i];
  };
  if (word(0) == 0 && word(2) == 0)
    return frame; // silence
  if (word(0) != 0xf872 || word(2) != 0x4e1f)
    return 0; // a full-size DTS frame with no IEC header

  const auto type = word(4) & 0x1f;
  if (type == 3) // PackPause() repeats short bursts and pads the final fraction with zeros.
  {
    const auto stream = format.m_streamInfo.m_type;
    const bool four = stream == CAEStreamInfo::STREAM_TYPE_EAC3 ||
                      stream == CAEStreamInfo::STREAM_TYPE_TRUEHD;
    const size_t period = four ? 4 : 3;
    const size_t start = frame - frame % period;
    return data[start * width] ? start : frame;
  }

  // PackAC3() and PackDTS() count bits. E-AC-3, DTS-HD and MAT count bytes.
  size_t bytes = word(6);
  if (type == 1 || (type >= 0x0b && type <= 0x0d))
    bytes = (bytes + 7) / 8;
  return frame * width < IEC61937_DATA_OFFSET + bytes ? 0 : frame;
}
} // namespace

unsigned int CAESinkALSA::AddPackets(uint8_t** data, unsigned int frames, unsigned int offset)
{
  if (!m_pcm)
  {
    CLog::Log(LOGERROR, "CAESinkALSA - Tried to add packets without a sink");
    return INT_MAX;
  }

  if (!frames)
    return 0;
  const size_t end = static_cast<size_t>(offset) + frames;
  size_t pos = offset;
  // A reset can coincide with the last frame of a period. Only the caller
  // knows whether that was also the end of the packet. A nonzero offset
  // after prepare means there is more of that same packet to send.
  if (!m_started && offset && m_passthrough) [[unlikely]]
    pos = RestartFrame(data[0], pos, m_format);

  const auto result = Write(data[0], pos, end);
  if (result.state == SND_PCM_STATE_RUNNING && pos + result.count == end) [[likely]]
  {
    m_started = true;
    return frames;
  }
  return FinishWrite(data[0], offset, end, pos, result);
}

CAESinkALSA::WriteResult CAESinkALSA::Write(const uint8_t* buffer, size_t pos, size_t end) const
{
  const auto amount = std::min<size_t>(end - pos, m_originalPeriodSize);
  const auto n = snd_pcm_writei(m_pcm, buffer + pos * m_format.m_frameSize, amount);
  return {n, n > 0 ? snd_pcm_state(m_pcm) : SND_PCM_STATE_OPEN};
}

unsigned int CAESinkALSA::FinishWrite(const uint8_t* buffer,
                                       size_t offset,
                                       size_t end,
                                       size_t pos,
                                       WriteResult result)
{
  unsigned int errors = 0;
  for (;;)
  {
    const auto [n, state] = result;
    if (state == SND_PCM_STATE_RUNNING) [[likely]]
    {
      m_started = true;
      pos += n;
    }
    else
    {
      int error = 0;
      bool pending = false;
      const char* operation = "snd_pcm_writei";
      if (n > 0) [[likely]]
      {
        operation = "snd_pcm_state";
        if (state == SND_PCM_STATE_XRUN)
        {
          // ALSA may return a positive count even on an underrun.
          pos += n;
          error = -EPIPE;
        }
        else if (state == SND_PCM_STATE_SUSPENDED)
        {
          // Suspension can race a write, even the very last one. A
          // prepared stream still needs to start after it resumes.
          if (m_started)
            pos += n;
          else
            pending = true;
          error = -ESTRPIPE;
        }
        else if (state == SND_PCM_STATE_PREPARED)
          pending = true;
        else
          return INT_MAX;
      }
      else
        error = static_cast<int>(n);

      // An interrupted start retries just the start. A reset loses the data.
      do
      {
        if (pending && !error)
        {
          operation = "snd_pcm_start";
          error = snd_pcm_start(m_pcm);
          if (error >= 0)
          {
            m_started = true;
            pos += n;
            break;
          }
        }

        // Even repeated short writes followed by underruns must terminate.
        if (++errors > MAX_RECOVERY_ATTEMPTS)
          return INT_MAX;

        const auto action = HandleError(operation, error, pos);
        if (action == Recovery::FAILED)
          return INT_MAX;
        if (action == Recovery::WAIT)
        {
          if (!pending && pos >= offset && error != -ESTRPIPE)
            return static_cast<unsigned int>(pos - offset); // the caller has a bounded retry

          // A pending start, incomplete replay or suspended final write
          // can't be returned. Retry only the blocked operation.
          if (errors == MAX_RECOVERY_ATTEMPTS)
            return INT_MAX;
          KODI::TIME::Sleep(1ms);
          if (error == -ESTRPIPE)
          {
            operation = nullptr; // the suspension was already logged
            continue;
          }
        }
        else if (action == Recovery::RESET)
        {
          m_started = false;
          if (m_passthrough && pos < end)
            pos = RestartFrame(buffer, pos, m_format);
          break;
        }
        else if (pending && snd_pcm_state(m_pcm) == SND_PCM_STATE_RUNNING)
        {
          m_started = true;
          pos += n;
          break;
        }
        error = 0;
      } while (pending || error);
    }
    if (pos == end)
      break;
    result = Write(buffer, pos, end);
  }

  // A replayed prefix belongs to an earlier period. Count it only once.
  return static_cast<unsigned int>(pos - offset);
}

CAESinkALSA::Recovery CAESinkALSA::HandleError(const char* name, int err, size_t pos)
{
  if (!err || err == -EAGAIN)
    return Recovery::WAIT;
  if (err == -EINTR)
    return Recovery::RETRY;

  if (name)
    CLog::Log(LOGERROR, "CAESinkALSA - {}({}) {} - trying to recover at frame {} ({})", name, err,
              snd_strerror(err), pos, m_passthrough ? "passthrough" : "PCM");
  if (err == -ESTRPIPE)
  {
    // snd_pcm_recover() may wait indefinitely for resume. A successful
    // resume, unlike prepare, preserves the position in the packet.
    err = snd_pcm_resume(m_pcm);
    if (err >= 0)
      return Recovery::RETRY;
    if (err == -EAGAIN || err == -EINTR)
      return Recovery::WAIT;
  }
  if (err == -ENODEV)
    return Recovery::FAILED;

  err = snd_pcm_prepare(m_pcm);
  if (err < 0)
  {
    CLog::Log(LOGERROR, "CAESinkALSA - snd_pcm_prepare returned {} ({})", err, snd_strerror(err));
    return Recovery::FAILED;
  }
  return Recovery::RESET;
}

// Hades: a pause of PCM that keeps its sound (PcmPause.h) takes back what the device has not played,
// so that it does not play with the picture stopped: the application pointer goes back, and the
// stream runs on (the sink writes its silence after it at once, as a device kept alive has it). A
// millisecond is left, which the hardware may have fetched already. Passthrough is never taken back.
bool CAESinkALSA::CanTakeBack()
{
  return m_pcm && !m_passthrough;
}

unsigned int CAESinkALSA::TakeBack(unsigned int frames)
{
  if (!m_pcm || m_passthrough || frames == 0)
    return 0;
  const snd_pcm_sframes_t margin = m_format.m_sampleRate / 1000;
  const snd_pcm_sframes_t can = snd_pcm_rewindable(m_pcm) - margin;
  if (can <= 0)
    return 0;
  const snd_pcm_sframes_t taken = snd_pcm_rewind(
      m_pcm, std::min<snd_pcm_uframes_t>(frames, static_cast<snd_pcm_uframes_t>(can)));
  return taken > 0 ? static_cast<unsigned int>(taken) : 0;
}

// Hardware setup has already prepared the device once. Even if the
// explicit prepare fails, the stream can still be writable. Report the
// failure now and let the next write handle the actual device state.
void CAESinkALSA::Prepare(const char* operation)
{
  m_started = false;
  if (const int err = snd_pcm_prepare(m_pcm); err < 0)
    CLog::Log(LOGWARNING, "CAESinkALSA::{} - snd_pcm_prepare returned {} ({})", operation, err,
              snd_strerror(err));
}

void CAESinkALSA::Drain()
{
  if (!m_pcm)
    return;

  snd_pcm_drain(m_pcm);
  Prepare("Drain");
}

void CAESinkALSA::AppendParams(std::string &device, const std::string &params)
{
  /* Note: escaping, e.g. "plug:'something:X=y'" isn't handled,
   * but it is not normally encountered at this point. */

  device += (device.find(':') == std::string::npos) ? ':' : ',';
  device += params;
}

bool CAESinkALSA::TryDevice(const std::string &name, snd_pcm_t **pcmp, snd_config_t *lconf)
{
  /* Check if this device was already open (e.g. when checking for supported
   * channel count in EnumerateDevice()) */
  if (*pcmp)
  {
    if (name == snd_pcm_name(*pcmp))
      return true;

    snd_pcm_close(*pcmp);
    *pcmp = NULL;
  }

  int err = snd_pcm_open_lconf(pcmp, name.c_str(), SND_PCM_STREAM_PLAYBACK, ALSA_OPTIONS, lconf);
  if (err < 0)
  {
    CLog::Log(LOGINFO, "CAESinkALSA - Unable to open device \"{}\" for playback", name);
  }

  return err == 0;
}

bool CAESinkALSA::TryDeviceWithParams(const std::string &name, const std::string &params, snd_pcm_t **pcmp, snd_config_t *lconf)
{
  if (!params.empty())
  {
    std::string nameWithParams = name;
    AppendParams(nameWithParams, params);
    if (TryDevice(nameWithParams, pcmp, lconf))
      return true;
  }

  /* Try the variant without extra parameters.
   * Custom devices often do not take the AESx parameters, for example.
   */
  return TryDevice(name, pcmp, lconf);
}

bool CAESinkALSA::OpenPCMDevice(const std::string &name, const std::string &params, int channels, snd_pcm_t **pcmp, snd_config_t *lconf)
{
 /* Special name denoting surroundXX mangling. This is needed for some
   * devices for multichannel to work. */
  if (name == "@" || name.substr(0, 2) == "@:")
  {
    std::string openName = name.substr(1);

    /* These device names allow alsa-lib to perform special routing if needed
     * for multichannel to work with the audio hardware.
     * Fall through in switch() so that devices with more channels are
     * added as fallback. */
    switch (channels)
    {
      case 3:
      case 4:
        if (TryDeviceWithParams("surround40" + openName, params, pcmp, lconf))
          return true;
        [[fallthrough]];
      case 5:
      case 6:
        if (TryDeviceWithParams("surround51" + openName, params, pcmp, lconf))
          return true;
        [[fallthrough]];
      case 7:
      case 8:
        if (TryDeviceWithParams("surround71" + openName, params, pcmp, lconf))
          return true;
    }

    /* Try "sysdefault" and "default" (they provide dmix if needed, and route
     * audio to all extra channels on subdeviced cards),
     * unless the selected devices is not DEV=0 of the card, in which case
     * "sysdefault" and "default" would point to another device.
     * "sysdefault" is a newish device name that won't be overwritten in case
     * system configuration redefines "default". "default" is still tried
     * because "sysdefault" is rather new. */
    size_t devPos = openName.find(",DEV=");
    if (devPos == std::string::npos || (devPos + 5 < openName.size() && openName[devPos+5] == '0'))
    {
      /* "sysdefault" and "default" do not have "DEV=0", drop it */
      std::string nameWithoutDev = openName;
      if (devPos != std::string::npos)
        nameWithoutDev.erase(nameWithoutDev.begin() + devPos, nameWithoutDev.begin() + devPos + 6);

      if (TryDeviceWithParams("sysdefault" + nameWithoutDev, params, pcmp, lconf)
          || TryDeviceWithParams("default" + nameWithoutDev, params, pcmp, lconf))
        return true;
    }

    /* Try "front" (no dmix, no audio in other channels on subdeviced cards) */
    if (TryDeviceWithParams("front" + openName, params, pcmp, lconf))
      return true;

  }
  else
  {
    /* Non-surroundXX device, just add it */
    if (TryDeviceWithParams(name, params, pcmp, lconf))
      return true;
  }

  return false;
}

void CAESinkALSA::EnumerateDevicesEx(AEDeviceInfoList &list, bool force)
{
#if defined(HAVE_LIBUDEV)
  const auto deviceMonitor = CServiceBroker::GetPlatform().GetService<CALSADeviceMonitor>();
  deviceMonitor->Start();
#endif

  /* ensure that ALSA has been initialized */
  snd_lib_error_set_handler(sndLibErrorHandler);
  if(!snd_config || force)
  {
    if(force)
      snd_config_update_free_global();

    snd_config_update();
  }

  std::unique_ptr<snd_config_t, SndConfigDeleter> config = SndConfigCopy(snd_config);

#if !defined(HAVE_X11)
  const auto controlMonitor = CServiceBroker::GetPlatform().GetService<CALSAHControlMonitor>();
  controlMonitor->Clear();
#endif

  /* Always enumerate the default device.
   * Note: If "default" is a stereo device, EnumerateDevice()
   * will automatically add "@" instead to enable surroundXX mangling.
   * We don't want to do that if "default" can handle multichannel
   * itself (e.g. in case of a pulseaudio server). */
  EnumerateDevice(list, "default", "", config.get());

  void **hints;

  if (snd_device_name_hint(-1, "pcm", &hints) < 0)
  {
    CLog::Log(LOGINFO, "CAESinkALSA - Unable to get a list of devices");
    return;
  }

  std::string defaultDescription;

  for (void** hint = hints; *hint != NULL; ++hint)
  {
    char *io = snd_device_name_get_hint(*hint, "IOID");
    char *name = snd_device_name_get_hint(*hint, "NAME");
    char *desc = snd_device_name_get_hint(*hint, "DESC");
    if ((!io || strcmp(io, "Output") == 0) && name
        && strcmp(name, "null") != 0)
    {
      std::string baseName = std::string(name);
      baseName = baseName.substr(0, baseName.find(':'));

      if (strcmp(name, "default") == 0)
      {
        /* added already, but lets get the description if we have one */
        if (desc)
          defaultDescription = desc;
      }
      else if (baseName == "front")
      {
        /* Enumerate using the surroundXX mangling */
        /* do not enumerate basic "front", it is already handled
         * by the default "@" entry added in the very beginning */
        if (strcmp(name, "front") != 0)
          EnumerateDevice(list, std::string("@") + (name + 5), desc ? desc : name, config.get());
      }

      /* Do not enumerate "default", it is already enumerated above. */

      /* Do not enumerate the surroundXX devices, those are always accompanied
       * with a "front" device and it is handled above as "@". The below
       * devices plus sysdefault will be automatically used if available
       * for a "@" device.
       * sysdefault devices are enumerated as not all cards have front/surround
       * devices. For cards with front/surround devices the sysdefault
       * entry will be removed in a second pass after enumeration.
       */

      /* Ubuntu has patched their alsa-lib so that "defaults.namehint.extended"
       * defaults to "on" instead of upstream "off", causing lots of unwanted
       * extra devices (many of which are not actually routed properly) to be
       * found by the enumeration process. Skip them as well ("hw", "dmix",
       * "plughw", "dsnoop"). */

      else if (baseName != "default"
            && baseName != "surround40"
            && baseName != "surround41"
            && baseName != "surround50"
            && baseName != "surround51"
            && baseName != "surround71"
            && baseName != "hw"
            && baseName != "dmix"
            && baseName != "plughw"
            && baseName != "dsnoop")
      {
        EnumerateDevice(list, name, desc ? desc : name, config.get());
      }
    }
    free(io);
    free(name);
    free(desc);
  }
  snd_device_name_free_hint(hints);

#if !defined(HAVE_X11)
  controlMonitor->Start();
#endif

  /* set the displayname for default device */
  if (!list.empty() && list[0].m_deviceName == "default")
  {
    /* If we have one from a hint (DESC), use it */
    if (!defaultDescription.empty())
      list[0].m_displayName = defaultDescription;
    /* Otherwise use the discovered name or (unlikely) "Default" */
    else if (list[0].m_displayName.empty())
      list[0].m_displayName = "Default";
  }

  /* cards with surround entries where sysdefault should be removed */
  std::set<std::string> cardsWithSurround;

  for (AEDeviceInfoList::iterator it1 = list.begin(); it1 != list.end(); ++it1)
  {
    std::string baseName = it1->m_deviceName.substr(0, it1->m_deviceName.find(':'));
    std::string card = GetParamFromName(it1->m_deviceName, "CARD");
    if (baseName == "@" && !card.empty())
      cardsWithSurround.insert(card);
  }

  if (!cardsWithSurround.empty())
  {
    /* remove sysdefault entries where we already have a surround entry */
    AEDeviceInfoList::iterator iter = list.begin();
    while (iter != list.end())
    {
      std::string baseName = iter->m_deviceName.substr(0, iter->m_deviceName.find(':'));
      std::string card = GetParamFromName(iter->m_deviceName, "CARD");
      if (baseName == "sysdefault" && cardsWithSurround.contains(card))
        iter = list.erase(iter);
      else
        ++iter;
    }
  }

  /* lets check uniqueness, we may need to append DEV or CARD to DisplayName */
  /* If even a single device of card/dev X clashes with Y, add suffixes to
   * all devices of both them, for clarity. */

  /* clashing card names, e.g. "NVidia", "NVidia_2" */
  std::set<std::string> cardsToAppend;

  /* clashing basename + cardname combinations, e.g. ("hdmi","Nvidia") */
  std::set<std::pair<std::string, std::string> > devsToAppend;

  for (AEDeviceInfoList::iterator it1 = list.begin(); it1 != list.end(); ++it1)
  {
    bool replaceName = false;

    for (AEDeviceInfoList::iterator it2 = it1+1; it2 != list.end(); ++it2)
    {
      if (it1->m_displayName == it2->m_displayName
       && it1->m_displayNameExtra == it2->m_displayNameExtra)
      {
        /* something needs to be done */
        std::string cardString1 = GetParamFromName(it1->m_deviceName, "CARD");
        std::string cardString2 = GetParamFromName(it2->m_deviceName, "CARD");

        if (cardString1 != cardString2)
        {
          /* card name differs, add identifiers to all devices */
          cardsToAppend.insert(cardString1);
          cardsToAppend.insert(cardString2);
          continue;
        }

        std::string devString1 = GetParamFromName(it1->m_deviceName, "DEV");
        std::string devString2 = GetParamFromName(it2->m_deviceName, "DEV");

        if (devString1 != devString2)
        {
          /* device number differs, add identifiers to all such devices */
          devsToAppend.insert(std::make_pair(it1->m_deviceName.substr(0, it1->m_deviceName.find(':')), cardString1));
          devsToAppend.insert(std::make_pair(it2->m_deviceName.substr(0, it2->m_deviceName.find(':')), cardString2));
          continue;
        }

        /* if we got here, the configuration is really weird, just append the whole device string */
        replaceName = true;
        it2->m_displayName += " (" + it2->m_deviceName + ")";
      }
    }

    if (replaceName)
      it1->m_displayName = it1->m_displayName + " (" + it1->m_deviceName + ")";
  }

  for (std::set<std::string>::iterator it = cardsToAppend.begin();
       it != cardsToAppend.end(); ++it)
  {
    for (AEDeviceInfoList::iterator itl = list.begin(); itl != list.end(); ++itl)
    {
      std::string cardString = GetParamFromName(itl->m_deviceName, "CARD");
      if (cardString == *it)
        /* "HDA NVidia (NVidia)", "HDA NVidia (NVidia_2)", ... */
        itl->m_displayName += " (" + cardString + ")";
    }
  }

  for (std::set<std::pair<std::string, std::string> >::iterator it = devsToAppend.begin();
       it != devsToAppend.end(); ++it)
  {
    for (AEDeviceInfoList::iterator itl = list.begin(); itl != list.end(); ++itl)
    {
      std::string baseName = itl->m_deviceName.substr(0, itl->m_deviceName.find(':'));
      std::string cardString = GetParamFromName(itl->m_deviceName, "CARD");
      if (baseName == it->first && cardString == it->second)
      {
        std::string devString = GetParamFromName(itl->m_deviceName, "DEV");
        /* "HDMI #0", "HDMI #1" ... */
        itl->m_displayNameExtra += " #" + devString;
      }
    }
  }
}

AEDeviceType CAESinkALSA::AEDeviceTypeFromName(const std::string &name)
{
  if (name.substr(0, 4) == "hdmi")
    return AE_DEVTYPE_HDMI;
  else if (name.substr(0, 6) == "iec958" || name.substr(0, 5) == "spdif")
    return AE_DEVTYPE_IEC958;

  return AE_DEVTYPE_PCM;
}

std::string CAESinkALSA::GetParamFromName(const std::string &name, const std::string &param)
{
  /* name = "hdmi:CARD=x,DEV=y" param = "CARD" => return "x" */
  size_t parPos = name.find(param + '=');
  if (parPos != std::string::npos)
  {
    parPos += param.size() + 1;
    return name.substr(parPos, name.find_first_of(",'\"", parPos)-parPos);
  }

  return "";
}

void CAESinkALSA::EnumerateDevice(AEDeviceInfoList &list, const std::string &device, const std::string &description, snd_config_t *config)
{
  snd_pcm_t *pcmhandle = NULL;
  if (!OpenPCMDevice(device, "", ALSA_MAX_CHANNELS, &pcmhandle, config))
    return;

  snd_pcm_info_t *pcminfo;
  snd_pcm_info_alloca(&pcminfo);
  memset(pcminfo, 0, snd_pcm_info_sizeof());

  int err = snd_pcm_info(pcmhandle, pcminfo);
  if (err < 0)
  {
    CLog::Log(LOGINFO, "CAESinkALSA - Unable to get pcm_info for \"{}\"", device);
    snd_pcm_close(pcmhandle);
  }

  int cardNr = snd_pcm_info_get_card(pcminfo);

  CAEDeviceInfo info;
  info.m_deviceName = device;
  info.m_deviceType = AEDeviceTypeFromName(device);

  if (cardNr >= 0)
  {
    // Hades: where the card is, and whether the PCM of an output not named as an HDMI one plays
    // to a graphics output (for the windowing system: KODI::UTILS::CSoundOutputsInUse); not from
    // a pcm_info that could not be read
    if (err >= 0)
    {
      CardDeviceOf(cardNr, info.m_cardDevice, info.m_cardSuppliers, info.m_cardOnUsb);
      const int pcmDevice = snd_pcm_info_get_device(pcminfo);
      if (info.m_deviceType != AE_DEVTYPE_HDMI && pcmDevice >= 0)
        AskDisplayPcm(cardNr, pcmDevice, info, config);
    }

    /* "HDA NVidia", "HDA Intel", "HDA ATI HDMI", "SB Live! 24-bit External", ... */
    char *cardName;
    if (snd_card_get_name(cardNr, &cardName) == 0)
    {
      info.m_displayName = cardName;
      free(cardName);
    }

    if (info.m_deviceType == AE_DEVTYPE_HDMI && info.m_displayName.size() > 5 &&
        info.m_displayName.substr(info.m_displayName.size()-5) == " HDMI")
    {
      /* We already know this is HDMI, strip it */
      info.m_displayName.erase(info.m_displayName.size()-5);
    }

    /* "CONEXANT Analog", "USB Audio", "HDMI 0", "ALC889 Digital" ... */
    std::string pcminfoName = snd_pcm_info_get_name(pcminfo);

    /*
     * Filter "USB Audio", in those cases snd_card_get_name() is more
     * meaningful already
     */
    if (pcminfoName != "USB Audio")
      info.m_displayNameExtra = pcminfoName;

    if (info.m_deviceType == AE_DEVTYPE_HDMI)
    {
      /* replace, this was likely "HDMI 0" */
      info.m_displayNameExtra = "HDMI";

      int dev = snd_pcm_info_get_device(pcminfo);

      if (dev >= 0)
      {
        /* lets see if we can get ELD info */

        snd_ctl_t *ctlhandle;
        std::stringstream sstr;
        sstr << "hw:" << cardNr;
        std::string strHwName = sstr.str();

        if (snd_ctl_open_lconf(&ctlhandle, strHwName.c_str(), 0, config) == 0)
        {
          snd_hctl_t *hctl;
          if (snd_hctl_open_ctl(&hctl, ctlhandle) == 0)
          {
            snd_hctl_load(hctl);
            bool badHDMI = false;

#if !defined(HAVE_X11)
            /* add ELD to monitoring */
            const auto controlMonitor =
                CServiceBroker::GetPlatform().GetService<CALSAHControlMonitor>();
            controlMonitor->Add(strHwName, SND_CTL_ELEM_IFACE_PCM, dev, "ELD");
#endif

            if (!GetELD(hctl, dev, info, badHDMI))
              CLog::Log(LOGDEBUG,
                        "CAESinkALSA - Unable to obtain ELD information for device \"{}\" (not "
                        "supported by device, or kernel older than 3.2)",
                        device);

            /* snd_hctl_close also closes ctlhandle */
            snd_hctl_close(hctl);

            if (badHDMI)
            {
              /*
               * Warn about disconnected devices, but keep them enabled
               * Detection can go wrong on Intel, Nvidia and on all
               * AMD (fglrx) hardware, so it is not safe to close those
               * handles
               */
              CLog::Log(LOGDEBUG,
                        "CAESinkALSA - HDMI device \"{}\" may be unconnected (no ELD data)",
                        device);
            }
          }
          else
          {
            snd_ctl_close(ctlhandle);
          }
        }
      }
    }
    else if (info.m_deviceType == AE_DEVTYPE_IEC958)
    {
      /* append instead of replace, pcminfoName is useful for S/PDIF */
      if (!info.m_displayNameExtra.empty())
        info.m_displayNameExtra += ' ';
      info.m_displayNameExtra += "S/PDIF";

      info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_AC3);
      info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE);
      info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTS_1024);
      info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTS_2048);
      info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTS_512);
      info.m_dataFormats.push_back(AE_FMT_RAW);
    }
    else if (info.m_displayNameExtra.empty())
    {
      /* for USB audio, it gets a bit confusing as there is
       * - "SB Live! 24-bit External"
       * - "SB Live! 24-bit External, S/PDIF"
       * so add "Analog" qualifier to the first one */
      info.m_displayNameExtra = "Analog";
    }

    /* "default" is a device that will be used for all inputs, while
     * "@" will be mangled to front/default/surroundXX as necessary */
    if (device == "@" || device == "default")
    {
      /* Make it "Default (whatever)" */
      info.m_displayName = "Default (" + info.m_displayName + (info.m_displayNameExtra.empty() ? "" : " " + info.m_displayNameExtra + ")");
      info.m_displayNameExtra = "";
    }

  }
  else
  {
    /* virtual devices: "default", "pulse", ... */
    /* description can be e.g. "PulseAudio Sound Server" - for hw devices it is
     * normally uninteresting, like "HDMI Audio Output" or "Default Audio Device",
     * so we only use it for virtual devices that have no better display name */
    info.m_displayName = description;
  }

  snd_pcm_hw_params_t *hwparams;
  snd_pcm_hw_params_alloca(&hwparams);
  memset(hwparams, 0, snd_pcm_hw_params_sizeof());

  /* ensure we can get a playback configuration for the device */
  if (snd_pcm_hw_params_any(pcmhandle, hwparams) < 0)
  {
    CLog::Log(LOGINFO, "CAESinkALSA - No playback configurations available for device \"{}\"",
              device);
    snd_pcm_close(pcmhandle);
    return;
  }

  /* detect the available sample rates */
  for (unsigned int *rate = ALSASampleRateList; *rate != 0; ++rate)
    if (snd_pcm_hw_params_test_rate(pcmhandle, hwparams, *rate, 0) >= 0)
      info.m_sampleRates.push_back(*rate);

  /* detect the channels available */
  int channels = 0;
  for (int i = ALSA_MAX_CHANNELS; i >= 1; --i)
  {
    /* Reopen the device if needed on the special "surroundXX" cases */
    if (info.m_deviceType == AE_DEVTYPE_PCM && (i == 8 || i == 6 || i == 4))
      OpenPCMDevice(device, "", i, &pcmhandle, config);

    if (snd_pcm_hw_params_test_channels(pcmhandle, hwparams, i) >= 0)
    {
      channels = i;
      break;
    }
  }

  if (device == "default" && channels == 2)
  {
    /* This looks like the ALSA standard default stereo dmix device, we
     * probably want to use "@" instead to get surroundXX. */
    snd_pcm_close(pcmhandle);
    EnumerateDevice(list, "@", description, config);
    return;
  }

  CAEChannelInfo alsaChannels;
  snd_pcm_chmap_query_t** alsaMaps = snd_pcm_query_chmaps(pcmhandle);
  bool useEldChannels = (info.m_channels.Count() > 0);
  if (alsaMaps)
  {
    int i = 0;
    for (snd_pcm_chmap_query_t* alsaMap = alsaMaps[i++];
        alsaMap; alsaMap = alsaMaps[i++])
    {
      CAEChannelInfo AEmap = ALSAchmapToAEChannelMap(&alsaMap->map);
      alsaChannels.AddMissingChannels(AEmap);
      if (!useEldChannels)
        info.m_channels.AddMissingChannels(AEmap);
    }
    snd_pcm_free_chmaps(alsaMaps);
  }
  else
  {
    for (int i = 0; i < channels; ++i)
    {
      if (!info.m_channels.HasChannel(LegacyALSAChannelMap[i]))
        info.m_channels += LegacyALSAChannelMap[i];
      alsaChannels += LegacyALSAChannelMap[i];
    }
  }

  /* remove the channels from m_channels that we cant use */
  info.m_channels.ResolveChannels(alsaChannels);

  /* detect the PCM sample formats that are available */
  for (enum AEDataFormat i = AE_FMT_MAX; i > AE_FMT_INVALID; i = (enum AEDataFormat)((int)i - 1))
  {
    if (i == AE_FMT_RAW || i == AE_FMT_MAX)
      continue;
    snd_pcm_format_t fmt = AEFormatToALSAFormat(i);
    if (fmt == SND_PCM_FORMAT_UNKNOWN)
      continue;

    // Hades: none of more than 16 bits for a display that takes PCM of fewer than 24 bits (its
    // ELD, read above: AE::PCM::FormatFitsDisplay())
    if (snd_pcm_hw_params_test_format(pcmhandle, hwparams, fmt) >= 0 &&
        AE::PCM::FormatFitsDisplay(CAEUtil::DataFormatToBits(i), info.m_maxPcmBits))
      info.m_dataFormats.push_back(i);
  }

  if (info.m_deviceType == AE_DEVTYPE_HDMI)
  {
    // we don't trust ELD information and push back our supported formats explicitly
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_AC3);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTSHD);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTSHD_MA);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTSHD_CORE);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTS_1024);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTS_2048);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_DTS_512);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_EAC3);
    info.m_streamTypes.push_back(CAEStreamInfo::STREAM_TYPE_TRUEHD);

    // indicate that we can do AE_FMT_RAW
    info.m_dataFormats.push_back(AE_FMT_RAW);
  }

  snd_pcm_close(pcmhandle);
  info.m_wantsIECPassthrough = true;
  list.push_back(info);
}

bool CAESinkALSA::GetELD(snd_hctl_t *hctl, int device, CAEDeviceInfo& info, bool& badHDMI)
{
  badHDMI = false;

  snd_ctl_elem_id_t    *id;
  snd_ctl_elem_info_t  *einfo;
  snd_ctl_elem_value_t *control;
  snd_hctl_elem_t      *elem;

  snd_ctl_elem_id_alloca(&id);
  memset(id, 0, snd_ctl_elem_id_sizeof());

  snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_PCM);
  snd_ctl_elem_id_set_name     (id, "ELD" );
  snd_ctl_elem_id_set_device   (id, device);
  elem = snd_hctl_find_elem(hctl, id);
  // Hades: whether the PCM has an ELD control at all (CAEDeviceInfo::m_displayPcm)
  info.m_displayPcm = elem ? CAEDeviceInfo::DisplayPcm::YES : CAEDeviceInfo::DisplayPcm::NO;
  if (!elem)
    return false;

  snd_ctl_elem_info_alloca(&einfo);
  memset(einfo, 0, snd_ctl_elem_info_sizeof());

  if (snd_hctl_elem_info(elem, einfo) < 0)
    return false;

  if (!snd_ctl_elem_info_is_readable(einfo))
    return false;

  if (snd_ctl_elem_info_get_type(einfo) != SND_CTL_ELEM_TYPE_BYTES)
    return false;

  snd_ctl_elem_value_alloca(&control);
  memset(control, 0, snd_ctl_elem_value_sizeof());

  if (snd_hctl_elem_read(elem, control) < 0)
    return false;

  int dataLength = snd_ctl_elem_info_get_count(einfo);
  /* if there is no ELD data, then its a bad HDMI device, either nothing attached OR an invalid nVidia HDMI device
   * OR the driver doesn't properly support ELD (notably ATI/AMD, 2012-05) */
  if (!dataLength)
  {
    badHDMI = true;
    info.m_display = CAEDeviceInfo::Display::ABSENT;
  }
  else
  {
    CAEELDParser::Parse(
      (const uint8_t*)snd_ctl_elem_value_get_bytes(control),
      dataLength,
      info
    );
    info.m_display = CAEDeviceInfo::Display::PRESENT;
    // Hades: and the ELD itself, for the speakers that the display or receiver declares
    const auto* eld = static_cast<const uint8_t*>(snd_ctl_elem_value_get_bytes(control));
    info.m_eld.assign(eld, eld + dataLength);
  }

  info.m_deviceType = AE_DEVTYPE_HDMI;
  return true;
}

void CAESinkALSA::sndLibErrorHandler(const char *file, int line, const char *function, int err, const char *fmt, ...)
{
  if (!CServiceBroker::GetLogging().CanLogComponent(LOGAUDIO))
    return;

  va_list arg;
  va_start(arg, fmt);
  char *errorStr;
  if (vasprintf(&errorStr, fmt, arg) >= 0)
  {
    CLog::Log(LOGINFO, "CAESinkALSA - ALSA: {}:{}:({}) {}{}{}", file, line, function, errorStr,
              err ? ": " : "", err ? snd_strerror(err) : "");
    free(errorStr);
  }
  va_end(arg);
}

void CAESinkALSA::Cleanup()
{
#if HAVE_LIBUDEV
  const auto deviceMonitor = CServiceBroker::GetPlatform().GetService<CALSADeviceMonitor>();
  deviceMonitor->Stop();
#endif

#if !defined(HAVE_X11)
  const auto controlMonitor = CServiceBroker::GetPlatform().GetService<CALSAHControlMonitor>();
  controlMonitor->Clear();
#endif
}
