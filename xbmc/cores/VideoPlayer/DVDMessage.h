/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItem.h"
#include "cores/IPlayer.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string.h>
#include <string>
#include <utility>

struct DemuxPacket;

class CDVDMsg
{
public:
  // clang-format off
  enum Message
  {
    NONE = 1000,

    // messages used in the whole system
    GENERAL_RESYNC,                 //
    GENERAL_FLUSH,                  // flush all buffers
    GENERAL_RESET,                  // reset codecs for new data
    GENERAL_PAUSE,
    GENERAL_STREAMCHANGE,           //
    GENERAL_SYNCHRONIZE,            //
    GENERAL_GUI_ACTION,             // gui action of some sort
    GENERAL_EOF,                    // eof of stream

    // player core related messages (cVideoPlayer.cpp)
    PLAYER_SET_AUDIOSTREAM,         //
    PLAYER_SET_VIDEOSTREAM,         //
    PLAYER_SET_SUBTITLESTREAM,      //
    PLAYER_SET_SUBTITLESTREAM_VISIBLE, //
    PLAYER_SET_STATE,               // restore the VideoPlayer to a certain state
    PLAYER_SET_PROGRAM,
    PLAYER_SET_UPDATE_STREAM_DETAILS, // player should update file item stream details with its current streams
    PLAYER_SEEK,                    //
    PLAYER_SEEK_CHAPTER,            //
    PLAYER_SETSPEED,                // set the playback speed
    PLAYER_REQUEST_STATE,
    PLAYER_OPENFILE,
    PLAYER_STARTED,                 // sent whenever a sub player has finished it's first frame after open
    PLAYER_AVCHANGE,                // signal a change in audio, video or subtitle parameters
    PLAYER_ABORT,
    PLAYER_REPORT_STATE,
    PLAYER_FRAME_ADVANCE,
    PLAYER_DISPLAY_RESET,           // report display reset event
    PLAYER_AUDIO_OUTPUT_FAILED,     // no sink for the audio stream (CDVDMsgBool: accepted before)
    PLAYER_LEAVE_DISPLAY,           // Hades: the picture goes to another display (LeaveDisplay())

    // demuxer related messages
    DEMUXER_PACKET,                 // data packet
    DEMUXER_RESET,                  // reset the demuxer

    // video related messages
    VIDEO_SET_ASPECT,               // set aspectratio of video
    VIDEO_DRAIN,                    // wait for decoder to output last frame

    // subtitle related messages
    SUBTITLE_CLUTCHANGE,
    SUBTITLE_ADDFILE
  };
  // clang-format on

  explicit CDVDMsg(Message msg)
  {
    m_message = msg;
  }

  virtual ~CDVDMsg() = default;

  /**
   * checks for message type
   */
  inline bool IsType(Message msg)
  {
    return (m_message == msg);
  }

  inline Message GetMessageType()
  {
    return m_message;
  }

private:
  Message m_message;
};

////////////////////////////////////////////////////////////////////////////////
//////
////// GENERAL_ Messages
//////
////////////////////////////////////////////////////////////////////////////////

#define SYNCSOURCE_AUDIO  0x01
#define SYNCSOURCE_VIDEO  0x02
#define SYNCSOURCE_PLAYER 0x04
#define SYNCSOURCE_ANY    0x08

class CDVDMsgGeneralSynchronizePriv;
class CDVDMsgGeneralSynchronize : public CDVDMsg
{
public:
  CDVDMsgGeneralSynchronize(std::chrono::milliseconds timeout, unsigned int sources);
  ~CDVDMsgGeneralSynchronize() override;

  // waits until all threads waiting, released the object
  // if abort is set somehow
  bool Wait(std::chrono::milliseconds ms, unsigned int source);
  void Wait(std::atomic<bool>& abort, unsigned int source);

private:
  class CDVDMsgGeneralSynchronizePriv* m_p;
};

template <typename T>
class CDVDMsgType : public CDVDMsg
{
public:
  CDVDMsgType(Message type, const T &value)
    : CDVDMsg(type)
    , m_value(value)
  {}

  ~CDVDMsgType() override = default;

  operator T() { return m_value; }
  T m_value;
};

typedef CDVDMsgType<bool> CDVDMsgBool;
typedef CDVDMsgType<int> CDVDMsgInt;
typedef CDVDMsgType<double> CDVDMsgDouble;

////////////////////////////////////////////////////////////////////////////////
//////
////// PLAYER_ Messages
//////
////////////////////////////////////////////////////////////////////////////////

class CDVDMsgPlayerSetAudioStream : public CDVDMsg
{
public:
  //! \param retry the choice is not the user's: the player opens again the stream that it
  //! closed for want of an audio output
  explicit CDVDMsgPlayerSetAudioStream(int streamId, bool retry = false)
    : CDVDMsg(PLAYER_SET_AUDIOSTREAM), m_streamId(streamId), m_retry(retry)
  {
  }
  ~CDVDMsgPlayerSetAudioStream() override = default;

  int GetStreamId() { return m_streamId; }
  bool IsRetry() const { return m_retry; }
private:
  int m_streamId;
  bool m_retry;
};

class CDVDMsgPlayerSetVideoStream : public CDVDMsg
{
public:
  explicit CDVDMsgPlayerSetVideoStream(int streamId) : CDVDMsg(PLAYER_SET_VIDEOSTREAM) { m_streamId = streamId; }
  ~CDVDMsgPlayerSetVideoStream() override = default;

  int GetStreamId() const { return m_streamId; }
private:
  int m_streamId;
};

class CDVDMsgPlayerSetSubtitleStream : public CDVDMsg
{
public:
  // A list position alone can refer to another track by the time the player
  // processes the request. A new file can even reuse all three stream ids.
  CDVDMsgPlayerSetSubtitleStream(uint64_t playback, int source, int64_t demuxerId, int id)
    : CDVDMsg(PLAYER_SET_SUBTITLESTREAM),
      m_playback(playback),
      m_source(source),
      m_demuxerId(demuxerId),
      m_id(id)
  {
  }

  const uint64_t m_playback;
  const int m_source;
  const int64_t m_demuxerId;
  const int m_id;
};

class CDVDMsgPlayerSetState : public CDVDMsg
{
public:
  explicit CDVDMsgPlayerSetState(const std::string& state) : CDVDMsg(PLAYER_SET_STATE), m_state(state) {}
  ~CDVDMsgPlayerSetState() override = default;

  const std::string& GetState() const { return m_state; }

private:
  std::string m_state;
};

class CDVDMsgPlayerSeek : public CDVDMsg
{
public:
  struct CMode
  {
    double time = 0;
    bool relative = false;
    bool backward = false;
    bool accurate = true;
    bool sync = true;
    bool restore = true;
    bool trickplay = false;
    bool audioResync = false; //!< Log the reason only if this request is handled.
    int8_t resyncVideoLevel = -1; //!< Video queue percentage at the decision, if sampled.
  };

  explicit CDVDMsgPlayerSeek(CDVDMsgPlayerSeek::CMode mode) : CDVDMsg(PLAYER_SEEK),
    m_mode(mode)
  {}
  ~CDVDMsgPlayerSeek() override = default;

  //! Hades: when the seek was asked for, by the steady clock in ns (CSeekTrace)
  int64_t AskedNs() const { return m_askedNs; }
  //! Hades: the ticket of a seek that its asker did not wait for (CSeekPending): it goes with the
  //! message
  void SetPending(std::shared_ptr<void> ticket) { m_pending = std::move(ticket); }
  //! Hades: that ticket, taken from the message, for a step the player keeps (CSeekLeftOut)
  std::shared_ptr<void> TakePending() { return std::move(m_pending); }
  //! Hades: the offset that the asker of the seek announced (SeekFinished()), which the player
  //! reports again as it handles the seek, instead of 0
  void SetOffset(int64_t offsetMs) { m_offsetMs = offsetMs; }
  int64_t GetOffset() const { return m_offsetMs; }

  double GetTime() { return m_mode.time; }
  bool GetRelative() { return m_mode.relative; }
  bool GetBackward() { return m_mode.backward; }
  bool GetAccurate() { return m_mode.accurate; }
  bool GetRestore() { return m_mode.restore; }
  bool GetTrickPlay() { return m_mode.trickplay; }
  bool GetSync() { return m_mode.sync; }
  bool IsAudioResync() const { return m_mode.audioResync; }
  int8_t GetResyncVideoLevel() const { return m_mode.resyncVideoLevel; }

private:
  CMode m_mode;
  int64_t m_askedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  std::shared_ptr<void> m_pending;
  int64_t m_offsetMs = 0;
};

class CDVDMsgPlayerSeekChapter : public CDVDMsg
{
  public:
    explicit CDVDMsgPlayerSeekChapter(int iChapter)
      : CDVDMsg(PLAYER_SEEK_CHAPTER)
      , m_iChapter(iChapter)
    {}
    ~CDVDMsgPlayerSeekChapter() override = default;

    int GetChapter() const { return m_iChapter; }

  private:

    int m_iChapter;
};

class CDVDMsgPlayerSetSpeed : public CDVDMsg
{
public:
  struct SpeedParams
  {
    int m_speed;
    bool m_isTempo;
  };

  explicit CDVDMsgPlayerSetSpeed(SpeedParams params)
  : CDVDMsg(PLAYER_SETSPEED)
  , m_params(params)
  {}
  ~CDVDMsgPlayerSetSpeed() override = default;

  int GetSpeed() const { return m_params.m_speed; }
  bool IsTempo() const { return m_params.m_isTempo; }

private:

  SpeedParams m_params;

};

class CDVDMsgOpenFile : public CDVDMsg
{
public:
  struct FileParams
  {
    CFileItem m_item;
    CPlayerOptions m_options;
  };

  explicit CDVDMsgOpenFile(const FileParams &params)
  : CDVDMsg(PLAYER_OPENFILE)
  , m_params(params)
  {}
  ~CDVDMsgOpenFile() override = default;

  CFileItem& GetItem() { return m_params.m_item; }
  CPlayerOptions& GetOptions() { return m_params.m_options; }

private:

  FileParams m_params;
};

////////////////////////////////////////////////////////////////////////////////
//////
////// DEMUXER_ Messages
//////
////////////////////////////////////////////////////////////////////////////////

class CDVDMsgDemuxerPacket : public CDVDMsg
{
public:
  CDVDMsgDemuxerPacket(DemuxPacket* packet, bool drop = false);
  ~CDVDMsgDemuxerPacket() override;
  DemuxPacket* GetPacket() { return m_packet; }
  unsigned int GetPacketSize();
  bool GetPacketDrop() { return m_drop; }
  DemuxPacket* m_packet;
  bool m_drop;
};

class CDVDMsgDemuxerReset : public CDVDMsg
{
public:
  CDVDMsgDemuxerReset() : CDVDMsg(DEMUXER_RESET)  {}
  ~CDVDMsgDemuxerReset() override = default;
};



////////////////////////////////////////////////////////////////////////////////
//////
////// VIDEO_ Messages
//////
////////////////////////////////////////////////////////////////////////////////


////////////////////////////////////////////////////////////////////////////////
//////
////// SUBTITLE_ Messages
//////
////////////////////////////////////////////////////////////////////////////////

class CDVDMsgSubtitleClutChange : public CDVDMsg
{
public:
  explicit CDVDMsgSubtitleClutChange(uint8_t* data) : CDVDMsg(SUBTITLE_CLUTCHANGE) { memcpy(m_data, data, 16*4); }
  ~CDVDMsgSubtitleClutChange() override = default;

  uint8_t m_data[16][4];
};
