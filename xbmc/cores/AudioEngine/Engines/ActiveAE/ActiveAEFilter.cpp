/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAEFilter.h"
#include "utils/log.h"
#include "utils/StringUtils.h"
#include <algorithm>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libswresample/swresample.h>
}

using namespace ActiveAE;

CActiveAEFilter::CActiveAEFilter()
{
  m_pFilterGraph = nullptr;
  m_pFilterCtxIn = nullptr;
  m_pFilterCtxOut = nullptr;
  m_pOutFrame = nullptr;
  m_pConvertCtx = nullptr;
  m_pConvertFrame = nullptr;
  m_needConvert = false;
}

CActiveAEFilter::~CActiveAEFilter()
{
  CloseFilter();
}

void CActiveAEFilter::Init(AVSampleFormat fmt, int sampleRate, uint64_t channelLayout)
{
  m_sampleFormat = fmt;
  m_sampleRate = sampleRate;
  m_channelLayout = channelLayout;
  CloseFilter();
}

bool CActiveAEFilter::SetTempo(float tempo)
{
  CloseFilter();
  if (tempo == 1.0f)
    return true;

  m_tempo = tempo;
  if (!CreateFilterGraph() || !CreateAtempoFilter())
  {
    CloseFilter();
    return false;
  }

  return true;
}

bool CActiveAEFilter::ChangeTempo(float tempo)
{
  if (!IsActive() || m_tempo == 1.0f || tempo == 1.0f)
    return false;

  const std::string arg = StringUtils::Format("{:f}", tempo);
  if (avfilter_graph_send_command(m_pFilterGraph, "atempo", "tempo", arg.c_str(), nullptr, 0, 0) <
      0)
    return false;

  m_tempo = tempo;
  return true;
}

bool CActiveAEFilter::CreateFilterGraph()
{
  const char* format = av_get_sample_fmt_name(m_sampleFormat);
  if (!format || m_sampleRate <= 0)
    return false;

  m_pFilterGraph = avfilter_graph_alloc();
  if (!m_pFilterGraph)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateFilterGraph - unable to alloc filter graph");
    return false;
  }

  const AVFilter* srcFilter = avfilter_get_by_name("abuffer");
  const AVFilter* outFilter = avfilter_get_by_name("abuffersink");
  if (!srcFilter || !outFilter)
    return false;

  std::string args = StringUtils::Format(
      "time_base=1/{}:sample_rate={}:sample_fmt={}:channel_layout={}", m_sampleRate, m_sampleRate,
      format, m_channelLayout);

  int ret = avfilter_graph_create_filter(&m_pFilterCtxIn, srcFilter, "in", args.c_str(), NULL, m_pFilterGraph);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateFilterGraph - avfilter_graph_create_filter: src");
    return false;
  }

  ret = avfilter_graph_create_filter(&m_pFilterCtxOut, outFilter, "out", NULL, NULL, m_pFilterGraph);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateFilterGraph - avfilter_graph_create_filter: out");
    return false;
  }

  m_pOutFrame = av_frame_alloc();
  return m_pOutFrame != nullptr;
}

bool CActiveAEFilter::CreateAtempoFilter()
{
  const AVFilter* atempo = avfilter_get_by_name("atempo");
  if (!atempo)
    return false;

  m_pFilterCtxAtempo = avfilter_graph_alloc_filter(m_pFilterGraph, atempo, "atempo");
  if (!m_pFilterCtxAtempo)
    return false;

  std::string args = StringUtils::Format("tempo={:f}", m_tempo);
  int ret = avfilter_init_str(m_pFilterCtxAtempo, args.c_str());

  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateAtempoFilter - avfilter_init_str failed");
    return false;
  }

  ret = avfilter_link(m_pFilterCtxIn, 0, m_pFilterCtxAtempo, 0);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateAtempoFilter - avfilter_link failed for in filter");
    return false;
  }

  ret = avfilter_link(m_pFilterCtxAtempo, 0, m_pFilterCtxOut, 0);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateAtempoFilter - avfilter_link failed for out filter");
    return false;
  }

  ret = avfilter_graph_config(m_pFilterGraph, NULL);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CActiveAEFilter::CreateAtempoFilter - avfilter_graph_config failed");
    return false;
  }

  m_needConvert = false;
  if (m_pFilterCtxAtempo->outputs[0]->format != m_sampleFormat)
  {
    m_needConvert = true;
    m_pConvertCtx = swr_alloc();
    m_pConvertFrame = av_frame_alloc();
    if (!m_pConvertCtx || !m_pConvertFrame)
      return false;
  }

  m_hasData = false;
  m_needData = true;
  m_filterEof = false;
  m_started = false;
  m_ptsInitialized = false;

  return true;
}

void CActiveAEFilter::CloseFilter()
{
  if (m_pFilterGraph)
  {
    avfilter_graph_free(&m_pFilterGraph);

    m_pFilterCtxIn = nullptr;
    m_pFilterCtxOut = nullptr;
  }

  if (m_pOutFrame)
  {
    av_channel_layout_uninit(&m_pOutFrame->ch_layout);
    av_frame_free(&m_pOutFrame);
  }

  if (m_pConvertFrame)
    av_frame_free(&m_pConvertFrame);

  if (m_pConvertCtx)
    swr_free(&m_pConvertCtx);

  m_pFilterCtxAtempo = nullptr;
  m_SamplesIn = 0;
  m_SamplesOut = 0;
  m_samplesConsumed = 0.0;
  m_tempo = 1.0f;
  m_hasData = false;
  m_filterEof = false;
  m_needData = false;
  m_started = false;
  m_ptsInitialized = false;
}

int CActiveAEFilter::ProcessFilter(uint8_t **dst_buffer, int dst_samples, uint8_t **src_buffer, int src_samples, int src_bufsize)
{
  if (m_filterEof)
  {
    if (src_samples)
    {
      CLog::Log(LOGERROR, "CActiveAEFilter::ProcessFilter - adding data while already eof");
      return -1;
    }
    return 0;
  }

  int result;

  if (src_samples)
  {
    AVFrame *frame = av_frame_alloc();
    if (!frame)
      return -1;

    av_channel_layout_uninit(&frame->ch_layout);
    av_channel_layout_from_mask(&frame->ch_layout, m_channelLayout);
    int channels = frame->ch_layout.nb_channels;
    frame->sample_rate = m_sampleRate;
    frame->nb_samples = src_samples;
    frame->format = m_sampleFormat;
    if (!m_ptsInitialized)
    {
      frame->pts = 0;
      m_ptsInitialized = true;
    }

    m_SamplesIn += src_samples;

    result = avcodec_fill_audio_frame(frame, channels, m_sampleFormat,
                             src_buffer[0], src_bufsize, 16);
    if (result < 0)
    {
      av_channel_layout_uninit(&frame->ch_layout);
      av_frame_free(&frame);
      CLog::Log(LOGERROR, "CActiveAEFilter::ProcessFilter - avcodec_fill_audio_frame failed");
      m_filterEof = true;
      return -1;
    }

    result = av_buffersrc_write_frame(m_pFilterCtxIn, frame);
    av_channel_layout_uninit(&frame->ch_layout);
    av_frame_free(&frame);
    if (result < 0)
    {
      CLog::Log(LOGERROR, "CActiveAEFilter::ProcessFilter - av_buffersrc_add_frame failed");
      m_filterEof = true;
      return -1;
    }

    m_started = true;
  }
  else if (!m_filterEof && m_needData)
  {
    result = av_buffersrc_write_frame(m_pFilterCtxIn, nullptr);
    if (result < 0)
    {
      CLog::Log(LOGERROR, "CActiveAEFilter::ProcessFilter - av_buffersrc_add_frame");
      m_filterEof = true;
      return -1;
    }

    if (!m_started)
    {
      m_filterEof = true;
      return 0;
    }
  }

  if (!m_hasData && m_started)
  {
    m_needData = false;
    AVFrame *outFrame = m_needConvert ? m_pConvertFrame : m_pOutFrame;

    result = av_buffersink_get_frame(m_pFilterCtxOut, outFrame);

    if (result  == AVERROR(EAGAIN))
    {
      m_needData = true;
      return 0;
    }
    else if (result == AVERROR_EOF)
    {
      result = av_buffersink_get_frame(m_pFilterCtxOut, outFrame);
      m_filterEof = true;
      if (result < 0)
        return 0;
    }
    else if (result < 0)
    {
      CLog::Log(LOGERROR, "CActiveAEFilter::ProcessFilter - av_buffersink_get_frame");
      m_filterEof = true;
      return -1;
    }

    // the frames that the filter gave so far: atempo stamps each frame it gives with the number of
    // its first one (counted from 0 in 1/rate: the source starts at pts 0, CreateFilterGraph()),
    // so they end where this one ends. Its own frames are counted on their own while they are
    // handed out (GetBufferedSamples()); with the pts alone, the frame in hand was counted inside
    // the filter as well, and every buffer of a stream through atempo was stamped a frame early
    // (50 ms at 48 kHz): the sync by resampling read the sound 50 ms behind where it played.
    const int64_t samplesOut = outFrame->pts + outFrame->nb_samples;
    m_samplesConsumed +=
        static_cast<double>(samplesOut - m_SamplesOut) * static_cast<double>(m_tempo);
    m_SamplesOut = samplesOut;

    if (m_needConvert)
    {
      av_frame_unref(m_pOutFrame);
      m_pOutFrame->format = m_sampleFormat;
      av_channel_layout_uninit(&m_pOutFrame->ch_layout);
      av_channel_layout_from_mask(&m_pOutFrame->ch_layout, m_channelLayout);
      m_pOutFrame->sample_rate = m_sampleRate;
      result = swr_convert_frame(m_pConvertCtx, m_pOutFrame, m_pConvertFrame);
      av_frame_unref(m_pConvertFrame);
      if (result < 0)
      {
        CLog::Log(LOGERROR, "CActiveAEFilter::ProcessFilter - swr_convert_frame failed");
        m_filterEof = true;
        return -1;
      }
    }

    m_hasData = true;
    m_sampleOffset = 0;
  }

  if (m_hasData)
  {
    AVChannelLayout layout = {};
    av_channel_layout_from_mask(&layout, m_channelLayout);
    int channels = layout.nb_channels;
    av_channel_layout_uninit(&layout);
    int planes = av_sample_fmt_is_planar(m_sampleFormat) ? channels : 1;
    int samples = std::min(dst_samples, m_pOutFrame->nb_samples - m_sampleOffset);
    int bytes = samples * av_get_bytes_per_sample(m_sampleFormat) * channels / planes;
    int bytesOffset = m_sampleOffset * av_get_bytes_per_sample(m_sampleFormat) * channels / planes;
    for (int i=0; i<planes; i++)
    {
      memcpy(dst_buffer[i], m_pOutFrame->extended_data[i] + bytesOffset, bytes);
    }
    m_sampleOffset += samples;

    if (m_sampleOffset >= m_pOutFrame->nb_samples)
    {
      av_frame_unref(m_pOutFrame);
      m_hasData = false;
    }

    return samples;
  }

  return 0;
}

bool CActiveAEFilter::IsEof() const
{
  return m_filterEof;
}

bool CActiveAEFilter::NeedData() const
{
  return m_needData;
}

bool CActiveAEFilter::IsActive() const
{
  return m_pFilterGraph != nullptr && !m_filterEof;
}

int CActiveAEFilter::GetBufferedSamples() const
{
  int ret = static_cast<int>(static_cast<double>(m_SamplesIn) - m_samplesConsumed);
  if (m_hasData)
  {
    ret += (m_pOutFrame->nb_samples - m_sampleOffset);
  }
  return ret;
}
