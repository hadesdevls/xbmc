/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "LangInfo.h"
#include "pictures/PictureScalingAlgorithm.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/ISettingsHandler.h"
#include "threads/CriticalSection.h"
#include "utils/RegExp.h"
#include "utils/SortUtils.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

class CProfileManager;
class CSettingsManager;
class CVariant;
struct IntegerSettingOption;

class TiXmlElement;
namespace ADDON
{
  class IAddon;
}

class DatabaseSettings
{
public:
  static constexpr unsigned int DEFAULT_CONNECT_TIMEOUT = 5; // secs

  DatabaseSettings() { Reset(); }
  void Reset()
  {
    type.clear();
    host.clear();
    port.clear();
    user.clear();
    pass.clear();
    name.clear();
    key.clear();
    cert.clear();
    ca.clear();
    capath.clear();
    ciphers.clear();
    connecttimeout = DEFAULT_CONNECT_TIMEOUT;
    compression = false;
  };
  std::string type;
  std::string host;
  std::string port;
  std::string user;
  std::string pass;
  std::string name;
  std::string key;
  std::string cert;
  std::string ca;
  std::string capath;
  std::string ciphers;
  unsigned int connecttimeout{DEFAULT_CONNECT_TIMEOUT};
  bool compression;
};

struct TVShowRegexp
{
  bool byDate;
  bool byTitle;
  std::string regexp;
  int defaultSeason;

  TVShowRegexp(bool d, const std::string& r, int s = 1, bool t = false)
    : byDate(d), byTitle(t), regexp(r), defaultSeason(s)
  {
  }
};

struct RefreshOverride
{
  float fpsmin;
  float fpsmax;

  float refreshmin;
  float refreshmax;

  bool  fallback;
};


struct RefreshVideoLatency
{
  float refreshmin;
  float refreshmax;

  float delay;
  float hdrextradelay;
};

using SETTINGS_TVSHOWLIST = std::vector<TVShowRegexp>;

using AdvancedSettingsCallback = std::function<void()>;

class CAdvancedSettings : public ISettingCallback, public ISettingsHandler
{
  public:
    CAdvancedSettings() = default;

    void OnSettingsLoaded() override;
    void OnSettingsUnloaded() override;

    void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

    void Initialize(CSettingsManager& settingsMgr);
    void Uninitialize(CSettingsManager& settingsMgr);
    bool Initialized() const { return m_initialized; }
    void AddSettingsFile(const std::string &filename);
    bool Load(const CProfileManager &profileManager);

    /*!
     * \brief Register a callback to receive notifications when the advanced settings are loaded.
     * 
     * \param[in] callback
     * \return opaque callback handle
     * 
     * \note The callback functions are invoked on the thread that loads the settings.
     *       Callbacks should perform only fast non-blocking work to avoid holding up the execution
     *       of other callbacks.
     *       A callback must not acquire locks that may be held while registering or unregistering.
     */
    int RegisterSettingsLoadedCallback(AdvancedSettingsCallback callback);

    /*!
     * \brief Unregister a callback for notifications of advanced settings load.
     *        Note: unregistering a callback from callback context is not allowed and will cause
     *              problems.
     * \param[in] handle callback handle
     */
    void UnregisterSettingsLoadedCallback(int handle);

    static void GetCustomTVRegexps(const TiXmlElement* pRootElement, SETTINGS_TVSHOWLIST& settings);
    static void GetCustomRegexps(const TiXmlElement* pRootElement,
                                 std::vector<std::string>& settings);
    static void GetCustomExtensions(const TiXmlElement* pRootElement, std::string& extensions);

    std::string m_audioDefaultPlayer;
    float m_audioPlayCountMinimumPercent;
    float m_limiterHold;
    float m_limiterRelease;

    bool  m_omlSync = true;

    float m_videoSubsDelayRange;
    float m_videoSubsDelayStep;
    float m_videoAudioDelayRange;
    float m_videoAudioDelayStep;
    bool m_videoUseTimeSeeking;
    //! Hades: the Dolby Vision renderer writes the bars of a letterboxed picture before it
    //! reconstructs the picture (video/dvearlymask). Off for a measurement of what that saves
    bool m_videoDVEarlyMask;
    //! Hades: the Dolby Vision renderer makes the picture that the GUI is drawn over only where the
    //! GUI reaches (video/dvdrawntiles; the same bytes). Off for a measurement of what that saves
    bool m_videoDVDrawnTiles;
    //! Hades: the Dolby Vision renderer copies the packed bytes of the GUI where it is opaque and
    //! did not change, instead of converting it again (video/dvguicache; the same bytes). Off for a
    //! measurement of what that saves; video/dvguicachecheck packs those again and compares them
    bool m_videoDVGuiCache;
    //! Hades: a frame with something drawn over it that draws the picture of the frame before it
    //! again takes what that frame made of it, instead of composing and converting it again
    //! (video/dvreuse; the same bytes). Off for a measurement of what that saves
    bool m_videoDVReuse;
    //! Hades: amdgpu's COMPUTE power profile while the Dolby Vision bridge draws, where the driver
    //! has power profiles (video/dvgpuprofile; the same bytes, at a higher clock). Off for a
    //! measurement of what it gives
    bool m_videoDVGpuProfile;
    //! Hades: amdgpu's performance level "high" while the bridge draws, where the driver has no
    //! power profiles (video/dvgpuforcehigh; more power used). Off by default
    bool m_videoDVGpuForceHigh;
    bool m_videoGpuClockFloor; //!< Hades: of an NVIDIA card, while a video plays (GpuClockHold.h)
    bool m_videoDVGuiCacheCheck;
    //! Hades: the GUI over a picture of native Dolby Vision in YCbCr, in a frame presented a frame
    //! ahead, composited by the packer of the transport from the GUI texture, without the 3840x2160
    //! picture in 32-bit floats that it was composited into (video/dvguiinplace; the same bytes
    //! wherever the GUI covers nothing). Hades: and in every frame of Low-Latency, by the packer of
    //! the converted transport as it packs. Off for a measurement of what that saves
    bool m_videoDVGuiInPlace;
    //! Hades: native Dolby Vision output leaves the GUI pass out of the frames where no control is
    //! dirty and puts the GUI of the frame before over the picture (video/dvguireuse; the same
    //! bytes). Off for a measurement of what that saves
    bool m_videoDVGuiReuse;
    //! Hades: with the GUI pass left out (video/dvguireuse), the composite of the GUI over the
    //! picture draws its quad under glScissor rectangles of the tile mask of what the GUI can
    //! reach, instead of over the whole raster (video/dvguiscissor; the same bytes:
    //! dvbridge_tiles.h). Off for a measurement of what that saves
    bool m_videoDVGuiScissor;
    //! Hades: an SDR video of BT.2020 primaries goes out in BT.2020 (videoscreen.hadessdrbt2020)
    //! without asking the display and the driver whether they take it (video/sdrbt2020test): for a
    //! test on a virtual GPU, whose display declares no colorimetry. Off, the default
    bool m_videoSdrBt2020Test;
    //! Hades: native Dolby Vision Low-Latency shows a test pattern in place of the picture
    //! (video/dvllpattern), for a first look at a display (dvbridge_render_set_ll_pattern())
    bool m_videoDVLLPattern;
    //! Hades: the Dolby Vision renderer composes the picture as ETSI GS CCM 001 does
    //! (video/dvccmcomposer). Off: libplacebo's own reshaping, to compare on hardware
    bool m_videoDVCCMComposer;
    //! Hades: native Dolby Vision frames are presented a frame ahead wherever that can be done,
    //! not only where the GPU needs it (video/dvaheadalways). To try it on a fast GPU
    bool m_videoDVAheadAlways;
    //! Hades: HDR of more than 8 bits goes out through buffers that Kodi allocates itself where the
    //! planes take such buffers and the EGL of the driver offers no window of them (nvidia-drm with
    //! the 580 driver; COwnScanout, video/hdrownbuffers). Off: such video goes out at 8 bits there
    bool m_videoHdrOwnBuffers;
    //! Hades: ... also where EGL offers such a window, and with any driver
    //! (video/hdrownbuffersalways). To try that way on a GPU whose EGL has a deeper window
    bool m_videoHdrOwnBuffersAlways;
    //! Hades: the fidelity step-down level of native Dolby Vision frames, 0 to 3, forced for every
    //! frame (video/dvstepdown; dvbridge_render_set_step()). To measure on a GPU what each level
    //! saves. -1, when it is not there: Kodi chooses, only where the GPU cannot keep up
    //! (CDVStepDown, videoscreen.hadesdvstepdown)
    int m_videoDVStepDown;
    //! Hades: the texts of the <cache> of advancedsettings.xml (memorysize, buffermode, readfactor, chunksize), which
    //! Kodi no longer reads since the cache is in the settings: taken as the defaults of those settings
    //! (ApplyFileCacheDefaults(), FileCacheDefaults.h)
    std::optional<std::string> m_cacheMemorySize;
    std::optional<std::string> m_cacheBufferMode;
    std::optional<std::string> m_cacheReadFactor;
    std::optional<std::string> m_cacheChunkSize;
    //! Hades: the chroma filter of the 4:2:0 pictures that Kodi's GLES renderer draws itself, 0 to
    //! 3, forced for every video (video/chromastep; KODI::CHROMA::Filter: 0 Lanczos 3, 1 Spline16,
    //! 2 bilinear where the video places the samples, 3 Kodi's own, taken as centred). To compare
    //! them, or to measure on a GPU what each costs. -1, when it is not there: Lanczos 3, a level
    //! down only where the GPU cannot keep up (KODI::CHROMA::CStepDown)
    int m_videoChromaStep;
    //! Hades: a native Dolby Vision picture that is on the screen and would be drawn again the
    //! same way (paused, or a film at a higher refresh rate) is kept there instead
    //! (video/dvkeeprepeats). Off to have every refresh drawn, as before
    bool m_videoDVKeepRepeats;
    //! Hades: ... and such a picture is committed again, its commit waiting for its flip, instead
    //! of the vblanks pacing it (video/dvkeepbycommit; CDVRepeatKeep): a picture can be kept where
    //! the driver has no vblank (nvidia-drm). Off, the default, until it is measured on a GPU
    bool m_videoDVKeepByCommit;
    //! Hades: native Dolby Vision frames checked against the same picture drawn once more with
    //! every optimisation that must not change bytes turned off (video/dvverify; CDVVerify), for
    //! a test on a GPU: at most this many frames in each native output. 0, the default: none, and
    //! nothing of the check is made
    int m_videoDVVerify;
    //! Hades: the GPU time of each pass of the frames that the bridge draws (in the 10-s lines of the
    //! log and on the System page of the player information) taken in every frame (video/dvpasstimes;
    //! dvbridge_render_time_passes()), for a measure of each frame. Off, the default: one frame in
    //! CDVBridgeGLES::PASS_SAMPLE_EVERY is timed, and the others begin no timer query
    bool m_videoDVPassTimes;
    //! Hades: native Dolby Vision is left with one more transport frame, black, whose metadata
    //! packets mark the end of the signal (EOS, ETSI GS CCM 001 table 9), before the output is
    //! restored (video/dveos; DVBRIDGE::EndOfStreamFrame()): a comparison for a display. Off, the
    //! default: the output is restored as before, with no such frame
    bool m_videoDVEndOfStream;
    //! Hades: the change of mode for a video that goes out natively goes out with the Dolby Vision
    //! signal set up for it, a transport frame of black, before its first picture and before the
    //! player's clock starts (video/dvstartsignal; CDVStartSignal). On, the default; off to have
    //! the change wait for the first frame of the video, as before (a comparison)
    bool m_videoDVStartSignal;
    //! Hades: the composer of ETSI GS CCM 001 maps the chroma by MMR with a table for each of its three
    //! samples (video/dvmmrtable; dvbridge_render_use_mmr_table()): the same pictures, bit for bit.
    //! Where advancedsettings.xml does not say (m_videoDVMmrTableAsked false), the GPU decides
    //! (DVMmrTableChoice.h: on where its compiler makes the table's program the lighter one)
    bool m_videoDVMmrTable;
    bool m_videoDVMmrTableAsked;
    //! Hades: the rows of 4:2:2 chroma of the source transport made by a compute shader that reads each
    //! row of 4:2:0 once for a tile of 8 of them (video/dvcomputerows; dvbridge_render_use_compute_rows():
    //! the same bytes, fewer texture fetches; OpenGL ES 3.1). Off to measure what it saves. Where
    //! advancedsettings.xml does not say (m_videoDVComputeRowsAsked false), the fragment pass makes them
    //! on the GPUs where it is the lighter one (DVMmrTableChoice.h). It also takes the conversion of the
    //! IPT tunnel to its compute pass (dvbridge_render_compute_ipt_usable())
    bool m_videoDVComputeRows;
    bool m_videoDVComputeRowsAsked;
    //! Hades: a frame whose RPU has no content mapping v4.0 part is sent to the display with the one that
    //! dovi_tool adds as its "safe" default (levels 3, 9, 11 and 254, no level 8 trims;
    //! video/dvcm40default; dvbridge_render_add_cm40_default()): a test of what a display of display
    //! management 4 does with it. Off, the default
    bool m_videoDVCm40Default;
    //! Hades: every frame of native Dolby Vision is sent as the first picture of a scene
    //! (scene_refresh_flag 1, whatever the RPU says; video/dvscenerefreshall;
    //! dvbridge_render_refresh_all()): a comparison of what a display does when its mapping follows each
    //! frame on its own, without its filtering between the frames of a scene. Off, the default: the flag
    //! of the RPU, as a licensed player sends it
    bool m_videoDVSceneRefreshAll;
    //! Hades: an HDR10 video goes out as Dolby Vision measured from its picture where the output
    //! cannot send HDR10 and the display takes Dolby Vision (video/dvfromhdr10whenneeded; true:
    //! DVBRIDGE::Hdr10AsDolbyVision()); false for a comparison
    bool m_videoDVFromHdr10WhenNeeded;
    //! Hades: HDR10 sent as Dolby Vision with metadata measured from the picture: the level 1 average is
    //! sent as measured, without dovi_tool's floor of content mapping v2.9 (819 codes;
    //! video/dvmeasurednoavgfloor; dvbridge_measured_params::avg_floor). Off, the default (with the floor)
    bool m_videoDVMeasuredNoAvgFloor;
    //! Hades: the GPU programs of the ways a native Dolby Vision session can draw its frames are
    //! made ready before its first frame (video/dvwarmup; dvbridge_render_warm()). Off to have each
    //! made when a frame first needs it, as before
    bool m_videoDVWarmup;
    //! Hades: the gamut mapping table of a mapping to the display is made ahead, on a thread of its
    //! own, from when the mapping is set, so that the first picture that maps does not wait while
    //! it is made (video/dvgamutahead; dvbridge_render_use_gamut_ahead()). A diagnostic key, not a
    //! choice (the table is the same, byte for byte): off to compare the start of a video with that
    //! picture making it, as before
    bool m_videoDVGamutAhead;
    //! Hades: HDR10+ sent as Dolby Vision: the scenes without HDR10+ statistics of their own get a
    //! level 1 block measured from the picture (video/dvhdr10plusfill; CDVHdr10PlusFill). On, the
    //! default; off to have them go out as before (the last scene's metadata, then HDR10), to
    //! compare
    bool m_videoDVHdr10PlusFill;
    //! Hades: on a dual-mode DisplayPort connector that nvidia-drm drives as HDMI, a change of mode
    //! goes out with the output turned off and on, so that the link starts from scratch in the new
    //! mode (video/dualmoderestart; NVIDIA_DUAL_MODE::ModeChangeRestarts()). On, the default; off to
    //! have the mode change in place on a running output there, as before (a comparison)
    bool m_videoDualModeRestart;
    //! Hades: on nvidia-drm, a display that is there again after a hot-plug event, on an HDMI link
    //! that the driver scrambles (above 340 MHz), has the output turned off and on again once, so
    //! that NVKMS tells it the scrambling again (video/hotplugrelink; HotplugRelink.h). On, the
    //! default; off to leave the output as it is after such an event, as before
    bool m_videoHotplugRelink;
    bool m_videoSmoothPercentToTimeSeeking;
    int m_videoTimeSeekForward;
    int m_videoTimeSeekBackward;
    int m_videoTimeSeekForwardBig;
    int m_videoTimeSeekBackwardBig;
    int m_videoPercentSeekForward;
    int m_videoPercentSeekBackward;
    int m_videoPercentSeekForwardBig;
    int m_videoPercentSeekBackwardBig;
    std::vector<int> m_seekSteps;
    std::string m_videoPPFFmpegPostProc;
    bool m_videoVDPAUtelecine;
    bool m_videoVDPAUdeintSkipChromaHD;
    bool m_musicUseTimeSeeking;
    int m_musicTimeSeekForward;
    int m_musicTimeSeekBackward;
    int m_musicTimeSeekForwardBig;
    int m_musicTimeSeekBackwardBig;
    int m_musicPercentSeekForward;
    int m_musicPercentSeekBackward;
    int m_musicPercentSeekForwardBig;
    int m_musicPercentSeekBackwardBig;
    int m_videoIgnoreSecondsAtStart;
    float m_videoIgnorePercentAtEnd;
    float m_audioApplyDrc;
    unsigned int m_maxPassthroughOffSyncDuration = 50; // when 50 ms off adjust
    bool m_AllowMultiChannelFloat = false; // Android only switch to be removed in v22
    bool m_superviseAudioDelay = false; // Android only to correct broken audio firmwares
    //! Hades: PCM goes out in no more channels than the display of the output takes, as its audio
    //! data (ELD) say (audio/pcmchannelsfromeld; CActiveAE::LimitChannelsToDisplay()). Off for a
    //! display that takes more than it says; the setting audiooutput.hadespcmlimit, off, does the
    //! same
    bool m_audioPcmChannelsFromEld = true;

    int   m_videoVDPAUScaling;
    float m_videoNonLinStretchRatio;
    float m_videoAutoScaleMaxFps;
    std::vector<RefreshOverride> m_videoAdjustRefreshOverrides;
    std::vector<RefreshVideoLatency> m_videoRefreshLatency;
    float m_videoDefaultLatency;
    float m_videoDefaultHdrExtraLatency;
    bool m_DXVACheckCompatibility;
    bool m_DXVACheckCompatibilityPresent;
    int  m_videoFpsDetect;
    float m_gamesPacingMarginMs;
    float m_maxTempo;
    bool m_videoPreferStereoStream = false;

    std::string m_videoDefaultPlayer;
    float m_videoPlayCountMinimumPercent;
    bool m_videoBypassCodecProfile = false; // Android only to bypass reported codec capabilities

    float m_slideshowBlackBarCompensation;
    float m_slideshowZoomAmount;
    float m_slideshowPanAmount;

    int m_songInfoDuration;
    int m_logLevel;
    int m_logLevelHint;
    std::string m_cddbAddress;
    bool m_addSourceOnTop; //!< True to put 'add source' buttons on top

    //airtunes + airplay
    int m_airTunesPort;
    int m_airPlayPort;

    /*! \brief Only used in linux for the udisks and udisks2 providers
    * defines if kodi should automount media drives
    * @note if kodi is running standalone (--standalone option) it will
    * be set to tue
    */
    bool m_handleMounting;
    /*! \brief Only used in linux for the udisks and udisks2 providers
    * defines if kodi should automount optical discs
    */
    bool m_autoMountOpticalMedia{true};

    bool m_fullScreenOnMovieStart;
    std::string m_cachePath;
    std::string m_videoCleanDateTimeRegExp;
    std::string m_videoFilenameAttributePairsRegExp;
    std::vector<std::string> m_videoCleanStringRegExps;
    std::vector<std::string> m_videoExcludeFromListingRegExps;
    std::vector<std::string> m_allExcludeFromScanRegExps;
    std::vector<std::string> m_moviesExcludeFromScanRegExps;
    std::vector<std::string> m_tvshowExcludeFromScanRegExps;
    std::vector<std::string> m_audioExcludeFromListingRegExps;
    std::vector<std::string> m_audioExcludeFromScanRegExps;
    std::vector<std::string> m_pictureExcludeFromListingRegExps;
    std::vector<CRegExp> m_videoStackRegExps;
    std::vector<CRegExp> m_folderStackRegExps;
    std::vector<std::string> m_trailerMatchRegExps;
    std::string m_titleTrailingPartNumberRegExp;
    std::string m_trailingPartNumberRegExp;
    SETTINGS_TVSHOWLIST m_tvshowEnumRegExps;
    std::string m_tvshowMultiPartEnumRegExp;
    using StringMapping = std::vector<std::pair<std::string, std::string>>;
    StringMapping m_pathSubstitutions;
    int m_remoteDelay; ///< \brief number of remote messages to ignore before repeating
    bool m_bScanIRServer;

    bool m_playlistAsFolders;
    bool m_detectAsUdf;

    unsigned int m_fanartRes; ///< \brief the maximal resolution to cache fanart at (assumes 16x9)
    unsigned int m_imageRes;  ///< \brief the maximal resolution to cache images at (assumes 16x9)
    CPictureScalingAlgorithm::Algorithm m_imageScalingAlgorithm;
    unsigned int
        m_imageQualityJpeg; ///< \brief the stored jpeg quality the lower the better (default: 4)

    int m_sambaclienttimeout;
    std::string m_sambadoscodepage;
    bool m_sambastatfiles;

    bool m_bHTTPDirectoryStatFilesize;

    bool m_bFTPThumbs;
    bool m_bShoutcastArt;

    std::string m_musicThumbs;

    int m_iMusicLibraryRecentlyAddedItems;
    int m_iMusicLibraryDateAdded;
    bool m_bMusicLibraryAllItemsOnBottom;
    bool m_bMusicLibraryCleanOnUpdate;
    bool m_bMusicLibraryArtistSortOnUpdate;
    bool m_bMusicLibraryUseISODates;
    bool m_bMusicLibraryArtistNavigatesToSongs;
    std::string m_strMusicLibraryAlbumFormat;
    bool m_prioritiseAPEv2tags;
    std::string m_musicItemSeparator;
    std::vector<std::string> m_musicArtistSeparators;
    std::string m_videoItemSeparator;
    std::vector<std::string> m_musicTagsFromFileFilters;

    bool m_bVideoLibraryAllItemsOnBottom;
    int m_iVideoLibraryRecentlyAddedItems;
    bool m_bVideoLibraryCleanOnUpdate;
    bool m_bVideoLibraryUseFastHash;
    bool m_bVideoLibraryImportWatchedState{true};
    bool m_bVideoLibraryImportResumePoint{true};

    bool m_bVideoScannerIgnoreErrors;
    int m_iVideoLibraryDateAdded;
    std::unordered_set<std::string> m_videoScannerMetadataSources;

    bool m_caseSensitiveLocalArtMatch{true};
    int m_minimumEpisodePlaylistDuration; // seconds
    bool m_disableEpisodeRanges{false};
    bool m_parseBlurayProjectFile{true};
    bool m_bNoRemoteArtWithLocalScraper{false};
    bool m_ignoreFolderNamesInArchives{true};

    CLangInfo::Tokens m_vecTokens;

    int m_iEpgUpdateCheckInterval;  // seconds
    int m_iEpgCleanupInterval;      // seconds
    int m_iEpgActiveTagCheckInterval; // seconds
    int m_iEpgRetryInterruptedUpdateInterval; // seconds
    int m_iEpgUpdateEmptyTagsInterval; // seconds
    bool m_bEpgDisplayUpdatePopup;
    bool m_bEpgDisplayIncrementalUpdatePopup;

    // EDL Commercial Break
    bool m_bEdlMergeShortCommBreaks;
    /*!< @brief If GUI notifications should be shown when reaching the start of commercial breaks */
    bool m_EdlDisplayCommbreakNotifications;
    int m_iEdlMaxCommBreakLength;   // seconds
    int m_iEdlMinCommBreakLength;   // seconds
    int m_iEdlMaxCommBreakGap;      // seconds
    int m_iEdlMaxStartGap;          // seconds
    int m_iEdlCommBreakAutowait;    // seconds
    int m_iEdlCommBreakAutowind;    // seconds

    int m_curlconnecttimeout;
    int m_curllowspeedtime;
    int m_curlretries;
    int m_curlKeepAliveInterval;    // seconds
    bool m_curlDisableIPV6;
    bool m_curlDisableHTTP2;

    std::string m_caTrustFile;

    bool m_minimizeToTray; /* win32 only */
    bool m_fullScreen{false};
    bool m_startFullScreen;
    bool m_showExitButton; /* Ideal for appliances to hide a 'useless' button */
    bool m_canWindowed;
    bool m_splashImage;
    bool m_alwaysOnTop;  /* makes xbmc to run always on top .. osx/win32 only .. */
    int m_playlistRetries;
    int m_playlistTimeout;
    bool m_GLRectangleHack;
    int m_iSkipLoopFilter;

    bool m_bVirtualShares;

    std::string m_cpuTempCmd;
    std::string m_gpuTempCmd;

    /* Power management command overrides */
    std::string m_powerdownCommand;
    std::string m_rebootCommand;
    std::string m_suspendCommand;
    std::string m_hibernateCommand;

    /* PVR/TV related advanced settings */
    int m_iPVRTimeCorrection;     /*!< @brief correct all times (epg tags, timer tags, recording tags) by this amount of minutes. defaults to 0. */
    int m_iPVRInfoToggleInterval; /*!< @brief if there are more than 1 pvr gui info item available (e.g. multiple recordings active at the same time), use this toggle delay in milliseconds. defaults to 3000. */
    bool m_bPVRChannelIconsAutoScan; /*!< @brief automatically scan user defined folder for channel icons when loading internal channel groups */
    bool m_bPVRAutoScanIconsUserSet; /*!< @brief mark channel icons populated by auto scan as "user set" */
    uint32_t
        m_iPVRNumericChannelSwitchTimeout; /*!< @brief time in msecs after that a channel switch occurs after entering a channel number, if confirmchannelswitch is disabled */
    int m_iPVRTimeshiftThreshold; /*!< @brief time diff between current playing time and timeshift buffer end, in seconds, before a playing stream is displayed as timeshifting. */
    bool m_bPVRTimeshiftSimpleOSD; /*!< @brief use simple timeshift OSD (with progress only for the playing event instead of progress for the whole ts buffer). */
    SortDescription m_PVRDefaultSortOrder; /*!< @brief SortDecription used to store default recording sort type and sort order */

    DatabaseSettings m_databaseMusic; // advanced music database setup
    DatabaseSettings m_databaseVideo; // advanced video database setup
    DatabaseSettings m_databaseTV;    // advanced tv database setup
    DatabaseSettings m_databaseEpg;   /*!< advanced EPG database setup */

    bool m_useLocaleCollation;

    bool m_guiVisualizeDirtyRegions;
    int  m_guiAlgorithmDirtyRegions;
    bool m_guiSmartRedraw;
    int32_t m_guiAnisotropicFiltering{0};
    bool m_guiFrontToBackRendering{false};
    bool m_guiGeometryClear{true};
    bool m_guiAsyncTextureUpload{false};
    bool m_guiVideoLayoutTransparent{false};

    unsigned int m_addonPackageFolderSize;

    bool m_jsonOutputCompact;
    unsigned int m_jsonTcpPort;
    std::vector<std::string> m_jsonAllowOrigins; //!< Hades: pages of other sites that may use JSON-RPC (WebOrigin.h)

    bool m_enableMultimediaKeys;
    std::vector<std::string> m_settingsFiles;
    void ParseSettingsFile(const std::string &file);

    float GetLatencyTweak(float refreshrate, bool isHDREnabled) const;
    bool m_initialized{false};

    void SetDebugMode(bool debug);

    //! \brief Toggles dirty-region visualization
    void ToggleDirtyRegionVisualization()
    {
      m_guiVisualizeDirtyRegions = !m_guiVisualizeDirtyRegions;
    }

    // runtime settings which cannot be set from advancedsettings.xml
    std::string m_videoExtensions;
    std::string m_archiveExtensions;
    std::string m_compoundArchiveExtensions;
    std::string m_discStubExtensions;
    std::string m_subtitlesExtensions;
    std::string m_musicExtensions;
    std::string m_pictureExtensions;

    std::string m_stereoscopicregex_3d;
    std::string m_stereoscopicregex_sbs;
    std::string m_stereoscopicregex_tab;

    bool m_openGlDebugging;

    std::string m_userAgent;
    uint32_t m_nfsTimeout;
    int m_nfsRetries;
    uint32_t m_nfsMaxConnections; // per export
    uint32_t m_smbMaxConnections; // per server, where libsmbclient takes calls on several threads

  private:
    void Initialize();
    void Clear();
    //! Hades: the <cache> of advancedsettings.xml as the defaults of Settings > Services > Caching
    void ApplyFileCacheDefaults() const;
    void SetExtraArtwork(const TiXmlElement* arttypes, std::vector<std::string>& artworkMap) const;

    std::vector<std::string> m_videoStackStrings;
    std::vector<std::string> m_folderStackStrings;

    mutable CCriticalSection m_listCritSection;
    std::map<int, AdvancedSettingsCallback> m_settingsLoadedCallbacks;
    std::string m_metadataSourcesPriv;
};
