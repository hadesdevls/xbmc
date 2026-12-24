/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BlurayGraphicsRange.h"
#include "BlurayPip.h"
#include "BlurayPreroll.h"
#include "BlurayStateSerializer.h"
#include "BlurayTitleTime.h"
#include "DVDInputStream.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/VideoPlayer/DVDDemuxers/BlurayOffsetMetadata.h"
#include "filesystem/BlurayJava.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "threads/CriticalSection.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif

#include <chrono>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

extern "C"
{
#include <libbluray/bluray.h>
#include <libbluray/bluray-version.h>
#include <libbluray/keys.h>
#include <libbluray/overlay.h>
#include <libbluray/player_settings.h>
#include "DVDInputStreamFile.h"
}

#define MAX_PLAYLIST_ID 99999
#define MAX_CLIP_ID 99999
#define BD_EVENT_MENU_OVERLAY -1
#define BD_EVENT_MENU_ERROR   -2
#define BD_EVENT_ENC_ERROR    -3
// Hades: BD-J presentation timing. pData: const uint32_t*, the newest sequence number libbluray
// holds after a read (the player stamps it with where the read is); nullptr: the input stream
// waits inside a read for the BD-J application, release what the picture reached
#define BD_EVENT_BDJ_PRESENTATION_STAMP -4

#define HDMV_PID_VIDEO            0x1011
#define HDMV_PID_VIDEO_SS         0x1012
#define HDMV_PID_AUDIO_FIRST      0x1100
#define HDMV_PID_AUDIO_LAST       0x111f
#define HDMV_PID_PG_FIRST         0x1200
#define HDMV_PID_PG_LAST          0x121f
#define HDMV_PID_PG_HDR_FIRST     0x12a0
#define HDMV_PID_PG_HDR_LAST      0x12bf
#define HDMV_PID_IG_FIRST         0x1400
#define HDMV_PID_IG_LAST          0x141f

class CDVDInputStreamBlurayFile;
class CDVDOverlayImage;
class IVideoPlayer;

class CDVDInputStreamBluray
  : public CDVDInputStream
  , public CDVDInputStream::IDisplayTime
  , public CDVDInputStream::IChapter
  , public CDVDInputStream::IPosTime
  , public CDVDInputStream::IMenus
{
public:
  CDVDInputStreamBluray() = delete;
  CDVDInputStreamBluray(IVideoPlayer* player, const CFileItem& fileitem);
  ~CDVDInputStreamBluray() override;
  bool Open() override;
  void Close() override;
  int Read(uint8_t* buf, int buf_size) override;
  int ReadBlocks(uint8_t* buf, int lba, int num_blocks);
  int64_t Seek(int64_t offset, int whence) override;
  bool IsEOF() override;
  int64_t GetLength() override;
  int GetBlockSize() override { return 6144; }
  ENextStream NextStream() override;


  /* IMenus */
  void ActivateButton() override { UserInput(BD_VK_ENTER); }
  void SelectButton(int iButton) override
  {
    if(iButton < 10)
      UserInput((bd_vk_key_e)(BD_VK_0 + iButton));
  }
  int  GetCurrentButton() override { return 0; }
  int  GetTotalButtons() override { return 0; }
  void OnUp() override  { UserInput(BD_VK_UP); }
  void OnDown() override  { UserInput(BD_VK_DOWN); }
  void OnLeft() override { UserInput(BD_VK_LEFT); }
  void OnRight() override { UserInput(BD_VK_RIGHT); }

  /*! \brief Open the Menu
  * \return true if the menu is successfully opened, false otherwise
  */
  bool OnMenu() override;
  void OnBack() override
  {
    if(IsInMenu())
      OnMenu();
  }
  void OnNext() override {}
  void OnPrevious() override {}

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  MenuType GetSupportedMenuType() override;

  bool IsInMenu() override;
  bool OnMouseMove(const CPoint &point) override  { return MouseMove(point); }
  bool OnMouseClick(const CPoint &point) override { return MouseClick(point); }
  void SkipStill() override;
  bool GetState(std::string& xmlstate) override;
  bool SetState(const std::string& xmlstate) override;
  bool CanSeek() override;


  void UserInput(bd_vk_key_e vk);
  //! Hades: whether the colour keys of the remote are for the disc now: a disc in navigation mode
  //! playing a BD-J title (its application may listen for them). The menus of HDMV have no use for
  //! them: libbluray's graphics controller ignores them.
  bool TakesColourKeys() const;
  //! Hades: a colour key (0 red, 1 green, 2 yellow, 3 blue) to the disc, if it takes them now
  //! (TakesColourKeys()); false if it was not given to it
  bool ColourKey(int colour);

  enum class Commentary
  {
    CHANGED, //!< another one is on, or none is
    REFUSED, //!< the disc does not let it be changed now
    NONE, //!< there is none here
    OFF, //!< the option is off (disc.secondaryvideo)
  };
  //! Hades: the next picture-in-picture commentary of the play item, or none after the last one,
  //! as a menu of the disc would choose it
  //! \param subtitles the PID of those of the film that are shown; -1: none
  Commentary NextCommentary(int subtitles);
  /*!
   * \brief Hades: a clip that has a commentary, to be read beside the film, and what is in its
   *        CLIPINF file. From any thread, while the disc is open
   */
  std::shared_ptr<CDVDInputStream> OpenPipClip(const std::string& clip) const;
  std::vector<uint8_t> ReadPipClipInfo(const std::string& clip) const;
  //! Hades: ... and where it is, from its beginning, for a program of the disc; nothing: it is over
  void TellPipTime(std::optional<double> time) const;
  bool MouseMove(const CPoint &point);
  bool MouseClick(const CPoint &point);

  int GetChapter() override;
  int GetChapterCount() override;
  void GetChapterName(std::string& name, int ch = -1) override;
  std::chrono::milliseconds GetChapterPos(int ch) override;
  bool SeekChapter(int ch) override;

  CDVDInputStream::IDisplayTime* GetIDisplayTime() override { return this; }
  int GetTotalTime() override;
  int GetTime() override;

  CDVDInputStream::IPosTime* GetIPosTime() override { return this; }
  bool PosTime(int ms) override;

  void GetStreamInfo(int pid, std::string &language);

  /*!
   * \brief Check whether a stream is the default of the playlist being played, ie. audio stream
   *        number 1 or presentation graphic stream number 1 of the current clip.
   * \param pid The packet identifier of the stream
   * \return True if the stream is the default audio or subtitle stream, false otherwise
   */
  bool IsDefaultStream(int pid) const;

  /*!
   * \brief Check whether the playlist being played presents a stream, ie. whether the stream
   *        number table of any of its play items lists it.
   * \param pid The packet identifier of the stream
   * \return False for an audio or subtitle stream the playlist does not present, true otherwise
   */
  bool IsPresentedStream(int pid) const;

  /*!
   * \brief Check whether a playlist presents a stream (see IsPresentedStream(int)). A playlist
   *        whose longest play item has no stream number table presents every stream its clip
   *        carries.
   * \param title The playlist
   * \param pid The packet identifier of the stream
   * \return False for an audio or subtitle stream the playlist does not present, true otherwise
   */
  static bool IsPresentedStream(const BLURAY_TITLE_INFO& title, int pid);

  /*!
   * \brief Hades: the audio stream that the player plays from now on (the user's choice, or the one
   *        Kodi opened for a playlist played directly) is told to the disc, as a player's own menu
   *        tells it (bd_select_stream(), its register PSR1): the disc's program and the play items
   *        after this one keep it, until the disc or the user chooses another. A stream that the
   *        stream number table of the play item does not list has no number to be told by: the
   *        disc is left as it is. While the play item that libbluray plays is not known yet (an
   *        event that changes it waits), it is told as soon as it is (ProcessEvent()).
   * \param pid The packet identifier of the stream
   */
  void SelectAudioStream(int pid);

  /*!
   * \brief Hades: the same for the subtitle stream (PSR2), and whether the subtitles are shown.
   * \param pid The packet identifier of the stream
   * \param visible Whether the player shows the subtitles
   */
  void SelectSubtitleStream(int pid, bool visible);

  /*!
   * \brief Hades: the frame rate that the stream number table of the play item being played
   *        declares for a video stream.
   * \param pid The packet identifier of the stream
   * \param num Filled in with the numerator of the rate
   * \param den Filled in with the denominator of the rate
   * \return False where the play item is not known, does not list the stream, or gives no rate
   */
  bool GetVideoStreamRate(int pid, int& num, int& den) const;

  /*!
   * \brief Hades: the format that the stream number table of the play item being played declares
   *        for a video stream (BlurayAnalysis.h)
   * \param pid The packet identifier of the stream; -1 for its main video
   * \return libbluray's format (bd_video_format_e); 0 where the play item is not known or does not
   *         list the stream
   */
  int GetVideoStreamFormat(int pid) const;

  /*!
   * \brief Hades: the first bytes of the clip of the play item being played, read apart from Read()
   *        (bd_open_file_dec(), as OpenClipStream()), for what CDVDDemuxFFmpeg tells FFmpeg before
   *        its analysis (BlurayAnalysis.h)
   * \param size At most this many bytes
   * \return Them; nothing where the play item is not known or its clip cannot be read
   */
  std::vector<uint8_t> ReadClipStart(size_t size);

  /*!
   * \brief Hades: how many bytes Read() has returned since the disc was opened.
   */
  uint64_t GetReadPos() const { return m_readPos; }

  /*!
   * \brief Hades: the play item that a byte returned by Read() was read from, for the timeline of
   *        a playlist played directly (see BlurayTitleTime.h).
   * \param readPos Where the byte is in what Read() has returned since the disc was opened
   * \return Its IN time and where it starts in the title; nothing for bytes read without title
   *         information. In navigation mode, only for the play items that a seamless join kept
   *         on the timeline of the play item the demuxer opened with (BlurayJoin.h): the bytes of
   *         that play item keep the clock of their clip.
   */
  std::optional<KODI::BLURAYTIMELINE::ClipTime> GetClipTime(uint64_t readPos) const;

  /*!
   * \brief Hades: whether the demuxer that reads from this input puts its packets on the timeline
   *        (GetClipTime()). A demuxer says so when it opens; in navigation mode a seamless join
   *        keeps the streams only where it does (BlurayJoin.h).
   */
  void SetTimelineReader(bool on) { m_timelineReader = on; }

  /*!
   * \brief Hades: libbluray gives the primary video of a play item from the random-access picture
   *        at or before its IN time (BlurayPreroll.h): the pictures presented before IN are for the
   *        decoder only.
   */
  bool HasVideoPreroll() const { return m_videoPreroll; }

  /*!
   * \brief Hades: the IN time (90 kHz, on the clock of its clip) of the play item that a byte
   *        returned by Read() was read for, in both modes (BlurayPreroll.h); nothing when not known.
   */
  std::optional<uint64_t> GetPresentationStart(uint64_t readPos) const;

  /*!
   * \brief Hades: the play item that a byte returned by Read() was read for, in both modes and
   *        whatever timeline its packets go on: its IN time and where it starts in the title
   *        (90 kHz), for the time of its packets on the title's timeline
   *        (DemuxPacket::titleShift); nothing when not known.
   */
  std::optional<KODI::BLURAYTIMELINE::ClipTime> GetPlayItemTime(uint64_t readPos) const;

  /*!
   * \brief Whether the playing title carries a stereoscopic (MVC) sub-path.
   *
   * The 3D extension sub-path is declared in the playlist extension data, which libbluray
   * parses but does not expose, so this comes from Kodi's own MPLS parser.
   *
   * \return true if the title has an MVC dependent view
   */
  bool IsStereoscopic() const;

  /*!
   * \brief Whether the disc carries 3D content at all, whatever is playing now.
   *
   * A playlist is only known once libbluray has run the disc far enough to choose one,
   * which in navigation mode is after the demuxer exists to read for it. The disc says
   * this up front, so it is what decides whether a second eye may need demuxing.
   *
   * \return true if the disc's application info declares 3D content
   */
  bool IsStereoscopicDisc() const;

  /*!
   * \brief Hades: whether the second view of a 3D disc is wanted here, as it was decided when
   *        this disc was opened (KODI::MULTIVIEW::DiscWanted())
   *
   * One answer for what the disc was told of the player, for whether its playlists are read
   * for their second view and for its demuxer: where it is false, all three are as they
   * always were.
   */
  bool IsSecondViewWanted() const { return m_secondViewWanted; }

  /*!
   * \brief Get the clip holding the MVC dependent view for the current play item.
   * \param clip filled with the dependent view clip number
   * \param codec filled with the clip codec id, which gives the file extension
   * \param inTime filled with where in the clip the play item starts
   * \return true if a dependent view clip was found
   */
  /*
   * Hades: of the sub play items of the extension data only those of the sub-path of the
   * stereoscopic video count, and of a sub play item with a clip for each angle, the clip of the
   * angle that plays. Asked by the thread that demuxes for every picture, while the events of
   * the disc may be processed by another: what is known of the playlist is read under a lock.
   * \param playItem filled with the play item that plays, also where it has no second view
   * \param baseViewIsRightEye filled with the eye of the base view, by the same playlist
   * \param why where there is none: the reason, for the log
   */
  bool GetStereoscopicClip(unsigned int& clip,
                           std::string& codec,
                           std::chrono::milliseconds& inTime,
                           unsigned int& playItem,
                           bool& baseViewIsRightEye,
                           const char*& why) const;

  /*!
   * \brief Whether the base view is the right eye rather than the left.
   * \return true if the base view is the right eye
   */
  bool IsBaseViewRightEye() const;

  /*!
   * \brief The plane offsets read out of the dependent view of this title.
   *
   * Filled in by the demuxer as the dependent view is read and asked for by the render
   * thread a moment later, so it is shared rather than owned by either.
   */
  const std::shared_ptr<KODI::VIDEO::BLURAY::COffsetMetadataStore>& GetOffsetMetadata() const
  {
    return m_offsetMetadata;
  }

  /*!
   * \brief The offset sequence a subtitle stream follows, which places it in depth.
   * \param pid the packet identifier of the subtitle stream
   * \param why (Hades) set to where the answer comes from, for the log; nullptr where the
   *        playlist is not read for 3D (a 2D title, or one whose second view is not read)
   * \return the sequence, or -1 when the playlist gives the stream none
   */
  int GetSubtitleOffsetSequence(unsigned int pid, const char*& why) const;

  //! Hades: the play item that is read (its stereoscopic table names the offset sequence of each
  //! subtitle stream: GetSubtitleOffsetSequence())
  uint32_t GetPlayItem() const { return m_playItem; }

  /*!
   * \brief Open a clip that libbluray is not itself playing.
   *
   * Goes through bd_open_file_dec() so AACS and BD+ are handled, and works for a disc
   * image, a BDMV folder and a physical disc alike.
   *
   * \param clip clip number
   * \param codec clip codec id, which gives the file extension
   * \return the opened stream, or nullptr on failure
   */
  std::shared_ptr<CDVDInputStreamBlurayFile> OpenClipStream(unsigned int clip,
                                                            const std::string& codec);

  void OverlayCallback(const BD_OVERLAY * const);
#ifdef HAVE_LIBBLURAY_BDJ
  void OverlayCallbackARGB(const struct bd_argb_overlay_s * const);
#endif

  BLURAY_TITLE_INFO* GetTitleFromState(const std::string& xmlstate);
  BLURAY_TITLE_INFO* GetTitleLongest();
  BLURAY_TITLE_INFO* GetTitleFile(const std::string& name);

  void ProcessEvent();

  /*!
   * \brief Hades: whether a BD-J title waits for playback (libbluray's
   *        bd_bdj_waiting_for_playback(), from SamuriHL's libbluray patch 07).
   *
   * Read() has nothing to give then: it only idles inside its loop. The player keeps its own
   * loop running instead (keys reach the disc, its graphics are shown) and opens the demuxer
   * once a playlist starts. The HAVi background plane is shown only while no playlist is open.
   * \param drain consume the queued disc events first (not before the first demuxer probe: that
   *        would move the hold state that Open() set)
   * \return 0 not waiting, 1 a screen with no playlist open, 2 a playlist selected (prefetched)
   *         but not started; 0 with a libbluray without the query. Player thread only.
   */
  int GetBdjWaitState(bool drain);
  //! Hades (point 32): a BD-J title held at a still (BlurayStillWait.h)
  bool IsBdjStill();

  //! Hades: the playlist being played (above MAX_PLAYLIST_ID while there is none). Read on the
  //! thread of the player, which handles the events of the disc.
  uint32_t GetPlaylist() const { return m_playlist; }
  //! Hades: PG or IG menu graphics are up (the background plane alone does not count)
  bool HasOverlayGraphics() const { return m_hasOverlay; }
  /*!
   * \brief Hades: show or hide the HAVi background plane (plane 2). It lies behind the video,
   *        and the overlays of this stream are drawn over it, so it is shown only while no
   *        playlist is open; the video covers it otherwise.
   */
  void SetBackgroundVisible(bool visible);

  /*!
   * \brief Hades: BD-J presentation timing (SamuriHL's libbluray patch 13).
   *
   * For a BD-J title libbluray holds the notifications its reader produces for the application
   * (play marks, playitem and chapter changes, end of playlist, the presentation time and the
   * read position) until the player says the picture got there. After each read the newest
   * held sequence number goes to the player (BD_EVENT_BDJ_PRESENTATION_STAMP), which stamps it
   * with the read position and releases it when its clock reaches the stamp. HDMV titles, file
   * playback and a libbluray without it never hold anything.
   */
  void ReleaseBdjEvents(uint32_t seq);
  void ReleaseAllBdjEvents();

  void SaveCurrentState(const CStreamDetails& details) override;
  UpdateState UpdateItemFromSavedStates(CFileItem& item, double time, bool& closed) override;
  void UpdateStack(CFileItem& item) override;

protected:
  struct SPlane;

  void OverlayFlush(int64_t pts);
  void OverlayClose();
  static void OverlayClear(SPlane& plane, int x, int y, int w, int h);
  static void OverlayInit (SPlane& plane, int w, int h);
  //! Hades: whether a plane shows anything: an image with a palette (HDMV) always, an ARGB one
  //! (BD-J) only with a pixel that is not fully transparent
  static bool PlaneShows(const SPlane& plane);
  //! Hades: whether an image draws anything (PlaneShows(), for one image)
  static bool ImageShows(const CDVDOverlayImage& image);
  //! Hades: (player thread) the range and the matrix of the disc's graphics
  //! (BlurayGraphicsRange.h) from the video of the play item being played, else of the
  //! playlist's first one; kept as they were without either
  void UpdateGraphicsRange();
  //! Hades: (player thread) the range of the disc's graphics is range, as from says; each change is
  //! told in the log
  void SetGraphicsRange(KODI::BLURAYGRAPHICS::Range range, const char* from);
  //! Hades: (player thread) the matrix of the palettes of the disc's graphics in SDR is matrix,
  //! as from says; each change is told in the log
  void SetGraphicsMatrix(KODI::BLURAYGRAPHICS::Matrix matrix, const char* from);
  //! Hades: (player thread) what the planes hold already, drawn before the range or the matrix
  //! changed, is made again as they are now (KODI::BLURAYGRAPHICS::Remade()), and given to the
  //! player again once where it shows anything; told in the log
  void RemakeShownGraphics();

  IVideoPlayer* m_player = nullptr;
  BLURAY* m_bd = nullptr;
  const BLURAY_TITLE* m_title = nullptr;
  BLURAY_TITLE_INFO* m_titleInfo = nullptr;
  uint32_t m_playlist = MAX_PLAYLIST_ID + 1;
  BLURAY_CLIP_INFO* m_clip = nullptr;
  //! Hades: the audio and subtitle stream numbers that libbluray last told (its registers PSR1 and
  //! PSR2), and whether they could not be given a stream yet because the play item they are of was
  //! not known (a menu or a disc that chooses before it starts a playlist). They are given again as
  //! soon as the play item is known (ProcessEvent(), BD_EVENT_PLAYITEM).
  uint32_t m_audioStreamNumber = 0;
  uint32_t m_pgStreamNumber = 0;
  bool m_audioStreamPending = false;
  bool m_pgStreamPending = false;
  //! Hades: the stream of the clip that has this number, as the player is told it (-1: none)
  int AudioPidOf(uint32_t number) const;
  int PgPidOf(uint32_t number) const;
  //! Hades: the streams that the player chose (SelectAudioStream(), SelectSubtitleStream()) and that
  //! the disc has not been told yet, by PID (-1: none), and whether the subtitles show
  int m_userAudioPid = -1;
  int m_userPgPid = -1;
  bool m_userPgVisible = false;
  //! Hades: the number of the stream with this PID in a stream number table (0: not listed)
  static int StreamNumberOf(int pid, const BLURAY_STREAM_INFO* streams, int count);
  //! Hades: tell the disc the streams the player chose, by their numbers in the stream number table
  //! of the play item being played (m_eventLock held; m_clip is that play item)
  void TellUserChoice();
  //! Hades: with the subtitles set to "None", the subtitle language given to the disc is the
  //! language of the audio it will play (BlurayPgLanguage.h); before the title starts
  void SubtitleLanguageForNone();

  //! The clip information of the play item being played, ie. every stream its m2ts carries (see
  //! GetStreamInfo). Owned, and only valid while m_clip refers to the same play item.
  struct clpi_cl* m_clipInfo = nullptr;
  uint32_t m_angle = 0;
  bool m_menu = false;
  bool m_isInMainMenu = false;

  //! Hades: the sound that the disc has for a button of its menus (BD_EVENT_SOUND_EFFECT), or
  //! nullptr; read from the disc once
  IAESound* GetMenuSound(unsigned int id);
  //! ... and those already asked for, by their number; empty for one that the disc does not have
  std::map<unsigned int, IAE::SoundPtr> m_menuSounds;
  //! The loaded menu is a pop-up menu. libbluray reports this only when it changes, also across
  //! playlists.
  bool m_popupMenu = false;
  //! The playlist counts as a menu in any title: it has shown an HDMV menu other than its pop-up,
  //! and the disc hadn't so far played a possible main title without any menu
  bool m_menuPlaylist = false;
  // Hades: written by the overlay callbacks (BD-J's on the JVM's graphics thread), read by the
  // player and the GUI
  std::atomic<bool> m_hasOverlay{false};
  //! Hades: the IG plane shows something (PlaneShows()): what IsInMenu() goes by
  std::atomic<bool> m_menuShows{false};
  //! Hades: the HAVi background plane is shown (no playlist open); read by OverlayFlush()
  std::atomic<bool> m_bgVisible{true};
  //! Hades: the range the graphics of the disc are made in (BlurayGraphicsRange.h): set on the
  //! player thread, read by the overlay callbacks (BD-J's on the JVM's graphics thread)
  std::atomic<KODI::BLURAYGRAPHICS::Range> m_graphicsRange{KODI::BLURAYGRAPHICS::Range::SDR};
  //! Hades: (player thread) the range was set once since the disc was opened
  bool m_graphicsRangeSet = false;
  //! Hades: the matrix of the palettes of the disc's graphics in SDR (BlurayGraphicsRange.h,
  //! the one of the video they go over): set on the player thread, read by the overlay callbacks
  std::atomic<KODI::BLURAYGRAPHICS::Matrix> m_graphicsMatrix{KODI::BLURAYGRAPHICS::Matrix::BT601};
  //! Hades: (player thread) the matrix was set once since the disc was opened
  bool m_graphicsMatrixSet = false;
  //! Hades: BD-J presentation timing is on for this disc (navigation mode)
  bool m_bdjTiming = false;
  //! Hades: the last held sequence number handed to the player
  uint32_t m_bdjStampedSeq = 0;
  //! Hades: since when Read() waits for the picture to reach what the application waits for
  std::chrono::steady_clock::time_point m_bdjWaitSince{};
  //! Hades: what was found for the BD-J titles of the disc when it was opened (none without)
  std::optional<KODI::BLURAYJAVA::BdjReport> m_bdjReport;
  //! Hades: a BD-J error of this disc was told to the user
  bool m_bdjErrorTold = false;
  bool m_navmode = false;
  int m_dispTimeBeforeRead = 0;

  typedef std::shared_ptr<CDVDOverlayImage> SOverlay;
  typedef std::list<SOverlay> SOverlays;

  struct SPlane
  {
    SOverlays o;
    int w = 0;
    int h = 0;
  };

  // PG (0), IG (1, also BD-J's graphics) and, Hades, the HAVi background (2, BD_OVERLAY_BG)
  SPlane m_planes[3];
  // Hades: an image of HDMV refused for having no palette, and one cut to its plane (each said once)
  std::atomic<bool> m_hdmvImageRefused{false};
  std::atomic<bool> m_hdmvImageCut{false};
  // Hades: the planes are changed by the HDMV overlay callback (player thread), the BD-J one
  // (JVM graphics thread) and SetBackgroundVisible() (player thread)
  CCriticalSection m_overlayLock;
  enum EHoldState
  {
    HOLD_NONE = 0,
    HOLD_HELD,
    HOLD_DATA,
    HOLD_STILL,
    HOLD_ERROR,
  } m_hold = HOLD_NONE;
  //! Units libbluray has failed to read since it last returned data
  unsigned int m_readErrors = 0;
  BD_EVENT m_event;
#ifdef HAVE_LIBBLURAY_BDJ
  struct bd_argb_buffer_s m_argb;
#endif

  private:
    bool OpenStream(CFileItem &item);
    void SetupPlayerSettings();
    //! Hades: a BD-J title is playing (presentation timing applies to those alone)
    bool IsBdjTitle() const { return m_title && m_title->bdj; }
    //! Hades: hand the newest held sequence number to the player after a read
    void StampBdjPending();
    //! Hades: Read() waits for the BD-J application: let the player release what was shown
    void WaitForBdjPresentation();
    void FreeTitleInfo();
    void FreeClipInfo();

    /*!
     * \brief Whether so many reads in a row have failed that the disc is taken to have gone.
     * Only a successful read clears it, so no read is attempted once it is true.
     */
    bool HasGivenUpReading() const;

    /*!
     * \brief Hades: the bytes Read() returns from now on are of the play item being played (m_clip):
     *        a playlist played directly. \p restart after a seek, which leaves nothing read before.
     */
    void BeginClipSpan(bool restart);

    /*!
     * \brief Hades: navigation mode, libbluray tells the play item in m_event with the read that
     *        returned \p readBytes (\p fromRead; otherwise with the events of a key press).
     *        Whether it is the next play item of the playlist joined seamlessly with the same
     *        streams, which goes on without the player opening its streams again (BlurayJoin.h);
     *        said for each join with the play item before.
     */
    bool KeepStreamsAtJoin(int readBytes, bool fromRead);

    /*!
     * \brief Hades: navigation mode, the play item \p item is the one being read: kept on the
     *        timeline by KeepStreamsAtJoin(), or else its packets keep the clock of its clip and the
     *        timeline of later joins is on it.
     */
    void NavPlayItem(uint32_t item);

    /*!
     * \brief Hades: navigation mode, a demuxer opens or a seek was made: nothing read before is
     *        asked for again, and the play item being played is the one the timeline is on.
     */
    void NavRestart();

    //! Hades: navigation mode, the connection conditions of the play items of the playlist
    void ReadConnections();

    /*!
     * \brief Hades: the thread of the application takes the events that a key queued
     *        (UserInput()), unless the thread that plays is reading or a held event waits for
     *        NextStream(): then they are left to it. One it holds on is left for it in m_event.
     */
    void TakeUserInputEvents();
    //! Hades: an event that the thread that reads holds on or waits on (Read())
    static bool IsReaderEvent(uint32_t event);
    //! Hades: m_event, if any, then the queue, in order (m_eventLock held)
    void ProcessQueuedEvents();

    /*!
     * \brief Read the clip information of a play item of the playlist being played.
     * \param playItem The index of the play item, as BD_EVENT_PLAYITEM reports it
     */
    void UpdateClipInfo(unsigned int playItem);

    /*!
     * \brief Find the language of a stream in the stream number table of the current play item.
     * \param pid The packet identifier of the stream
     * \param language Filled in with the language of the stream, if it is found
     * \return True if the playlist presents the stream, false otherwise
     */
    bool GetPlaylistStreamLanguage(int pid, std::string& language) const;

    /*!
     * \brief Find the language of a stream in the clip information of the current play item.
     * \param pid The packet identifier of the stream
     * \param language Filled in with the language of the stream, if it is found
     * \return True if the clip carries the stream, false otherwise
     */
    bool GetClipStreamLanguage(int pid, std::string& language) const;

    //! \brief Re-read the playlist with Kodi's MPLS parser to pick up the 3D extension data.
    void UpdatePlaylistInformation();

    std::unique_ptr<CDVDInputStreamFile> m_pstream;
    std::string m_rootPath;

#if defined(HAS_UDFREAD)
    // Keeps a disc image's UDF volume mounted for as long as the disc is open
    std::optional<XFILE::CUDFMount> m_udfMount;
#endif

    /*! Disc root as a VFS path, e.g. udf://<image>/ for a disc image. Used to read the
        playlist directly, since libbluray does not expose the 3D extension data. */
    std::string m_vfsRoot;

    /*! Playlist as parsed by Kodi, which unlike BLURAY_TITLE_INFO includes the
        stereoscopic extension sub-paths. Only valid when m_playlistInfoValid. */
    XFILE::BlurayPlaylistInformation m_playlistInfo;
    std::map<unsigned int, XFILE::ClipInformation> m_clipCache;
    bool m_playlistInfoValid{false};

    /*! Whether the disc declares 3D content, from its application info. Known as soon as
        the disc is opened, unlike the playlist. */
    bool m_stereoscopicDisc{false};

    /*! Hades: whether the second view of a 3D disc is wanted (see IsSecondViewWanted()). */
    bool m_secondViewWanted{false};

    /*! Hades: the picture-in-picture commentary (disc.secondaryvideo, read once in Open()): what
        the playlist says of it and what the disc chose. Off, nothing is read and nothing is told. */
    bool m_pipWanted{false};
    std::shared_ptr<KODI::BLURAYPIP::CTail> m_pipTail;
    uint32_t m_pipClipPosition{0};
    float m_pipOverallGain{1.0f};
    float m_pipFilmGain{1.0f};
    float m_pipCommentaryGain{1.0f};
    KODI::BLURAYPIP::State m_pip;
    int ReadDisc(uint8_t* buf, int buf_size);
    //! Hades: ... of the playlist m_playlist, read from the disc
    void ReadPip();
    void TellPip();
    //! Hades: ... the subtitles of the commentary, as a number of PSR 2; 0: none
    void TellPipText(unsigned int text);
    //! Hades: ... as libbluray tells it: the BD_EVENT_SECONDARY_* (PSR 14) and those of BD-J
    void UpdatePip(const BD_EVENT& event);

    /*! Hades: whether a 3D disc is left to find the player and display of 3D
        (KODI::MULTIVIEW::Persona3D(): the second view is wanted, or "Simulate a 3D display"). */
    bool m_persona3D{false};

    /*! Index of the current play item, tracked so the matching stereoscopic sub-play item
        can be found. */
    std::atomic<uint32_t> m_playItem{0};

    /*! Plane offsets of the GOPs around the current position, as the dependent view gives
        them. Shared with the player, which reads it as each frame is presented. */
    std::shared_ptr<KODI::VIDEO::BLURAY::COffsetMetadataStore> m_offsetMetadata{
        std::make_shared<KODI::VIDEO::BLURAY::COffsetMetadataStore>()};

    /*! Hades: the angle that plays, counted from 0, for a disc whose second view is read. */
    std::atomic<uint32_t> m_playingAngle{0};

    /*! Hades: guards m_playlistInfo and m_playlistInfoValid. The events of the disc are
        processed by the thread that demuxes and, for what the user does in a menu, by the one
        of the application; GetStereoscopicClip() is asked by the one that demuxes. */
    mutable CCriticalSection m_playlistInfoLock;

    /*! Bluray state serializer handler */
    CBlurayStateSerializer m_blurayStateSerializer;

    /* used during bd_open_stream read block*/
    CCriticalSection m_readBlocksLock;

    std::chrono::steady_clock::time_point m_startWatchTime{};
    std::vector<PlaylistInformation> m_playedPlaylists;
    CCriticalSection m_statesLock;

    //! Count the playlist as a menu, as it shows a menu other than its pop-up, unless the disc has
    //! so far played a possible main title and no menu
    void MarkMenuPlaylist();

    //! Hades: what Read() has returned since the disc was opened, in bytes
    uint64_t m_readPos{0};
    //! Hades: where the bytes of each play item begin in that (a playlist played directly; in
    //! navigation mode, the play items kept on the timeline at a seamless join and those after them)
    KODI::BLURAYTIMELINE::CClipSpans m_clipSpans;
    //! Hades: navigation mode, the play item whose clock the timeline is on (the one the demuxer
    //! opened with, or the one a seek or a still went on into): its IN time and start in the title
    std::optional<KODI::BLURAYTIMELINE::ClipTime> m_navAnchor;
    //! Hades: navigation mode, the time of the play item that KeepStreamsAtJoin() kept, for
    //! NavPlayItem()
    std::optional<KODI::BLURAYTIMELINE::ClipTime> m_navKept;
    //! Hades: the IN time of the play item of each byte that Read() returned (GetPresentationStart())
    KODI::BLURAYPREROLL::CPresentationStarts m_presentationStarts;
    //! Hades: the times of the play item of each byte that Read() returned (GetPlayItemTime())
    KODI::BLURAYTIMELINE::CClipSpans m_playItemTimes;
    //! Hades: libbluray took BLURAY_PLAYER_SETTING_VIDEO_PREROLL (BlurayPreroll.h)
    bool m_videoPreroll{false};
    //! Hades: a playlist played directly, a play item that does not join the one before seamlessly:
    //! the read told it (BD_EVENT_DISCONTINUITY), with its parameter
    bool m_directJoin{false};
    uint32_t m_directJoinParam{0};
    //! Hades: ... and the first bytes of the play item, held for the demuxer opened for it (Read())
    std::vector<uint8_t> m_heldBytes;
    //! Hades: navigation mode, guards m_clipSpans, m_navAnchor, m_navKept, m_connections and
    //! m_connectionsPlaylist: the events of the disc are also processed by the thread of the
    //! application (UserInput()). Also m_presentationStarts and m_playItemTimes, in both modes.
    mutable CCriticalSection m_navTimelineLock;
    //! Hades: whether the demuxer reading puts its packets on the timeline (SetTimelineReader())
    std::atomic<bool> m_timelineReader{false};
    /*!
     * Hades: the events of the disc are taken by one thread at a time. The thread that plays
     * reads and takes them (Read(), NextStream(), PosTime(), SeekChapter(), SkipStill(),
     * GetBdjWaitState()); the thread of the application takes those of a key (UserInput()). It
     * guards m_event, m_readInFlight, and what ProcessEvent() changes (m_hold, m_playItem, m_clip,
     * m_titleInfo as the events change them, m_readPos, the timeline of the joins).
     * Lock order: m_eventLock first, then libbluray's own locks (bd_* calls made under it), then
     * m_overlayLock, m_navTimelineLock and m_playlistInfoLock. It is never taken from a callback of
     * libbluray (overlays, files: they run under libbluray's lock), and the disc is not read under it
     * (bd_read_ext() runs with m_readInFlight set and the lock released), so the thread of the
     * application never waits on it for a read of the disc.
     */
    mutable CCriticalSection m_eventLock;
    //! Hades: the thread that plays is inside bd_read_ext() (m_eventLock)
    bool m_readInFlight{false};
    //! Hades: navigation mode, the connection condition of each play item of m_connectionsPlaylist
    //! (-1 where not known)
    std::vector<int> m_connections;
    uint32_t m_connectionsPlaylist{UINT32_MAX};
};
