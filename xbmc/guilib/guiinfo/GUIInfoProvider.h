/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "guilib/guiinfo/GUIInfoValue.h"
#include "guilib/guiinfo/IGUIInfoProvider.h"

#include <memory>

namespace KODI::GUILIB::GUIINFO
{

class CGUIInfo;

//! The information of the playing streams that the info providers show
struct AVStreamsInfo
{
  VideoStreamInfo video;
  AudioStreamInfo audio;
  SubtitleStreamInfo subtitle;
};

class CGUIInfoProvider : public IGUIInfoProvider
{
public:
  CGUIInfoProvider() = default;
  ~CGUIInfoProvider() override = default;

  bool GetFallbackLabel(std::string& value,
                        const CFileItem* item,
                        int contextWindow,
                        const CGUIInfo& info,
                        std::string* fallback) override
  {
    return false;
  }

  void UpdateAVInfo(const AudioStreamInfo& audioInfo,
                    const VideoStreamInfo& videoInfo,
                    const SubtitleStreamInfo& subtitleInfo) override
  {
    auto avInfo = std::make_shared<AVStreamsInfo>();
    avInfo->video = videoInfo;
    avInfo->audio = audioInfo;
    avInfo->subtitle = subtitleInfo;
    m_avInfo.Set(std::move(avInfo));
  }

protected:
  /*!
   * \brief Call a function with the information of the playing streams, for the calling thread
   * (any; see CGUIInfoValue::Read()).
   * \param read called with the information; it keeps no reference into it after it returns
   * \return what read returns
   */
  template<typename F>
  auto ReadAVInfo(F&& read) const
  {
    return m_avInfo.Read([&read](const AVStreamsInfo* avInfo) { return read(*avInfo); });
  }

private:
  //! Set by the application's thread as the streams change, read by any thread
  CGUIInfoValue<AVStreamsInfo> m_avInfo{std::make_shared<const AVStreamsInfo>()};
};

} // namespace KODI::GUILIB::GUIINFO
