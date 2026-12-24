/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/ISubSettings.h"
#include "settings/SettingControl.h"
#include "settings/SettingCreator.h"
#include "settings/SettingsBase.h"

#include <string>

class CSettingList;
class TiXmlElement;
class TiXmlNode;

/*!
 \brief Wrapper around CSettingsManager responsible for properly setting up
 the settings manager and registering all the callbacks, handlers and custom
 setting types.
 \sa CSettingsManager
 */
class CSettings : public CSettingsBase, public CSettingCreator, public CSettingControlCreator
                , private ISubSettings
{
public:
  static constexpr auto SETTING_LOOKANDFEEL_SKIN = "lookandfeel.skin";
  static constexpr auto SETTING_LOOKANDFEEL_SKINSETTINGS = "lookandfeel.skinsettings";
  static constexpr auto SETTING_LOOKANDFEEL_SKINTHEME = "lookandfeel.skintheme";
  static constexpr auto SETTING_LOOKANDFEEL_SKINCOLORS = "lookandfeel.skincolors";
  static constexpr auto SETTING_LOOKANDFEEL_FONT = "lookandfeel.font";
  static constexpr auto SETTING_LOOKANDFEEL_SKINZOOM = "lookandfeel.skinzoom";
  static constexpr auto SETTING_LOOKANDFEEL_STARTUPACTION = "lookandfeel.startupaction";
  static constexpr auto SETTING_LOOKANDFEEL_STARTUPWINDOW = "lookandfeel.startupwindow";
  static constexpr auto SETTING_LOOKANDFEEL_SOUNDSKIN = "lookandfeel.soundskin";
  static constexpr auto SETTING_LOOKANDFEEL_ENABLERSSFEEDS = "lookandfeel.enablerssfeeds";
  static constexpr auto SETTING_LOOKANDFEEL_RSSEDIT = "lookandfeel.rssedit";
  static constexpr auto SETTING_LOOKANDFEEL_STEREOSTRENGTH = "lookandfeel.stereostrength";
  static constexpr auto SETTING_LOCALE_LANGUAGE = "locale.language";
  static constexpr auto SETTING_LOCALE_COUNTRY = "locale.country";
  static constexpr auto SETTING_LOCALE_CHARSET = "locale.charset";
  static constexpr auto SETTING_LOCALE_KEYBOARDLAYOUTS = "locale.keyboardlayouts";
  static constexpr auto SETTING_LOCALE_ACTIVEKEYBOARDLAYOUT = "locale.activekeyboardlayout";
  static constexpr auto SETTING_LOCALE_SHORTDATEFORMAT = "locale.shortdateformat";
  static constexpr auto SETTING_LOCALE_LONGDATEFORMAT = "locale.longdateformat";
  static constexpr auto SETTING_LOCALE_TIMEFORMAT = "locale.timeformat";
  static constexpr auto SETTING_LOCALE_USE24HOURCLOCK = "locale.use24hourclock";
  static constexpr auto SETTING_LOCALE_TEMPERATUREUNIT = "locale.temperatureunit";
  static constexpr auto SETTING_LOCALE_SPEEDUNIT = "locale.speedunit";
  static constexpr auto SETTING_FILELISTS_SHOWPARENTDIRITEMS = "filelists.showparentdiritems";
  static constexpr auto SETTING_FILELISTS_SHOWEXTENSIONS = "filelists.showextensions";
  static constexpr auto SETTING_FILELISTS_IGNORETHEWHENSORTING = "filelists.ignorethewhensorting";
  static constexpr auto SETTING_FILELISTS_ALLOWFILEDELETION = "filelists.allowfiledeletion";
  static constexpr auto SETTING_FILELISTS_CONFIRMFILEDELETION = "filelists.confirmfiledeletion";
  static constexpr auto SETTING_FILELISTS_SHOWADDSOURCEBUTTONS = "filelists.showaddsourcebuttons";
  static constexpr auto SETTING_FILELISTS_SHOWHIDDEN = "filelists.showhidden";
  static constexpr auto SETTING_SCREENSAVER_MODE = "screensaver.mode";
  static constexpr auto SETTING_SCREENSAVER_SETTINGS = "screensaver.settings";
  static constexpr auto SETTING_SCREENSAVER_PREVIEW = "screensaver.preview";
  static constexpr auto SETTING_SCREENSAVER_TIME = "screensaver.time";
  static constexpr auto SETTING_SCREENSAVER_DISABLEFORAUDIO = "screensaver.disableforaudio";
  static constexpr auto SETTING_SCREENSAVER_USEDIMONPAUSE = "screensaver.usedimonpause";
  static constexpr auto SETTING_WINDOW_WIDTH = "window.width";
  static constexpr auto SETTING_WINDOW_HEIGHT = "window.height";
  static constexpr auto SETTING_VIDEOLIBRARY_SHOWUNWATCHEDPLOTS = "videolibrary.showunwatchedplots";
  static constexpr auto SETTING_VIDEOLIBRARY_LANGUAGEDETAILS = "videolibrary.languagedetails";
  static constexpr auto SETTING_VIDEOLIBRARY_ACTORTHUMBS = "videolibrary.actorthumbs";
  static constexpr auto SETTING_MYVIDEOS_FLATTEN = "myvideos.flatten";
  static constexpr auto SETTING_VIDEOLIBRARY_FLATTENVERSIONS = "videolibrary.flattenversions";
  static constexpr auto SETTING_VIDEOLIBRARY_FLATTENTVSHOWS = "videolibrary.flattentvshows";
  static constexpr auto SETTING_VIDEOLIBRARY_TVSHOWSSELECTFIRSTUNWATCHEDITEM =
      "videolibrary.tvshowsselectfirstunwatcheditem";
  static constexpr auto SETTING_VIDEOLIBRARY_TVSHOWSINCLUDEALLSEASONSANDSPECIALS =
      "videolibrary.tvshowsincludeallseasonsandspecials";
  static constexpr auto SETTING_VIDEOLIBRARY_SHOWALLITEMS = "videolibrary.showallitems";
  static constexpr auto SETTING_VIDEOLIBRARY_GROUPMOVIESETS = "videolibrary.groupmoviesets";
  static constexpr auto SETTING_VIDEOLIBRARY_GROUPSINGLEITEMSETS =
      "videolibrary.groupsingleitemsets";
  static constexpr auto SETTING_VIDEOLIBRARY_UPDATEONSTARTUP = "videolibrary.updateonstartup";
  static constexpr auto SETTING_VIDEOLIBRARY_BACKGROUNDUPDATE = "videolibrary.backgroundupdate";
  static constexpr auto SETTING_VIDEOLIBRARY_CLEANUP = "videolibrary.cleanup";
  static constexpr auto SETTING_VIDEOLIBRARY_EXPORT = "videolibrary.export";
  static constexpr auto SETTING_VIDEOLIBRARY_IMPORT = "videolibrary.import";
  static constexpr auto SETTING_VIDEOLIBRARY_SHOWEMPTYTVSHOWS = "videolibrary.showemptytvshows";
  static constexpr auto SETTING_VIDEOLIBRARY_MOVIESETSFOLDER = "videolibrary.moviesetsfolder";
  static constexpr auto SETTING_VIDEOLIBRARY_ARTWORK_LEVEL = "videolibrary.artworklevel";
  static constexpr auto SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST = "videolibrary.movieartwhitelist";
  static constexpr auto SETTING_VIDEOLIBRARY_TVSHOWART_WHITELIST =
      "videolibrary.tvshowartwhitelist";
  static constexpr auto SETTING_VIDEOLIBRARY_EPISODEART_WHITELIST =
      "videolibrary.episodeartwhitelist";
  static constexpr auto SETTING_VIDEOLIBRARY_MUSICVIDEOART_WHITELIST =
      "videolibrary.musicvideoartwhitelist";
  static constexpr auto SETTING_VIDEOLIBRARY_SHOWPERFORMERS =
      "videolibrary.musicvideosallperformers";
  static constexpr auto SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION = "videolibrary.similarvideoaction";
  static constexpr auto SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT =
      "videolibrary.newversionsaredefault";
  static constexpr auto SETTING_VIDEOLIBRARY_IGNOREVIDEOEXTRAS = "videolibrary.ignorevideoextras";
  static constexpr auto SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING = "videolibrary.artretrievaltiming";
  static constexpr auto SETTING_LOCALE_AUDIOLANGUAGE = "locale.audiolanguage";
  // Hades: the variety of a language that goes first among streams in it (castellano or latino...)
  static constexpr auto SETTING_LOCALE_LANGUAGEVARIETY = "locale.languagevariety";
  static constexpr auto SETTING_VIDEOPLAYER_PREFERDEFAULTFLAG = "videoplayer.preferdefaultflag";
  static constexpr auto SETTING_VIDEOPLAYER_AUTOPLAYNEXTITEM = "videoplayer.autoplaynextitem";
  static constexpr auto SETTING_VIDEOPLAYER_SEEKSTEPS = "videoplayer.seeksteps";
  static constexpr auto SETTING_VIDEOPLAYER_SEEKDELAY = "videoplayer.seekdelay";
  static constexpr auto SETTING_VIDEOPLAYER_MAX_SMOOTH_FF_SPEED = "videoplayer.maxsmoothff";
  static constexpr auto SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE = "videoplayer.adjustrefreshrate";
  static constexpr auto SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK = "videoplayer.usedisplayasclock";
  static constexpr auto SETTING_VIDEOPLAYER_ERRORINASPECT = "videoplayer.errorinaspect";
  static constexpr auto SETTING_VIDEOPLAYER_STRETCH43 = "videoplayer.stretch43";
  //! Hades: each picture of a Dolby Vision video zoomed to its active area, in the view mode Normal
  //! (ActiveAreaZoom.h)
  static constexpr auto SETTING_VIDEOPLAYER_HADESACTIVEAREAZOOM = "videoplayer.hadesactiveareazoom";
  static constexpr auto SETTING_VIDEOPLAYER_TELETEXTENABLED = "videoplayer.teletextenabled";
  static constexpr auto SETTING_VIDEOPLAYER_TELETEXTSCALE = "videoplayer.teletextscale";
  static constexpr auto SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE =
      "videoplayer.stereoscopicplaybackmode";
  static constexpr auto SETTING_VIDEOPLAYER_QUITSTEREOMODEONSTOP =
      "videoplayer.quitstereomodeonstop";
  static constexpr auto SETTING_VIDEOPLAYER_RENDERMETHOD = "videoplayer.rendermethod";
  static constexpr auto SETTING_VIDEOPLAYER_HQSCALERS = "videoplayer.hqscalers";
  static constexpr auto SETTING_VIDEOPLAYER_HQSCALERPRECISION = "videoplayer.hqscalerprecision";
  //! Hades: the upscalers (UpscalerChoice.h): for videos of 1080p and above, smaller ones, animation
  static constexpr auto SETTING_VIDEOPLAYER_HADESUPSCALERHD = "videoplayer.hadesupscalerhd";
  static constexpr auto SETTING_VIDEOPLAYER_HADESUPSCALERSD = "videoplayer.hadesupscalersd";
  static constexpr auto SETTING_VIDEOPLAYER_HADESUPSCALERANIME = "videoplayer.hadesupscaleranime";
  static constexpr auto SETTING_VIDEOPLAYER_HADESUPSCALERFAST = "videoplayer.hadesupscalerfast";
  static constexpr auto SETTING_VIDEOPLAYER_HADESUPSCALERANIMEFOLDER =
      "videoplayer.hadesupscaleranimefolder";
  //! Hades: what a picture is given besides being drawn as it is (VideoRenderers/PictureExtras.h): the bands of 8-bit
  //! SDR smoothed, the sharpness that a picture profile gives, and the chroma drawn without halos at its edges
  static constexpr auto SETTING_VIDEOSCREEN_HADESDEBAND = "videoscreen.hadesdeband";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSHARPNESS = "videoscreen.hadessharpness";
  static constexpr auto SETTING_VIDEOSCREEN_HADESCHROMAEDGES = "videoscreen.hadeschromaedges";
  static constexpr auto SETTING_VIDEOPLAYER_USESUPERRESOLUTION = "videoplayer.usesuperresolution";
  static constexpr auto SETTING_VIDEOPLAYER_HIGHPRECISIONPROCESSING = "videoplayer.highprecision";
  static constexpr auto SETTING_VIDEOPLAYER_USEMEDIACODEC = "videoplayer.usemediacodec";
  static constexpr auto SETTING_VIDEOPLAYER_USEMEDIACODECSURFACE =
      "videoplayer.usemediacodecsurface";
  static constexpr auto SETTING_VIDEOPLAYER_USEDECODERFILTER = "videoplayer.usedecoderfilter";
  static constexpr auto SETTING_VIDEOPLAYER_USEVDPAU = "videoplayer.usevdpau";
  static constexpr auto SETTING_VIDEOPLAYER_USEVDPAUMIXER = "videoplayer.usevdpaumixer";
  static constexpr auto SETTING_VIDEOPLAYER_USEVDPAUMPEG2 = "videoplayer.usevdpaumpeg2";
  static constexpr auto SETTING_VIDEOPLAYER_USEVDPAUMPEG4 = "videoplayer.usevdpaumpeg4";
  static constexpr auto SETTING_VIDEOPLAYER_USEVDPAUVC1 = "videoplayer.usevdpauvc1";
  static constexpr auto SETTING_VIDEOPLAYER_USEDXVA2 = "videoplayer.usedxva2";
  static constexpr auto SETTING_VIDEOPLAYER_USEVTB = "videoplayer.usevtb";
  static constexpr auto SETTING_VIDEOPLAYER_USEPRIMEDECODER = "videoplayer.useprimedecoder";
  static constexpr auto SETTING_VIDEOPLAYER_USEPRIMERENDERER = "videoplayer.useprimerenderer";
  static constexpr auto SETTING_VIDEOPLAYER_USESTARFISHDECODER = "videoplayer.usestarfishdecoder";
  static constexpr auto SETTING_VIDEOPLAYER_USESTAGEFRIGHT = "videoplayer.usestagefright";
  static constexpr auto SETTING_VIDEOPLAYER_LIMITGUIUPDATE = "videoplayer.limitguiupdate";
  static constexpr auto SETTING_VIDEOPLAYER_SUPPORTMVC = "videoplayer.supportmvc";
  //! Hades: whether both views of a video that codes its two eyes as two views (a 3D Blu-ray,
  //! H.264 MVC) are decoded, and it is shown as a stereoscopic video (0: never, 1: where the
  //! display says that it takes 3D, 2: always; see KODI::MULTIVIEW)
  static constexpr auto SETTING_VIDEOPLAYER_HADES3DMVC = "videoplayer.hades3dmvc";
  //! Hades: the depth of the whole 3D picture, in thousandths of its width, more is nearer; the
  //! limits are KODI::STEREODEPTH::PICTURE_DEPTH_LIMIT (StereoPictureDepth.h)
  static constexpr auto SETTING_VIDEOPLAYER_HADES3DDEPTH = "videoplayer.hades3ddepth";
  static constexpr auto SETTING_VIDEOPLAYER_HADES3DBRIGHTER = "videoplayer.hades3dbrighter";
  //! Hades: ask which edition to play when a Matroska file has several (MatroskaEditionChoice)
  static constexpr auto SETTING_VIDEOPLAYER_HADESMKVEDITIONS = "videoplayer.hadesmkveditions";
  //! Hades: the settings of films and episodes from add-ons kept by what they are (FilmMemory.h)
  static constexpr auto SETTING_VIDEOPLAYER_HADESFILMMEMORY = "videoplayer.hadesfilmmemory";
  //! Hades: the frames chosen as many whole refresh periods later than Kodi's display latency says
  //! as their flips were measured to come sooner (MeasuredLatency.h); taken at the next video or seek
  static constexpr auto SETTING_VIDEOPLAYER_HADESMEASUREDLATENCY =
      "videoplayer.hadesmeasuredlatency";
  //! Hades: films in the fields of interlaced video are put back together (FieldCadence.h)
  static constexpr auto SETTING_VIDEOPLAYER_HADESFILMFIELDS = "videoplayer.hadesfilmfields";
  //! Hades: the clock of an AMD GPU raised for a video that does not keep up (GPUPOWER::CClockRaise)
  static constexpr auto SETTING_VIDEOPLAYER_HADESGPUCLOCK = "videoplayer.hadesgpuclock";
  static constexpr auto SETTING_VIDEOPLAYER_CONVERTDOVI = "videoplayer.convertdovi";
  static constexpr auto SETTING_VIDEOPLAYER_ALLOWEDHDRFORMATS = "videoplayer.allowedhdrformats";
  static constexpr auto SETTING_VIDEOPLAYER_DOVIZEROLEVEL5 = "videoplayer.dovizerolevel5";
  static constexpr auto SETTING_VIDEOPLAYER_FILESTREAMDISPLAYORDER =
      "videoplayer.filestreamdisplayorder";
  static constexpr auto SETTING_VIDEOPLAYER_QUEUETIMESIZE = "videoplayer.queuetimesize";
  static constexpr auto SETTING_VIDEOPLAYER_QUEUEDATASIZE = "videoplayer.queuedatasize";
  static constexpr auto SETTING_MYVIDEOS_SELECTACTION = "myvideos.selectaction";
  static constexpr auto SETTING_MYVIDEOS_PLAYACTION = "myvideos.playaction";
  static constexpr auto SETTING_MYVIDEOS_USETAGS = "myvideos.usetags";
  static constexpr auto SETTING_MYVIDEOS_EXTRACTFLAGS = "myvideos.extractflags";
  static constexpr auto SETTING_MYVIDEOS_EXTRACTCHAPTERTHUMBS = "myvideos.extractchapterthumbs";
  static constexpr auto SETTING_MYVIDEOS_REPLACELABELS = "myvideos.replacelabels";
  static constexpr auto SETTING_MYVIDEOS_EXTRACTTHUMB = "myvideos.extractthumb";
  static constexpr auto SETTING_MYVIDEOS_STACKVIDEOS = "myvideos.stackvideos";
  static constexpr auto SETTING_LOCALE_SUBTITLELANGUAGE = "locale.subtitlelanguage";
  static constexpr auto SETTING_SUBTITLES_HIDESAMEAUDIOLANGUAGE = "subtitles.hidesameaudiolanguage";
  static constexpr auto SETTING_SUBTITLES_PARSECAPTIONS = "subtitles.parsecaptions";
  static constexpr auto SETTING_SUBTITLES_CAPTIONSALIGN = "subtitles.captionsalign";
  static constexpr auto SETTING_SUBTITLES_CAPTIONSIMPAIRED = "subtitles.captionsimpaired";
  static constexpr auto SETTING_SUBTITLES_ALIGN = "subtitles.align";
  //! Hades (2.0): where subtitles go in a film whose black bars are in the video: where the position
  //! above puts them, into the bar under the picture, or inside the picture next to the bars
  //! (VideoRenderers/SubtitleBars.h, Mode)
  static constexpr auto SETTING_SUBTITLES_HADESBARS = "subtitles.hadesbars";
  //! Hades (2.0): how far from the bars subtitles inside the picture sit, in the units of the vertical
  //! margin (SubtitleBars.h, TextMarginOf(), PictureMarginOf())
  static constexpr auto SETTING_SUBTITLES_HADESBARSMARGIN = "subtitles.hadesbarsmargin";
  //! Hades (2.0): a move of subtitles by the user kept for the next videos and every display mode
  //! (VideoRenderers/SubtitleKeptPosition.h), and the move kept, in ten-thousandths of the height
  static constexpr auto SETTING_SUBTITLES_HADESKEEPPOSITION = "subtitles.hadeskeepposition";
  static constexpr auto SETTING_SUBTITLES_HADESKEPTPOSITION = "subtitles.hadeskeptposition";
  //! Hades: subtitles in the black bars under the picture, up to 1.3.2; taken over by
  //! SETTING_SUBTITLES_HADESBARS and kept, hidden, as earlier builds read it
  static constexpr auto SETTING_SUBTITLES_HADESINBARS = "subtitles.hadesinbars";
  //! Hades: subtitles inside the picture, just above the bar under it, up to 1.3.2; the same
  static constexpr auto SETTING_SUBTITLES_HADESINPICTURE = "subtitles.hadesinpicture";
  static constexpr auto SETTING_SUBTITLES_STEREOSCOPICDEPTH = "subtitles.stereoscopicdepth";
  //! Hades: the depth of subtitles and of the interface over a 3D video that carries none of its
  //! own: measured from the picture (HADES_STEREO_DEPTH_AUTOMATIC) or the setting above alone
  static constexpr auto SETTING_SUBTITLES_HADESSTEREODEPTH = "subtitles.hadesstereodepth";
  static constexpr auto SETTING_SUBTITLES_FONTNAME = "subtitles.fontname";
  static constexpr auto SETTING_SUBTITLES_FONTSIZE = "subtitles.fontsize";
  static constexpr auto SETTING_SUBTITLES_STYLE = "subtitles.style";
  static constexpr auto SETTING_SUBTITLES_COLOR = "subtitles.colorpick";
  static constexpr auto SETTING_SUBTITLES_BORDERSIZE = "subtitles.bordersize";
  static constexpr auto SETTING_SUBTITLES_BORDERCOLOR = "subtitles.bordercolorpick";
  static constexpr auto SETTING_SUBTITLES_OPACITY = "subtitles.opacity";
  static constexpr auto SETTING_SUBTITLES_BLUR = "subtitles.blur";
  static constexpr auto SETTING_SUBTITLES_LINE_SPACING = "subtitles.linespacing";
  static constexpr auto SETTING_SUBTITLES_BACKGROUNDTYPE = "subtitles.backgroundtype";
  static constexpr auto SETTING_SUBTITLES_SHADOWCOLOR = "subtitles.shadowcolor";
  static constexpr auto SETTING_SUBTITLES_SHADOWOPACITY = "subtitles.shadowopacity";
  static constexpr auto SETTING_SUBTITLES_SHADOWSIZE = "subtitles.shadowsize";
  static constexpr auto SETTING_SUBTITLES_BGCOLOR = "subtitles.bgcolorpick";
  static constexpr auto SETTING_SUBTITLES_BGOPACITY = "subtitles.bgopacity";
  static constexpr auto SETTING_SUBTITLES_MARGINVERTICAL = "subtitles.marginvertical";
  static constexpr auto SETTING_SUBTITLES_BITMAPZOOM = "subtitles.bitmapzoom";
  static constexpr auto SETTING_SUBTITLES_BITMAPPOSITION = "subtitles.bitmapposition";
  static constexpr auto SETTING_SUBTITLES_HADESBITMAPWHEN = "subtitles.hadesbitmapwhen";
  static constexpr auto SETTING_SUBTITLES_HADESBITMAPEDGE = "subtitles.hadesbitmapedge";
  static constexpr auto SETTING_SUBTITLES_HADESBITMAPBRIGHTNESS = "subtitles.hadesbitmapbrightness";
  static constexpr auto SETTING_SUBTITLES_HADESBITMAPRANGE = "subtitles.hadesbitmaprange";
  static constexpr auto SETTING_SUBTITLES_HADESBITMAPSATURATION = "subtitles.hadesbitmapsaturation";
  static constexpr auto SETTING_SUBTITLES_CHARSET = "subtitles.charset";
  static constexpr auto SETTING_SUBTITLES_OVERRIDEFONTS = "subtitles.overridefonts";
  static constexpr auto SETTING_SUBTITLES_OVERRIDESTYLES = "subtitles.overridestyles";
  static constexpr auto SETTING_SUBTITLES_LANGUAGES = "subtitles.languages";
  static constexpr auto SETTING_SUBTITLES_STORAGEMODE = "subtitles.storagemode";
  static constexpr auto SETTING_SUBTITLES_CUSTOMPATH = "subtitles.custompath";
  static constexpr auto SETTING_SUBTITLES_PAUSEONSEARCH = "subtitles.pauseonsearch";
  static constexpr auto SETTING_SUBTITLES_DOWNLOADFIRST = "subtitles.downloadfirst";
  static constexpr auto SETTING_SUBTITLES_TV = "subtitles.tv";
  static constexpr auto SETTING_SUBTITLES_MOVIE = "subtitles.movie";
  //! Hades: subtitles from a file matched to the speech of the video
  static constexpr auto SETTING_SUBTITLES_HADESSPEECHSYNC = "subtitles.hadesspeechsync";
  static constexpr auto SETTING_DVDS_AUTOACTION = "dvds.autoaction";
  static constexpr auto SETTING_DVDS_PLAYERREGION = "dvds.playerregion";
  static constexpr auto SETTING_DVDS_AUTOMENU = "dvds.automenu";
  static constexpr auto SETTING_DISC_PLAYBACK = "disc.playback";
  static constexpr auto SETTING_BLURAY_PLAYERREGION = "bluray.playerregion";
  static constexpr auto SETTING_ACCESSIBILITY_AUDIOVISUAL = "accessibility.audiovisual";
  static constexpr auto SETTING_ACCESSIBILITY_AUDIOHEARING = "accessibility.audiohearing";
  static constexpr auto SETTING_ACCESSIBILITY_SUBHEARING = "accessibility.subhearing";
  static constexpr auto SETTING_SCRAPERS_MOVIESDEFAULT = "scrapers.moviesdefault";
  static constexpr auto SETTING_SCRAPERS_TVSHOWSDEFAULT = "scrapers.tvshowsdefault";
  static constexpr auto SETTING_SCRAPERS_MUSICVIDEOSDEFAULT = "scrapers.musicvideosdefault";
  static constexpr auto SETTING_PVRMANAGER_PRESELECTPLAYINGCHANNEL =
      "pvrmanager.preselectplayingchannel";
  static constexpr auto SETTING_PVRMANAGER_BACKENDCHANNELGROUPSORDER =
      "pvrmanager.backendchannelgroupsorder";
  static constexpr auto SETTING_PVRMANAGER_BACKENDCHANNELORDER = "pvrmanager.backendchannelorder";
  static constexpr auto SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERS =
      "pvrmanager.usebackendchannelnumbers";
  static constexpr auto SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERSALWAYS =
      "pvrmanager.usebackendchannelnumbersalways";
  static constexpr auto SETTING_PVRMANAGER_STARTGROUPCHANNELNUMBERSFROMONE =
      "pvrmanager.startgroupchannelnumbersfromone";
  static constexpr auto SETTING_PVRMANAGER_CLIENTPRIORITIES = "pvrmanager.clientpriorities";
  static constexpr auto SETTING_PVRMANAGER_CHANNELMANAGER = "pvrmanager.channelmanager";
  static constexpr auto SETTING_PVRMANAGER_GROUPMANAGER = "pvrmanager.groupmanager";
  static constexpr auto SETTING_PVRMANAGER_CHANNELSCAN = "pvrmanager.channelscan";
  static constexpr auto SETTING_PVRMANAGER_RESETDB = "pvrmanager.resetdb";
  static constexpr auto SETTING_PVRMANAGER_ADDONS = "pvrmanager.addons";
  static constexpr auto SETTING_PVRMENU_DISPLAYCHANNELINFO = "pvrmenu.displaychannelinfo";
  static constexpr auto SETTING_PVRMENU_CLOSECHANNELOSDONSWITCH = "pvrmenu.closechannelosdonswitch";
  static constexpr auto SETTING_PVRMENU_ICONPATH = "pvrmenu.iconpath";
  static constexpr auto SETTING_PVRMENU_SEARCHICONS = "pvrmenu.searchicons";
  static constexpr auto SETTING_EPG_PAST_DAYSTODISPLAY = "epg.pastdaystodisplay";
  static constexpr auto SETTING_EPG_FUTURE_DAYSTODISPLAY = "epg.futuredaystodisplay";
  static constexpr auto SETTING_EPG_SELECTACTION = "epg.selectaction";
  static constexpr auto SETTING_EPG_HIDENOINFOAVAILABLE = "epg.hidenoinfoavailable";
  static constexpr auto SETTING_EPG_EPGUPDATE = "epg.epgupdate";
  static constexpr auto SETTING_EPG_PREVENTUPDATESWHILEPLAYINGTV =
      "epg.preventupdateswhileplayingtv";
  static constexpr auto SETTING_EPG_RESETEPG = "epg.resetepg";
  static constexpr auto SETTING_PVRPLAYBACK_SWITCHTOFULLSCREENCHANNELTYPES =
      "pvrplayback.switchtofullscreenchanneltypes";
  static constexpr auto SETTING_PVRPLAYBACK_SIGNALQUALITY = "pvrplayback.signalquality";
  static constexpr auto SETTING_PVRPLAYBACK_CONFIRMCHANNELSWITCH =
      "pvrplayback.confirmchannelswitch";
  static constexpr auto SETTING_PVRPLAYBACK_CHANNELENTRYTIMEOUT = "pvrplayback.channelentrytimeout";
  static constexpr auto SETTING_PVRPLAYBACK_DELAYMARKLASTWATCHED =
      "pvrplayback.delaymarklastwatched";
  static constexpr auto SETTING_PVRPLAYBACK_FPS = "pvrplayback.fps";
  static constexpr auto SETTING_PVRPLAYBACK_AUTOPLAYNEXTPROGRAMME =
      "pvrplayback.autoplaynextprogramme";
  static constexpr auto SETTING_PVRRECORD_INSTANTRECORDACTION = "pvrrecord.instantrecordaction";
  static constexpr auto SETTING_PVRRECORD_INSTANTRECORDTIME = "pvrrecord.instantrecordtime";
  static constexpr auto SETTING_PVRRECORD_MARGINSTART = "pvrrecord.marginstart";
  static constexpr auto SETTING_PVRRECORD_MARGINEND = "pvrrecord.marginend";
  static constexpr auto SETTING_PVRRECORD_TIMERNOTIFICATIONS = "pvrrecord.timernotifications";
  static constexpr auto SETTING_PVRRECORD_DELETEAFTERWATCH = "pvrrecord.deleteafterwatch";
  static constexpr auto SETTING_PVRRECORD_GROUPRECORDINGS = "pvrrecord.grouprecordings";
  static constexpr auto SETTING_PVRREMINDERS_AUTOCLOSEDELAY = "pvrreminders.autoclosedelay";
  static constexpr auto SETTING_PVRREMINDERS_AUTORECORD = "pvrreminders.autorecord";
  static constexpr auto SETTING_PVRREMINDERS_AUTOSWITCH = "pvrreminders.autoswitch";
  static constexpr auto SETTING_PVRPOWERMANAGEMENT_ENABLED = "pvrpowermanagement.enabled";
  static constexpr auto SETTING_PVRPOWERMANAGEMENT_BACKENDIDLETIME =
      "pvrpowermanagement.backendidletime";
  static constexpr auto SETTING_PVRPOWERMANAGEMENT_SETWAKEUPCMD = "pvrpowermanagement.setwakeupcmd";
  static constexpr auto SETTING_PVRPOWERMANAGEMENT_PREWAKEUP = "pvrpowermanagement.prewakeup";
  static constexpr auto SETTING_PVRPOWERMANAGEMENT_DAILYWAKEUP = "pvrpowermanagement.dailywakeup";
  static constexpr auto SETTING_PVRPOWERMANAGEMENT_DAILYWAKEUPTIME =
      "pvrpowermanagement.dailywakeuptime";
  static constexpr auto SETTING_PVRPARENTAL_ENABLED = "pvrparental.enabled";
  static constexpr auto SETTING_PVRPARENTAL_PIN = "pvrparental.pin";
  static constexpr auto SETTING_PVRPARENTAL_DURATION = "pvrparental.duration";
  static constexpr auto SETTING_PVRCLIENT_MENUHOOK = "pvrclient.menuhook";
  static constexpr auto SETTING_PVRTIMERS_HIDEDISABLEDTIMERS = "pvrtimers.hidedisabledtimers";
  static constexpr auto SETTING_MUSICLIBRARY_SHOWCOMPILATIONARTISTS =
      "musiclibrary.showcompilationartists";
  static constexpr auto SETTING_MUSICLIBRARY_SHOWDISCS = "musiclibrary.showdiscs";
  static constexpr auto SETTING_MUSICLIBRARY_USEORIGINALDATE = "musiclibrary.useoriginaldate";
  static constexpr auto SETTING_MUSICLIBRARY_USEARTISTSORTNAME = "musiclibrary.useartistsortname";
  static constexpr auto SETTING_MUSICLIBRARY_DOWNLOADINFO = "musiclibrary.downloadinfo";
  static constexpr auto SETTING_MUSICLIBRARY_ARTISTSFOLDER = "musiclibrary.artistsfolder";
  static constexpr auto SETTING_MUSICLIBRARY_PREFERONLINEALBUMART =
      "musiclibrary.preferonlinealbumart";
  static constexpr auto SETTING_MUSICLIBRARY_ARTWORKLEVEL = "musiclibrary.artworklevel";
  static constexpr auto SETTING_MUSICLIBRARY_USEALLLOCALART = "musiclibrary.usealllocalart";
  static constexpr auto SETTING_MUSICLIBRARY_USEALLREMOTEART = "musiclibrary.useallremoteart";
  static constexpr auto SETTING_MUSICLIBRARY_ARTISTART_WHITELIST =
      "musiclibrary.artistartwhitelist";
  static constexpr auto SETTING_MUSICLIBRARY_ALBUMART_WHITELIST = "musiclibrary.albumartwhitelist";
  static constexpr auto SETTING_MUSICLIBRARY_MUSICTHUMBS = "musiclibrary.musicthumbs";
  static constexpr auto SETTING_MUSICLIBRARY_ALBUMSSCRAPER = "musiclibrary.albumsscraper";
  static constexpr auto SETTING_MUSICLIBRARY_ARTISTSSCRAPER = "musiclibrary.artistsscraper";
  static constexpr auto SETTING_MUSICLIBRARY_OVERRIDETAGS = "musiclibrary.overridetags";
  static constexpr auto SETTING_MUSICLIBRARY_SHOWALLITEMS = "musiclibrary.showallitems";
  static constexpr auto SETTING_MUSICLIBRARY_UPDATEONSTARTUP = "musiclibrary.updateonstartup";
  static constexpr auto SETTING_MUSICLIBRARY_BACKGROUNDUPDATE = "musiclibrary.backgroundupdate";
  static constexpr auto SETTING_MUSICLIBRARY_CLEANUP = "musiclibrary.cleanup";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT = "musiclibrary.export";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_FILETYPE = "musiclibrary.exportfiletype";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_FOLDER = "musiclibrary.exportfolder";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_ITEMS = "musiclibrary.exportitems";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_UNSCRAPED = "musiclibrary.exportunscraped";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_OVERWRITE = "musiclibrary.exportoverwrite";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_ARTWORK = "musiclibrary.exportartwork";
  static constexpr auto SETTING_MUSICLIBRARY_EXPORT_SKIPNFO = "musiclibrary.exportskipnfo";
  static constexpr auto SETTING_MUSICLIBRARY_IMPORT = "musiclibrary.import";
  static constexpr auto SETTING_MAINTENANCE_CLEANIMAGECACHE = "maintenance.cleanimagecache";
  static constexpr auto SETTING_MUSICPLAYER_AUTOPLAYNEXTITEM = "musicplayer.autoplaynextitem";
  static constexpr auto SETTING_MUSICPLAYER_QUEUEBYDEFAULT = "musicplayer.queuebydefault";
  static constexpr auto SETTING_MUSICPLAYER_SEEKSTEPS = "musicplayer.seeksteps";
  static constexpr auto SETTING_MUSICPLAYER_SEEKDELAY = "musicplayer.seekdelay";
  static constexpr auto SETTING_MUSICPLAYER_REPLAYGAINTYPE = "musicplayer.replaygaintype";
  static constexpr auto SETTING_MUSICPLAYER_REPLAYGAINPREAMP = "musicplayer.replaygainpreampdb";
  static constexpr auto SETTING_MUSICPLAYER_REPLAYGAINNOGAINPREAMP =
      "musicplayer.replaygainnogainpreampdb";
  static constexpr auto SETTING_MUSICPLAYER_REPLAYGAINAVOIDCLIPPING =
      "musicplayer.replaygainavoidclipping";
  static constexpr auto SETTING_MUSICPLAYER_CROSSFADE = "musicplayer.crossfade";
  static constexpr auto SETTING_MUSICPLAYER_CROSSFADEALBUMTRACKS =
      "musicplayer.crossfadealbumtracks";
  static constexpr auto SETTING_MUSICPLAYER_VISUALISATION = "musicplayer.visualisation";
  static constexpr auto SETTING_MUSICFILES_SELECTACTION = "musicfiles.selectaction";
  static constexpr auto SETTING_MUSICFILES_USETAGS = "musicfiles.usetags";
  static constexpr auto SETTING_MUSICFILES_TRACKFORMAT = "musicfiles.trackformat";
  static constexpr auto SETTING_MUSICFILES_NOWPLAYINGTRACKFORMAT =
      "musicfiles.nowplayingtrackformat";
  static constexpr auto SETTING_MUSICFILES_LIBRARYTRACKFORMAT = "musicfiles.librarytrackformat";
  static constexpr auto SETTING_MUSICFILES_FINDREMOTETHUMBS = "musicfiles.findremotethumbs";
  static constexpr auto SETTING_AUDIOCDS_AUTOACTION = "audiocds.autoaction";
  static constexpr auto SETTING_AUDIOCDS_USECDDB = "audiocds.usecddb";
  static constexpr auto SETTING_AUDIOCDS_RECORDINGPATH = "audiocds.recordingpath";
  static constexpr auto SETTING_AUDIOCDS_TRACKPATHFORMAT = "audiocds.trackpathformat";
  static constexpr auto SETTING_AUDIOCDS_ENCODER = "audiocds.encoder";
  static constexpr auto SETTING_AUDIOCDS_SETTINGS = "audiocds.settings";
  static constexpr auto SETTING_AUDIOCDS_EJECTONRIP = "audiocds.ejectonrip";
  static constexpr auto SETTING_MYMUSIC_SONGTHUMBINVIS = "mymusic.songthumbinvis";
  static constexpr auto SETTING_MYMUSIC_DEFAULTLIBVIEW = "mymusic.defaultlibview";
  static constexpr auto SETTING_PICTURES_USETAGS = "pictures.usetags";
  static constexpr auto SETTING_PICTURES_GENERATETHUMBS = "pictures.generatethumbs";
  static constexpr auto SETTING_PICTURES_SHOWVIDEOS = "pictures.showvideos";
  //! Hades: the clips of Live Photos and Motion Photos (pictures/MotionPhoto.h); on by default
  static constexpr auto SETTING_PICTURES_HADESMOTIONPHOTOS = "pictures.hadesmotionphotos";
  static constexpr auto SETTING_PICTURES_DISPLAYRESOLUTION = "pictures.displayresolution";
  static constexpr auto SETTING_SLIDESHOW_STAYTIME = "slideshow.staytime";
  static constexpr auto SETTING_SLIDESHOW_DISPLAYEFFECTS = "slideshow.displayeffects";
  static constexpr auto SETTING_SLIDESHOW_SHUFFLE = "slideshow.shuffle";
  static constexpr auto SETTING_SLIDESHOW_HIGHQUALITYDOWNSCALING =
      "slideshow.highqualitydownscaling";
  static constexpr auto SETTING_WEATHER_CURRENTLOCATION = "weather.currentlocation";
  static constexpr auto SETTING_WEATHER_ADDON = "weather.addon";
  static constexpr auto SETTING_WEATHER_ADDONSETTINGS = "weather.addonsettings";
  static constexpr auto SETTING_SERVICES_DEVICENAME = "services.devicename";
  static constexpr auto SETTING_SERVICES_DEVICEUUID = "services.deviceuuid";
  static constexpr auto SETTING_SERVICES_UPNP = "services.upnp";
  static constexpr auto SETTING_SERVICES_UPNPSERVER = "services.upnpserver";
  static constexpr auto SETTING_SERVICES_UPNPANNOUNCE = "services.upnpannounce";
  static constexpr auto SETTING_SERVICES_UPNPLOOKFOREXTERNALSUBTITLES =
      "services.upnplookforexternalsubtitles";
  static constexpr auto SETTING_SERVICES_UPNPCONTROLLER = "services.upnpcontroller";
  static constexpr auto SETTING_SERVICES_UPNPPLAYERVOLUMESYNC = "services.upnpplayervolumesync";
  static constexpr auto SETTING_SERVICES_UPNPRENDERER = "services.upnprenderer";
  static constexpr auto SETTING_SERVICES_WEBSERVER = "services.webserver";
  static constexpr auto SETTING_SERVICES_WEBSERVERPORT = "services.webserverport";
  static constexpr auto SETTING_SERVICES_WEBSERVERAUTHENTICATION =
      "services.webserverauthentication";
  static constexpr auto SETTING_SERVICES_WEBSERVERUSERNAME = "services.webserverusername";
  static constexpr auto SETTING_SERVICES_WEBSERVERPASSWORD = "services.webserverpassword";
  static constexpr auto SETTING_SERVICES_WEBSERVERSSL = "services.webserverssl";
  static constexpr auto SETTING_SERVICES_WEBSKIN = "services.webskin";
  // Hades: the page in a phone's browser (CHadesWeb)
  static constexpr auto SETTING_SERVICES_HADESWEB = "services.hadesweb";
  static constexpr auto SETTING_SERVICES_HADESWEBADD = "services.hadeswebadd";
  static constexpr auto SETTING_SERVICES_HADESWEBPHONES = "services.hadeswebphones";
  static constexpr auto SETTING_SERVICES_ESENABLED = "services.esenabled";
  static constexpr auto SETTING_SERVICES_ESPORT = "services.esport";
  static constexpr auto SETTING_SERVICES_ESPORTRANGE = "services.esportrange";
  static constexpr auto SETTING_SERVICES_ESMAXCLIENTS = "services.esmaxclients";
  static constexpr auto SETTING_SERVICES_ESALLINTERFACES = "services.esallinterfaces";
  static constexpr auto SETTING_SERVICES_ESINITIALDELAY = "services.esinitialdelay";
  static constexpr auto SETTING_SERVICES_ESCONTINUOUSDELAY = "services.escontinuousdelay";
  static constexpr auto SETTING_SERVICES_ZEROCONF = "services.zeroconf";
  static constexpr auto SETTING_SERVICES_AIRPLAY = "services.airplay";
  static constexpr auto SETTING_SERVICES_AIRPLAYVOLUMECONTROL = "services.airplayvolumecontrol";
  static constexpr auto SETTING_SERVICES_USEAIRPLAYPASSWORD = "services.useairplaypassword";
  static constexpr auto SETTING_SERVICES_AIRPLAYPASSWORD = "services.airplaypassword";
  static constexpr auto SETTING_SERVICES_AIRPLAYVIDEOSUPPORT = "services.airplayvideosupport";
  static constexpr auto SETTING_SMB_WINSSERVER = "smb.winsserver";
  static constexpr auto SETTING_SMB_WORKGROUP = "smb.workgroup";
  static constexpr auto SETTING_SMB_MINPROTOCOL = "smb.minprotocol";
  static constexpr auto SETTING_SMB_MAXPROTOCOL = "smb.maxprotocol";
  static constexpr auto SETTING_SMB_LEGACYSECURITY = "smb.legacysecurity";
  static constexpr auto SETTING_SMB_CHUNKSIZE = "smb.chunksize";
  static constexpr auto SETTING_SERVICES_WSDISCOVERY = "services.wsdiscovery";
  static constexpr auto SETTING_VIDEOSCREEN_MONITOR = "videoscreen.monitor";
  static constexpr auto SETTING_VIDEOSCREEN_SCREEN = "videoscreen.screen";
  static constexpr auto SETTING_VIDEOSCREEN_WHITELIST = "videoscreen.whitelist";
  static constexpr auto SETTING_VIDEOSCREEN_RESOLUTION = "videoscreen.resolution";
  static constexpr auto SETTING_VIDEOSCREEN_SCREENMODE = "videoscreen.screenmode";
  static constexpr auto SETTING_VIDEOSCREEN_FAKEFULLSCREEN = "videoscreen.fakefullscreen";
  static constexpr auto SETTING_VIDEOSCREEN_BLANKDISPLAYS = "videoscreen.blankdisplays";
  static constexpr auto SETTING_VIDEOSCREEN_STEREOSCOPICMODE = "videoscreen.stereoscopicmode";
  static constexpr auto SETTING_VIDEOSCREEN_PREFEREDSTEREOSCOPICMODE =
      "videoscreen.preferedstereoscopicmode";
  static constexpr auto SETTING_VIDEOSCREEN_NOOFBUFFERS = "videoscreen.noofbuffers";
  static constexpr auto SETTING_VIDEOSCREEN_3DLUT = "videoscreen.cms3dlut";
  static constexpr auto SETTING_VIDEOSCREEN_DISPLAYPROFILE = "videoscreen.displayprofile";
  static constexpr auto SETTING_VIDEOSCREEN_GUICALIBRATION = "videoscreen.guicalibration";
  static constexpr auto SETTING_VIDEOSCREEN_TESTPATTERN = "videoscreen.testpattern";
  static constexpr auto SETTING_VIDEOSCREEN_LIMITEDRANGE = "videoscreen.limitedrange";
  static constexpr auto SETTING_VIDEOSCREEN_FRAMEPACKING = "videoscreen.framepacking";
  static constexpr auto SETTING_VIDEOSCREEN_10BITSURFACES = "videoscreen.10bitsurfaces";
  static constexpr auto SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE =
      "videoscreen.usesystemsdrpeakluminance";
  static constexpr auto SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE = "videoscreen.guipeakluminance";
  //! GUI white in HDR on GBM, in percent of the BT.2408 reference white (100 = 203 nits)
  static constexpr auto SETTING_VIDEOSCREEN_HADESGUIWHITE = "videoscreen.hadesguiwhite";
  //! Hades: the tone curve of the GUI in HDR on GBM: 0 BT.1886 (ITU-R BT.2408), 1 a 2.2 power, 2 sRGB
  static constexpr auto SETTING_VIDEOSCREEN_HADESGUICURVE = "videoscreen.hadesguicurve";
  //! Video of more than 8 bits through a half-float output where there is no 10-bit one (NVIDIA)
  static constexpr auto SETTING_VIDEOSCREEN_HADESFLOATOUTPUT = "videoscreen.hadesfloatoutput";
  //! Hades: the depth of the link for HDR10 and HLG: 0 automatic, 8 at most 8 bits
  //! (LinkDepthWanted(), windowing/gbm/LinkDepth.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRDEPTH = "videoscreen.hadeshdrdepth";
  // Hades: HDR at more than 8 bits where the graphics send RGB at 8 bits at most (HdrMoreBits.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRMOREBITS = "videoscreen.hadeshdrmorebits";
  // Hades: ... and RGB at 12 bits first where it fits, on GeForce GTX 16 and RTX 20 (HdrMoreBits.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRDEEPCOLOUR = "videoscreen.hadeshdrdeepcolour";
  //! Hades: the luminance that the HDR10 InfoFrame tells the display, limited (CWinSystemGbm::SetHDR())
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10LIMITON = "videoscreen.hadeshdr10limiton";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10LIMIT = "videoscreen.hadeshdr10limit";
  //! Hades: HDR10 and HDR10+ adapted to the display by the player (HDR10_ADAPT::Mode)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10ADAPT = "videoscreen.hadeshdr10adapt";
  //! Hades: HDR10 mapped by its own scene, measured (dvbridge_scene_map.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10SCENES = "videoscreen.hadeshdr10scenes";
  //! Hades: trades of the mapping of HDR10 by Hades, none of them the most faithful (dvbridge_hdr10_mapping)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10BRIGHTNESS = "videoscreen.hadeshdr10brightness";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10HIGHLIGHTS = "videoscreen.hadeshdr10highlights";
  //! Hades: ... and the brightest specks of each picture left out of the measurement of its scene
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10SPECKS = "videoscreen.hadeshdr10specks";
  //! Hades: ... and measured further ahead, with VA-API (cores/VideoPlayer/VideoRenderers/SceneAhead.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10LOOKAHEAD = "videoscreen.hadeshdr10lookahead";
  //! Hades: SDR video of BT.2020 primaries sent in BT.2020 as it is (KODI::UTILS::SDRWIDE)
  static constexpr auto SETTING_VIDEOSCREEN_HADESSDRBT2020 = "videoscreen.hadessdrbt2020";
  //! Hades: the container of the SDR output of HDR mapped to SDR: 0 BT.709 (the default, as Kodi), 1 BT.2020,
  //! 2 DCI-P3 (D65) (KODI::UTILS::SDRWIDE::Container)
  static constexpr auto SETTING_VIDEOSCREEN_HADESSDRHDRGAMUT = "videoscreen.hadessdrhdrgamut";
  // Hades: the gamut of the SDR output of an SDR video (KODI::UTILS::SDRWIDE): BT.709 by default
  static constexpr auto SETTING_VIDEOSCREEN_HADESSDRGAMUT = "videoscreen.hadessdrgamut";
  // Hades: the 3D LUT of a display (windowing/gbm/DisplayLut.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESMETER = "videoscreen.hadesmeter";
  static constexpr auto SETTING_VIDEOSCREEN_HADESLUT3D = "videoscreen.hadeslut3d";
  static constexpr auto SETTING_VIDEOSCREEN_HADESLUT3DSDR = "videoscreen.hadeslut3dsdr";
  // Hades: the wait for a slow display after a change of mode (windowing/gbm/DisplayWait.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDISPLAYWAIT = "videoscreen.hadesdisplaywait";
  static constexpr auto SETTING_VIDEOSCREEN_HADESLUT3DHDR = "videoscreen.hadeslut3dhdr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESLUT3DRANGE = "videoscreen.hadeslut3drange";
  static constexpr auto SETTING_VIDEOSCREEN_HADESLUT3DSDRGAMUT = "videoscreen.hadeslut3dsdrgamut";
  // Hades (3.0): the picture by hand (windowing/gbm/PictureByHand.h). Of the display, kept for each one: its fine
  // adjustment, its greys (a file) and its own colours
  static constexpr auto SETTING_VIDEOSCREEN_HADESFINESDR = "videoscreen.hadesfinesdr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESFINEHDR = "videoscreen.hadesfinehdr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESGREYSDR = "videoscreen.hadesgreysdr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESGREYHDR = "videoscreen.hadesgreyhdr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS = "videoscreen.hadesdisplaycolours";
  // ... and the shape of the screen that its picture falls on, and what its edges hide (windowing/ScreenShape.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESRAISEDBLACK = "videoscreen.hadesraisedblack";
  static constexpr auto SETTING_VIDEOSCREEN_HADESBURNTSUBS = "videoscreen.hadesburntsubs";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSCREENSHAPE = "videoscreen.hadesscreenshape";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSCREENAT = "videoscreen.hadesscreenat";
  static constexpr auto SETTING_VIDEOSCREEN_HADESEDGETOP = "videoscreen.hadesedgetop";
  static constexpr auto SETTING_VIDEOSCREEN_HADESEDGEBOTTOM = "videoscreen.hadesedgebottom";
  static constexpr auto SETTING_VIDEOSCREEN_HADESEDGELEFT = "videoscreen.hadesedgeleft";
  static constexpr auto SETTING_VIDEOSCREEN_HADESEDGERIGHT = "videoscreen.hadesedgeright";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSCREENDV = "videoscreen.hadesscreendv"; // (native Dolby Vision, made smaller)
  static constexpr auto SETTING_VIDEOSCREEN_HADESSCREENADJUST = "videoscreen.hadesscreenadjust"; // (it opens a window)
  // ... and of the film, which a picture profile can give: the shape of the curve, the times of the scenes, the peak of
  // the film, the curve drawn by hand (and the curves that were drawn), and the colour, all of it and by six colours
  static constexpr auto SETTING_VIDEOSCREEN_HADESMAPSTART = "videoscreen.hadesmapstart";
  static constexpr auto SETTING_VIDEOSCREEN_HADESMAPSHOULDER = "videoscreen.hadesmapshoulder";
  static constexpr auto SETTING_VIDEOSCREEN_HADESMAPMIDTONES = "videoscreen.hadesmapmidtones";
  static constexpr auto SETTING_VIDEOSCREEN_HADESMAPSHADOWS = "videoscreen.hadesmapshadows";
  static constexpr auto SETTING_VIDEOSCREEN_HADESMAPCOLOUR = "videoscreen.hadesmapcolour";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSCENERISE = "videoscreen.hadesscenerise";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSCENEFALL = "videoscreen.hadesscenefall";
  static constexpr auto SETTING_VIDEOSCREEN_HADESFILMPEAK = "videoscreen.hadesfilmpeak";
  static constexpr auto SETTING_VIDEOSCREEN_HADESCURVE = "videoscreen.hadescurve";
  static constexpr auto SETTING_VIDEOSCREEN_HADESCURVES = "videoscreen.hadescurves";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATURATION = "videoscreen.hadessaturation";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUE = "videoscreen.hadeshue";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATRED = "videoscreen.hadessatred";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATYELLOW = "videoscreen.hadessatyellow";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATGREEN = "videoscreen.hadessatgreen";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATCYAN = "videoscreen.hadessatcyan";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATBLUE = "videoscreen.hadessatblue";
  static constexpr auto SETTING_VIDEOSCREEN_HADESSATMAGENTA = "videoscreen.hadessatmagenta";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUERED = "videoscreen.hadeshuered";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUEYELLOW = "videoscreen.hadeshueyellow";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUEGREEN = "videoscreen.hadeshuegreen";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUECYAN = "videoscreen.hadeshuecyan";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUEBLUE = "videoscreen.hadeshueblue";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHUEMAGENTA = "videoscreen.hadeshuemagenta";
  //! Hades: the test patterns (an action: the package hades-patterns, /usr/share/hades/patterns)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPATTERNS = "videoscreen.hadespatterns";
  //! Hades: HDR where RGB would be 8 bits: 0 in YCbCr 4:2:0 at 10 bits (the default), 1 in RGB
  //! at 8 bits (the connector property DVBRIDGE_HDR_YCBCR420 of i915 and amdgpu)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR420 = "videoscreen.hadeshdr420";
  //! Dolby Vision that is not sent natively: reconstructed and sent as HDR10 when its base
  //! layer is no picture by itself (profile 5) ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVASHDR10 = "videoscreen.hadesdvashdr10";
  //! ... and also when it has an enhancement layer (profile 7)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVASHDR10FEL = "videoscreen.hadesdvashdr10fel";
  //! Hades: ... and sent as HDR10+, with dynamic metadata measured from the rebuilt picture, where
  //! the display takes HDR10+ (profile 8.1 is rebuilt too then)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVASHDR10PLUS = "videoscreen.hadesdvashdr10plus";
  //! Hades: native Dolby Vision output at all (off: as on a display without it); from the next
  //! video
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVNATIVE = "videoscreen.hadesdvnative";
  //! Hades: the colour format of the output: 0 automatic (what Hades does without the setting),
  //! 1 RGB, 2 YCbCr 4:4:4, 3 YCbCr 4:2:2, 4 YCbCr 4:2:0 (the connector property "color format" of
  //! Linux 7.3, amdgpu); OutputFormat.h
  static constexpr auto SETTING_VIDEOSCREEN_HADESCOLORFORMAT = "videoscreen.hadescolorformat";
  //! Hades: the colour range of RGB while HDR is signalled: 0 the one of SDR (videoscreen.colorrange),
  //! 1 full, 2 limited (CRgbRange::ChoiceNow())
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRRANGE = "videoscreen.hadeshdrrange";
  //! Hades: HDR10, HLG and HDR10+ over the tunnel as YCbCr 4:2:2 at 12 bits where the ordinary
  //! output would send 4:2:0 or RGB at 8 bits (3840x2160 at 50 and 60 Hz over HDMI 2.0):
  //! HDR10Tunnel.h
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10TUNNEL = "videoscreen.hadeshdr10tunnel";
  //! Hades (2.0): ... and in every mode, also where the ordinary output is RGB at 10 bits or more:
  //! HDR10Tunnel.h, Input::everyMode
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10TUNNELALL = "videoscreen.hadeshdr10tunnelall";
  //! Hades (2.0): HDR as RGB at 12 bits from buffers of 16-bit components, on amdgpu:
  //! windowing/gbm/DeepRgb.h
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRRGB12 = "videoscreen.hadeshdrrgb12";
  //! Hades: the depth of the link by the user's choice: 0 automatic, 8, 10 or 12 ("max bpc")
  static constexpr auto SETTING_VIDEOSCREEN_HADESMAXBPC = "videoscreen.hadesmaxbpc";
  //! Hades (2.0): deep colour through a passive DisplayPort adaptor of amdgpu (LinkDepth.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPASSIVEDEEP = "videoscreen.hadespassivedeep";
  //! Hades: native output through the DisplayPort to HDMI converter of a board (i915 and xe): 0
  //! automatic (boards where it was seen working), 1 on, 2 off; from the next video
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVCONVERTER = "videoscreen.hadesdvconverter";
  //! Hades: the test of Dolby Vision through the converter (an action: CWinSystemGbm)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVCONVERTERTEST =
      "videoscreen.hadesdvconvertertest";
  //! Hades (2.0): "Try 48 Hz on this display": windowing/Mode48Trial.h
  static constexpr auto SETTING_VIDEOSCREEN_HADESTRY48HZ = "videoscreen.hadestry48hz";
  //! Hades: the kernel options of the boot menus (windowing/gbm/drm/BootOption.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRGMP = "videoscreen.hadeshdrgmp";
  //! Hades: ... and the displays that its questions were answered for (never shown)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRGMPASKED = "videoscreen.hadeshdrgmpasked";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVDCE = "videoscreen.hadesdvdce";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESPCONAUDIO = "audiooutput.hadespconaudio";
  //! Hades: native output as Dolby Vision Low-Latency where the display offers no other (its game
  //! mode), mapped to the display by Hades; from the next video
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLOWLATENCY = "videoscreen.hadesdvlowlatency";
  //! Hades: Low-Latency also where the display takes Dolby Vision Standard, and its target set by hand
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLALWAYS = "videoscreen.hadesdvllalways";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLMANUAL = "videoscreen.hadesdvllmanual";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLPEAK = "videoscreen.hadesdvllpeak";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLGAMUT = "videoscreen.hadesdvllgamut";
  //! Hades: ... and its black, cd/m2 (0: the black of the source kept)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLBLACK = "videoscreen.hadesdvllblack";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLBLACKEDID = "videoscreen.hadesdvllblackedid";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLLCURVE = "videoscreen.hadesdvllcurve";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVEXPAND = "videoscreen.hadesdvexpand";
  //! Hades: the display that Dolby Vision mapped to SDR is made for (Reference, Bright room,
  //! Projector)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSDRTARGET = "videoscreen.hadesdvsdrtarget";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSDRWHITE = "videoscreen.hadesdvsdrwhite";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSDRGAMMA = "videoscreen.hadesdvsdrgamma";
  //! Hades: the curve of Dolby Vision mapped to SDR (dvbridge_sdr_curve_of_setting(): 3 automatic, the
  //! default, by the display's white and gamma; 1 BT.2390; 2 BT.2390 with libplacebo's knee; 0
  //! libplacebo's spline; 4 SMPTE ST 2094-10; 5 the spline with the shadows of BT.2390)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSDRCURVE = "videoscreen.hadesdvsdrcurve";
  //! Hades: the peak that the content mapping v4.0 is decided against, set by hand (cd/m2)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVCM40MANUAL = "videoscreen.hadesdvcm40manual";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVCM40PEAK = "videoscreen.hadesdvcm40peak";
  //! Hades: native output with the older signalling, the HDMI 1.4b vendor InfoFrame, where the
  //! display asks for it (TVs of 2016); off by default, from the next video
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVHDMI14B = "videoscreen.hadesdvhdmi14b";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDV1080 = "videoscreen.hadesdv1080";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVPROFILE20 = "videoscreen.hadesdvprofile20";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVTRYDISPLAY = "videoscreen.hadesdvtrydisplay";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVMENUS = "videoscreen.hadesdvmenus";
  //! Hades: the Dolby Vision signals that the user kept the menus in, and those that they did not
  //! (CDVMenusKeep; never shown)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVMENUSKEPT = "videoscreen.hadesdvmenuskept";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSDRVIDEO = "videoscreen.hadesdvsdrvideo";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSDREXPAND = "videoscreen.hadesdvsdrexpand";
  //! Hades: a short notice with the mode a video plays in, when it has started; off by default
  //! Hades: Kodi's own player information (DialogPlayerProcessInfoKodi.xml) in place of the pages of
  //! Hades (CGUIDialogPlayerProcessInfo::AllocResources())
  static constexpr auto SETTING_VIDEOSCREEN_HADESKODIPLAYERINFO = "videoscreen.hadeskodiplayerinfo";
  // Hades: the badges of a video that starts (dialogs/GUIDialogHadesBadges.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESSTARTBADGES = "videoscreen.hadesstartbadges";
  // Hades: the line of the player information that stays over a video: 0 off, else its corner
  // (utils/MiniInfo.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESMINILINE = "videoscreen.hadesminiline";
  // Hades: the video analyser (dialogs/GUIDialogHadesScopes.h): its corner where it is small, its scale (0: as the
  // scene, 1: always the whole of it), and how it was when it was closed ("view,size,paint")
  static constexpr auto SETTING_VIDEOPLAYER_HADESSCOPESCORNER = "videoplayer.hadesscopescorner";
  static constexpr auto SETTING_VIDEOPLAYER_HADESSCOPESSCALE = "videoplayer.hadesscopesscale";
  static constexpr auto SETTING_VIDEOPLAYER_HADESSCOPESLAST = "videoplayer.hadesscopeslast";
  // Hades: in a skin without the pages of Hades, they open first, and the skin's own with the
  // second press (CGUIDialogPlayerProcessInfo::Open_Internal())
  static constexpr auto SETTING_VIDEOSCREEN_HADESPLAYERINFOFIRST =
      "videoscreen.hadesplayerinfofirst";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPLAYBACKMODE = "videoscreen.hadesplaybackmode";
  //! Hades: native Dolby Vision is sent without the trims of its metadata (levels 2 and 8, and
  //! 10, the targets of level 8), for displays that map it better without them (some
  //! projectors); from the next video (CDVEngineSettings::trims). On, it also keeps the trims out
  //! of the trim pass where Hades maps the picture (SETTING_VIDEOSCREEN_HADESDVTRIMPASSHDR,
  //! SETTING_VIDEOSCREEN_HADESDVTRIMPASS)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVNOTRIMS = "videoscreen.hadesdvnotrims";
  //! Hades: the trim pass (level 2 or 8) where Hades maps Dolby Vision to an HDR display itself
  //! (HDR10 adapted to it, Low-Latency); on by default (DVBRIDGE_TRIM_PASS_HDR_DEFAULT says why),
  //! nothing where SETTING_VIDEOSCREEN_HADESDVNOTRIMS is on; from the next video
  //! (dvbridge_hdr10_mapping_set_trims())
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVTRIMPASSHDR = "videoscreen.hadesdvtrimpasshdr";
  //! Hades: ... and where it maps it to SDR; off by default (DVBRIDGE_TRIM_PASS_SDR_DEFAULT). Before
  //! LibreELEC Hades 2.0 it was for every output that Hades maps: a value set then stays, for SDR
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVTRIMPASS = "videoscreen.hadesdvtrimpass";
  //! Hades: the content mapping v4.0 of native output (DVBRIDGE_CM40_*: 0 as in the video, 1 added where
  //! there is none, 2 automatic, 3 version 2.9 only)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVCM40 = "videoscreen.hadesdvcm40";
  //! Hades: "Play HDR10+ videos as Dolby Vision": an HDR10+ video is sent as native Dolby Vision, with
  //! metadata made from its HDR10+ metadata (DVBRIDGE::Hdr10PlusAsDolbyVision(), DVBRIDGE::Hdr10PlusMode):
  //! 0 off, the default; 1 where the display takes Dolby Vision and not HDR10+; 2 always, also where
  //! it takes HDR10+
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVFROMHDR10PLUSMODE =
      "videoscreen.hadesdvfromhdr10plusmode";
  //! Hades: the boolean that it took over (on was "where the display has no HDR10+"), kept hidden for
  //! earlier builds
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVFROMHDR10PLUS = "videoscreen.hadesdvfromhdr10plus";
  //! Hades: which of its own metadata a video with both Dolby Vision and HDR10+ is sent with
  //! (DVBRIDGE::DualHdr)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDUALHDR = "videoscreen.hadesdualhdr";
  //! Hades: an HDR10 video (without HDR10+ or Dolby Vision) is sent as native Dolby Vision, with
  //! metadata that Hades measures from the picture as it plays (DVBRIDGE::Hdr10AsDolbyVision())
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVFROMHDR10 = "videoscreen.hadesdvfromhdr10";
  //! Hades: an HLG video is sent as native Dolby Vision, converted to PQ with metadata that Hades
  //! measures from the picture as it plays (DVBRIDGE::HlgAsDolbyVision()): 0 automatic (only where
  //! the output cannot send HLG, the default), 1 on, 2 off (DVBRIDGE::HlgMode)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHLGASDV = "videoscreen.hadeshlgasdv";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDRASSDR = "videoscreen.hadeshdrassdr";
  //! Hades: Dolby Vision sent as HDR10 is mapped to the display (0: no, as mastered; 1: to the
  //! peak and gamut below), for displays that map HDR10 poorly (dvbridge_hdr10_mapping)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVHDR10MAP = "videoscreen.hadesdvhdr10map";
  //! ... the peak of the display, in cd/m2
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVHDR10PEAK = "videoscreen.hadesdvhdr10peak";
  //! ... its gamut (0: BT.2020, 1: DCI-P3 with D65 white, 2: BT.709)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVHDR10GAMUT = "videoscreen.hadesdvhdr10gamut";
  //! ... the curve (dvbridge_hdr10_curve_of_setting(): 3 automatic, the default; 4 SMPTE ST 2094-10 for
  //! Dolby Vision; 1 the BT.2390 EETF; 2 BT.2390 with libplacebo's knee; 0 libplacebo's spline)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVHDR10CURVE = "videoscreen.hadesdvhdr10curve";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVHDR10BLACK = "videoscreen.hadesdvhdr10black";
  //! Not shown: the boolean that videoscreen.hadesdvaheadmode took over, kept for earlier builds
  //! (on for every mode but "never"; see CDVEngineSettings::Migrate())
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVAHEAD = "videoscreen.hadesdvahead";
  //! Not shown: which way of drawing a Dolby Vision frame is the faster one, as found with each
  //! GPU, driver and build (see CDVPathMemory). Emptied, it is found again.
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVPATH = "videoscreen.hadesdvpath";
  //! Not shown: how many refresh periods later than Kodi's display latency says the frames are
  //! chosen, as measured with each GPU, driver and build, display mode and way of presenting (see
  //! CLatencyMemory). Emptied, it is measured again.
  static constexpr auto SETTING_VIDEOSCREEN_HADESLATENCY = "videoscreen.hadeslatency";
  //! Not shown: the boolean that videoscreen.hadesdvstepmode took over, kept for earlier builds
  //! (on for every mode but "never")
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSTEPDOWN = "videoscreen.hadesdvstepdown";
  //! Hades, the engine of native Dolby Vision output (expert settings, see CDVEngineSettings):
  //! the way a frame without GUI elements is drawn (0: measured, 1: directly, 2: composed) ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVPATHMODE = "videoscreen.hadesdvpathmode";
  //! ... frames presented a frame ahead (0: where needed, see CDVAhead; 1: always; 2: never) ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVAHEADMODE = "videoscreen.hadesdvaheadmode";
  //! ... the fidelity step-down (0: where the GPU cannot keep up, see CDVStepDown; 1: never;
  //! 2 to 4: level 1 to 3 for every frame) ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSTEPMODE = "videoscreen.hadesdvstepmode";
  //! ... the composition (0: as ETSI GS CCM 001 composes; 1: libplacebo's own reshaping) ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVCOMPOSER = "videoscreen.hadesdvcomposer";
  //! ... how the signal is sent (2, the default: the composer's picture as it is, ETSI GS CCM 001
  //! clause 6; 0: in IPT-PQ-c2, as licensed players are reported to send it; 1: reconstructed and
  //! converted to BT.2020) ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVTRANSPORT = "videoscreen.hadesdvtransport";
  //! ... the form of the metadata, to compare on a display with what licensed players send: the level
  //! 5 block (0 Hades' own, the default; 3 the same without one made where the video has none; 1 as
  //! the video has it; 2 none), the blocks in the order of their level (off by default), level 254
  //! with version 0, a neutral level 3 for content mapping v2.9, and BT.2020 in the AVI InfoFrame of
  //! the tunnel ...
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVL5FORM = "videoscreen.hadesdvl5form";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVLEVELORDER = "videoscreen.hadesdvlevelorder";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVL254ZERO = "videoscreen.hadesdvl254zero";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVL3NEUTRAL = "videoscreen.hadesdvl3neutral";
  //! Hades: the black adjustment of standard (TV-led) Dolby Vision output (dvbridge_metadata.h, black_step)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVBLACKSTEP = "videoscreen.hadesdvblackstep";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVBLACKLIFT = "videoscreen.hadesdvblacklift";
  //! Hades: brighter than mastered in standard (TV-led) Dolby Vision output (dvbridge_metadata.h, brighter)
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVBRIGHTER = "videoscreen.hadesdvbrighter";
  //! Hades: where brighter than mastered starts and how much of its rise it gives, for the three settings that take a
  //! scene up on its curve (dvbridge_gl_pack.h, dvbridge_brighter_curve_shaped())
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVBRIGHTERSTART = "videoscreen.hadesdvbrighterstart";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVBRIGHTERAMOUNT = "videoscreen.hadesdvbrighteramount";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVAVIBT2020 = "videoscreen.hadesdvavibt2020";
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVGAMUTFINE = "videoscreen.hadesdvgamutfine";
  //! ... and whether a picture on the screen is kept there instead of being drawn again
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVKEEPREPEATS = "videoscreen.hadesdvkeeprepeats";
  //! Not shown: the fidelity step-down levels found for the picture formats with each GPU, driver
  //! and build (see CDVStepDown::Known()). Emptied, they are found again.
  static constexpr auto SETTING_VIDEOSCREEN_HADESDVSTEP = "videoscreen.hadesdvstep";
  //! Hades: stereoscopic 3D over HDMI. While the eyes are drawn one above the other or side by
  //! side, the display is given the mode that says so, or is told by the vendor InfoFrame
  //! (0: never, 1: where the display and the driver have it). See DRMStereo.h.
  static constexpr auto SETTING_VIDEOSCREEN_HADES3DOUTPUT = "videoscreen.hades3doutput";
  //! Hades: the displays that stay at the lines that they take in 3D (windowing/gbm/StereoLines.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADES3DLINES = "videoscreen.hades3dlines";
  // Hades: side by side on a display that shows two pictures, AR glasses in 3D (CStereoscopicsManager)
  static constexpr auto SETTING_VIDEOSCREEN_HADESTWOPICTURES = "videoscreen.hadestwopictures";
  // Hades: how a 3D video goes out: Automatic, HDR, SDR in BT.2020, SDR in BT.709 (KODI::UTILS::STEREO3D)
  static constexpr auto SETTING_VIDEOSCREEN_HADES3DCOLOUR = "videoscreen.hades3dcolour";
  //! Hades: HDMI VRR left to the driver (true, the default) or left off in every mode set that
  //! Kodi makes (false), where nvidia-drm has NV_HDMI_VRR_OFF (windowing/gbm/HdmiVrrOff.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDMIVRR = "videoscreen.hadeshdmivrr";
  //! Hades: the content type of the AVI InfoFrame (windowing/gbm/ContentType.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESCONTENTTYPE = "videoscreen.hadescontenttype";
  //! Hades: a video at its own rate with VRR in the mode of the menus (windowing/gbm/VrrVideo.h,
  //! VRR_VIDEO::Mode): 0 off, the default; 1 where the display has no mode at the video's rate;
  //! 2 always
  static constexpr auto SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE = "videoscreen.hadesvrrvideomode";
  static constexpr auto SETTING_VIDEOSCREEN_HADESAMDHDR10PLUSVRR = "videoscreen.hadesamdhdr10plusvrr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESHDR10PLUSDP = "videoscreen.hadeshdr10plusdp";
  //! Hades: the boolean that it took over (on was "always"), kept hidden for earlier builds
  static constexpr auto SETTING_VIDEOSCREEN_HADESVRRVIDEO = "videoscreen.hadesvrrvideo";
  //! Hades: network control of a home-cinema projector (network/ProjectorControl.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTOR = "videoscreen.hadesprojector";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS =
      "videoscreen.hadesprojectoraddress";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORPASSWORD =
      "videoscreen.hadesprojectorpassword";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORCONFIRMED =
      "videoscreen.hadesprojectorconfirmed";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORTEST = "videoscreen.hadesprojectortest";
  static constexpr auto SETTING_VIDEOSCREEN_HADESRESET = "videoscreen.hadesreset";
  // Hades: the projector's own controls, what else goes with each kind of film, and the projector with the PC
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORCONTROLS =
      "videoscreen.hadesprojectorcontrols";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORKINDS =
      "videoscreen.hadesprojectorkinds";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORPOWERON =
      "videoscreen.hadesprojectorpoweron";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORPOWEROFF =
      "videoscreen.hadesprojectorpoweroff";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORHOURS =
      "videoscreen.hadesprojectorhours";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORHOURSLIMIT =
      "videoscreen.hadesprojectorhourslimit";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENS = "videoscreen.hadesprojectorlens";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSNARROW =
      "videoscreen.hadesprojectorlensnarrow";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDEFROM =
      "videoscreen.hadesprojectorlenswidefrom";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDE =
      "videoscreen.hadesprojectorlenswide";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDEST =
      "videoscreen.hadesprojectorlenswidest";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDESTFROM =
      "videoscreen.hadesprojectorlenswidestfrom";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSHOLD =
      "videoscreen.hadesprojectorlenshold";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORLENSSTOP =
      "videoscreen.hadesprojectorlensstop";
  //! Hades: the anamorphic mode of a JVC for each class of shape (-1: left as it is; 0 off, 1 to 4
  //! A to D)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORANAMORPHICNARROW =
      "videoscreen.hadesprojectoranamorphicnarrow";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORANAMORPHICWIDE =
      "videoscreen.hadesprojectoranamorphicwide";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORANAMORPHICWIDEST =
      "videoscreen.hadesprojectoranamorphicwidest";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODESDR =
      "videoscreen.hadesprojectormodesdr";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODEHDR10 =
      "videoscreen.hadesprojectormodehdr10";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODEHLG =
      "videoscreen.hadesprojectormodehlg";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODEDV =
      "videoscreen.hadesprojectormodedv";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODE3D =
      "videoscreen.hadesprojectormode3d";
  //! Hades: a projector switched to 3D where it is told nothing of it (network/ProjectorStereo.h)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORSTEREO = "videoscreen.hadesprojectorstereo";
  //! Hades: the picture modes of the menus and of SDR in BT.2020 and DCI-P3 (-2: that of SDR video)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODEMENUS =
      "videoscreen.hadesprojectormodemenus";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODESDR2020 =
      "videoscreen.hadesprojectormodesdr2020";
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTORMODESDRP3 =
      "videoscreen.hadesprojectormodesdrp3";
  //! Hades: the player controls inside a scope picture (PROJECTOR::OsdSafe: 0 off, 1 while the
  //! projector shows one, the default, 2 always while a video plays)
  static constexpr auto SETTING_VIDEOSCREEN_HADESPROJECTOROSD = "videoscreen.hadesprojectorosd";
  static constexpr auto SETTING_VIDEOSCREEN_DITHER = "videoscreen.dither";
  static constexpr auto SETTING_VIDEOSCREEN_DITHERDEPTH = "videoscreen.ditherdepth";
  static constexpr auto SETTING_AUDIOOUTPUT_AUDIODEVICE = "audiooutput.audiodevice";
  static constexpr auto SETTING_AUDIOOUTPUT_CHANNELS = "audiooutput.channels";
  static constexpr auto SETTING_AUDIOOUTPUT_CONFIG = "audiooutput.config";
  static constexpr auto SETTING_AUDIOOUTPUT_SAMPLERATE = "audiooutput.samplerate";
  static constexpr auto SETTING_AUDIOOUTPUT_STEREOUPMIX = "audiooutput.stereoupmix";
  static constexpr auto SETTING_AUDIOOUTPUT_MAINTAINORIGINALVOLUME =
      "audiooutput.maintainoriginalvolume";
  static constexpr auto SETTING_AUDIOOUTPUT_PROCESSQUALITY = "audiooutput.processquality";
  static constexpr auto SETTING_AUDIOOUTPUT_ATEMPOTHRESHOLD = "audiooutput.atempothreshold";
  static constexpr auto SETTING_AUDIOOUTPUT_STREAMSILENCE = "audiooutput.streamsilence";
  static constexpr auto SETTING_AUDIOOUTPUT_STREAMNOISE = "audiooutput.streamnoise";
  static constexpr auto SETTING_AUDIOOUTPUT_MIXSUBLEVEL = "audiooutput.mixsublevel";
  static constexpr auto SETTING_AUDIOOUTPUT_GUISOUNDMODE = "audiooutput.guisoundmode";
  static constexpr auto SETTING_AUDIOOUTPUT_GUISOUNDVOLUME = "audiooutput.guisoundvolume";
  static constexpr auto SETTING_AUDIOOUTPUT_PASSTHROUGH = "audiooutput.passthrough";
  static constexpr auto SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE = "audiooutput.passthroughdevice";
  //! Hades: what was put in the two device settings without the user (the output of the display
  //! that Kodi uses), empty once the user chose (ActiveAE::INTERNAL::ChosenByUser())
  static constexpr auto SETTING_AUDIOOUTPUT_HADESAUTODEVICE = "audiooutput.hadesautodevice";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE =
      "audiooutput.hadesautopassthroughdevice";
  //! Hades: the display that each device setting was chosen with
  //! (ActiveAE::INTERNAL::RememberedDisplay), and whether the display of the audio output is kept
  //! lit for its sound when it is not the display in use
  //! (ActiveAE::INTERNAL::OutputForDisplayInUse(), KEEP_OUTPUTS::OutputsForSound())
  static constexpr auto SETTING_AUDIOOUTPUT_HADESDEVICEDISPLAY = "audiooutput.hadesdevicedisplay";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESPASSTHROUGHDISPLAY =
      "audiooutput.hadespassthroughdisplay";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESLIGHTFORSOUND = "audiooutput.hadeslightforsound";
  static constexpr auto SETTING_AUDIOOUTPUT_AC3PASSTHROUGH = "audiooutput.ac3passthrough";
  static constexpr auto SETTING_AUDIOOUTPUT_AC3TRANSCODE = "audiooutput.ac3transcode";
  static constexpr auto SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH = "audiooutput.eac3passthrough";
  static constexpr auto SETTING_AUDIOOUTPUT_DTSPASSTHROUGH = "audiooutput.dtspassthrough";
  static constexpr auto SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH = "audiooutput.truehdpassthrough";
  static constexpr auto SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH = "audiooutput.dtshdpassthrough";
  static constexpr auto SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK = "audiooutput.dtshdcorefallback";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESLIVEPASSTHROUGH =
      "audiooutput.hadeslivepassthrough";
  // Hades: the dialogue normalisation of passed-through AC-3, E-AC-3 and DTS sent as 0 dB
  // (cores/AudioEngine/Utils/DialnormOverride.h)
  static constexpr auto SETTING_AUDIOOUTPUT_HADESDIALNORM = "audiooutput.hadesdialnorm";
  //! Hades: AC-3, E-AC-3 and DTS passed through placed at their start without muting packets
  static constexpr auto SETTING_AUDIOOUTPUT_HADESPLACESTART = "audiooutput.hadesplacestart";
  //! Hades: pause bursts, not zeros, before the first frame of passthrough on an output just opened
  static constexpr auto SETTING_AUDIOOUTPUT_HADESWAKERECEIVER = "audiooutput.hadeswakereceiver";
  // Hades: the dynamic range compression of decoded AC-3 and E-AC-3, in percent (FFmpeg's drc_scale)
  static constexpr auto SETTING_AUDIOOUTPUT_HADESDRC = "audiooutput.hadesdrc";
  // Hades: the centre level of a downmix, in dB in steps of 0.5, and whether it takes the track's
  // (cores/AudioEngine/Utils/DownmixLevels.h)
  static constexpr auto SETTING_AUDIOOUTPUT_HADESCENTRELEVEL = "audiooutput.hadescentrelevel";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESDOWNMIXLEVELS = "audiooutput.hadesdownmixlevels";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESPCMLIMIT = "audiooutput.hadespcmlimit";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESPCMDIVIDE = "audiooutput.hadespcmdivide";
  //! Hades: multichannel PCM to one output whatever its display declares, and the output it is kept
  //! for (ActiveAE::INTERNAL::BeyondEldOutput; cores/AudioEngine/Utils/AEChannelsBeyondEld.h)
  static constexpr auto SETTING_AUDIOOUTPUT_HADESBEYONDELD = "audiooutput.hadesbeyondeld";
  // Hades: the sound delayed by the video latency that the display declares, where it plays on
  // another output (KODI::UTILS::ChooseLipSync())
  static constexpr auto SETTING_AUDIOOUTPUT_HADESLIPSYNC = "audiooutput.hadeslipsync";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESBEYONDELDOUTPUT =
      "audiooutput.hadesbeyondeldoutput";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESGPUHOLD = "audiooutput.hadesgpuhold";
  static constexpr auto SETTING_AUDIOOUTPUT_HADESSURROUNDTODOLBY =
      "audiooutput.hadessurroundtodolby";
  static constexpr auto SETTING_AUDIOOUTPUT_VOLUMESTEPS = "audiooutput.volumesteps";
  static constexpr auto SETTING_AUDIOOUTPUT_LOWLATENCY = "audiooutput.lowlatency";
  static constexpr auto SETTING_INPUT_PERIPHERALS = "input.peripherals";
  static constexpr auto SETTING_INPUT_PERIPHERALLIBRARIES = "input.peripherallibraries";
  static constexpr auto SETTING_INPUT_ENABLEMOUSE = "input.enablemouse";
  static constexpr auto SETTING_INPUT_ASKNEWCONTROLLERS = "input.asknewcontrollers";
  static constexpr auto SETTING_INPUT_CONTROLLERCONFIG = "input.controllerconfig";
  static constexpr auto SETTING_INPUT_RUMBLENOTIFY = "input.rumblenotify";
  static constexpr auto SETTING_INPUT_TESTRUMBLE = "input.testrumble";
  static constexpr auto SETTING_INPUT_CONTROLLERPOWEROFF = "input.controllerpoweroff";
  static constexpr auto SETTING_INPUT_SIRIREMOTEIDLETIMERENABLED = "input.siriremoteidletimerenabled";
  static constexpr auto SETTING_INPUT_SIRIREMOTEIDLETIME = "input.siriremoteidletime";
  static constexpr auto SETTING_INPUT_SIRIREMOTEHORIZONTALSENSITIVITY =
      "input.siriremotehorizontalsensitivity";
  static constexpr auto SETTING_INPUT_SIRIREMOTEVERTICALSENSITIVITY =
      "input.siriremoteverticalsensitivity";
  static constexpr auto SETTING_INPUT_TVOSUSEKODIKEYBOARD = "input.tvosusekodikeyboard";
  static constexpr auto SETTING_NETWORK_USEHTTPPROXY = "network.usehttpproxy";
  static constexpr auto SETTING_NETWORK_HTTPPROXYTYPE = "network.httpproxytype";
  static constexpr auto SETTING_NETWORK_HTTPPROXYSERVER = "network.httpproxyserver";
  static constexpr auto SETTING_NETWORK_HTTPPROXYPORT = "network.httpproxyport";
  static constexpr auto SETTING_NETWORK_HTTPPROXYUSERNAME = "network.httpproxyusername";
  static constexpr auto SETTING_NETWORK_HTTPPROXYPASSWORD = "network.httpproxypassword";
  static constexpr auto SETTING_NETWORK_BANDWIDTH = "network.bandwidth";
  static constexpr auto SETTING_NETWORK_HADESADDONLOOKUP = "network.hadesaddonlookup";
  static constexpr auto SETTING_NETWORK_HADESMINIMALUSERAGENT = "network.hadesminimaluseragent";
  static constexpr auto SETTING_POWERMANAGEMENT_DISPLAYSOFF = "powermanagement.displaysoff";
  static constexpr auto SETTING_POWERMANAGEMENT_SHUTDOWNTIME = "powermanagement.shutdowntime";
  static constexpr auto SETTING_POWERMANAGEMENT_SHUTDOWNSTATE = "powermanagement.shutdownstate";
  static constexpr auto SETTING_POWERMANAGEMENT_WAKEONACCESS = "powermanagement.wakeonaccess";
  static constexpr auto SETTING_POWERMANAGEMENT_WAITFORNETWORK = "powermanagement.waitfornetwork";
  static constexpr auto SETTING_POWERMANAGEMENT_RESTARTPLAYER = "powermanagement.restartplayer";
  static constexpr auto SETTING_POWERMANAGEMENT_HADESASKSYSTEM = "powermanagement.hadesasksystem";
  static constexpr auto SETTING_DEBUG_SHOWLOGINFO = "debug.showloginfo";
  static constexpr auto SETTING_DEBUG_EXTRALOGGING = "debug.extralogging";
  static constexpr auto SETTING_DEBUG_SETEXTRALOGLEVEL = "debug.setextraloglevel";
  static constexpr auto SETTING_DEBUG_SCREENSHOTPATH = "debug.screenshotpath";
  static constexpr auto SETTING_DEBUG_SHARE_LOG = "debug.sharelog";
  static constexpr auto SETTING_EVENTLOG_ENABLED = "eventlog.enabled";
  static constexpr auto SETTING_EVENTLOG_ENABLED_NOTIFICATIONS = "eventlog.enablednotifications";
  static constexpr auto SETTING_EVENTLOG_SHOW = "eventlog.show";
  static constexpr auto SETTING_MASTERLOCK_LOCKCODE = "masterlock.lockcode";
  static constexpr auto SETTING_MASTERLOCK_STARTUPLOCK = "masterlock.startuplock";
  static constexpr auto SETTING_MASTERLOCK_MAXRETRIES = "masterlock.maxretries";
  static constexpr auto SETTING_CACHE_HARDDISK = "cache.harddisk";
  static constexpr auto SETTING_CACHEVIDEO_DVDROM = "cachevideo.dvdrom";
  static constexpr auto SETTING_CACHEVIDEO_LAN = "cachevideo.lan";
  static constexpr auto SETTING_CACHEVIDEO_INTERNET = "cachevideo.internet";
  static constexpr auto SETTING_CACHEAUDIO_DVDROM = "cacheaudio.dvdrom";
  static constexpr auto SETTING_CACHEAUDIO_LAN = "cacheaudio.lan";
  static constexpr auto SETTING_CACHEAUDIO_INTERNET = "cacheaudio.internet";
  static constexpr auto SETTING_CACHEDVD_DVDROM = "cachedvd.dvdrom";
  static constexpr auto SETTING_CACHEDVD_LAN = "cachedvd.lan";
  static constexpr auto SETTING_CACHEUNKNOWN_INTERNET = "cacheunknown.internet";
  static constexpr auto SETTING_SYSTEM_PLAYLISTSPATH = "system.playlistspath";
  static constexpr auto SETTING_ADDONS_AUTOUPDATES = "general.addonupdates";
  static constexpr auto SETTING_ADDONS_NOTIFICATIONS = "general.addonnotifications";
  static constexpr auto SETTING_ADDONS_SHOW_RUNNING = "addons.showrunning";
  static constexpr auto SETTING_ADDONS_ALLOW_UNKNOWN_SOURCES = "addons.unknownsources";
  static constexpr auto SETTING_ADDONS_UPDATEMODE = "addons.updatemode";
  static constexpr auto SETTING_ADDONS_MANAGE_DEPENDENCIES = "addons.managedependencies";
  static constexpr auto SETTING_ADDONS_REMOVE_ORPHANED_DEPENDENCIES =
      "addons.removeorphaneddependencies";
  static constexpr auto SETTING_GENERAL_ADDONFOREIGNFILTER = "general.addonforeignfilter";
  static constexpr auto SETTING_GENERAL_ADDONBROKENFILTER = "general.addonbrokenfilter";
  static constexpr auto SETTING_SOURCE_VIDEOS = "source.videos";
  static constexpr auto SETTING_SOURCE_MUSIC = "source.music";
  static constexpr auto SETTING_SOURCE_PICTURES = "source.pictures";
  static constexpr auto SETTING_FILECACHE_BUFFERMODE = "filecache.buffermode";
  static constexpr auto SETTING_FILECACHE_MEMORYSIZE = "filecache.memorysize"; // in MBytes
  static constexpr auto SETTING_FILECACHE_READFACTOR = "filecache.readfactor"; // as integer (x100)
  static constexpr auto SETTING_FILECACHE_CHUNKSIZE = "filecache.chunksize"; // in Bytes

  // values for SETTING_VIDEOLIBRARY_SHOWUNWATCHEDPLOTS
  static const int VIDEOLIBRARY_PLOTS_SHOW_UNWATCHED_MOVIES = 0;
  static const int VIDEOLIBRARY_PLOTS_SHOW_UNWATCHED_TVSHOWEPISODES = 1;
  static const int VIDEOLIBRARY_THUMB_SHOW_UNWATCHED_EPISODE = 2;
  // values for SETTING_VIDEOLIBRARY_LANGUAGEDETAILS
  // Which audio stream the language, codec and channel count shown against an item describe
  static const int VIDEOLIBRARY_LANGUAGE_DETAILS_PLAYER = 0; // the stream that will be played
  static const int VIDEOLIBRARY_LANGUAGE_DETAILS_DEFAULT = 1; // the media default stream
  static const int VIDEOLIBRARY_LANGUAGE_DETAILS_BEST = 2; // the technically best stream
  // values for SETTING_VIDEOLIBRARY_ARTWORK_LEVEL
  static const int VIDEOLIBRARY_ARTWORK_LEVEL_ALL = 0;
  static const int VIDEOLIBRARY_ARTWORK_LEVEL_BASIC = 1;
  static const int VIDEOLIBRARY_ARTWORK_LEVEL_CUSTOM = 2;
  static const int VIDEOLIBRARY_ARTWORK_LEVEL_NONE = 3;

  // values for SETTING_MUSICLIBRARY_ARTWORKLEVEL
  static const int MUSICLIBRARY_ARTWORK_LEVEL_ALL = 0;
  static const int MUSICLIBRARY_ARTWORK_LEVEL_BASIC = 1;
  static const int MUSICLIBRARY_ARTWORK_LEVEL_CUSTOM = 2;
  static const int MUSICLIBRARY_ARTWORK_LEVEL_NONE = 3;

  // values for SETTING_VIDEOPLAYER_AUTOPLAYNEXTITEM
  static constexpr int SETTING_AUTOPLAYNEXT_MUSICVIDEOS = 0;
  static constexpr int SETTING_AUTOPLAYNEXT_TVSHOWS = 1;
  static constexpr int SETTING_AUTOPLAYNEXT_EPISODES = 2;
  static constexpr int SETTING_AUTOPLAYNEXT_MOVIES = 3;
  static constexpr int SETTING_AUTOPLAYNEXT_UNCATEGORIZED = 4;

  //! Hades: the values of SETTING_SUBTITLES_HADESSTEREODEPTH
  static constexpr int HADES_STEREO_DEPTH_AUTOMATIC = 0;
  static constexpr int HADES_STEREO_DEPTH_FIXED = 1;

  // values for SETTING_VIDEOPLAYER_ALLOWEDHDRFORMATS
  static const int VIDEOPLAYER_ALLOWED_HDR_TYPE_DOLBY_VISION = 0;
  static const int VIDEOPLAYER_ALLOWED_HDR_TYPE_HDR10PLUS = 1;

  /*!
   \brief Creates a new settings wrapper around a new settings manager.

   For access to the "global" settings wrapper the static GetInstance() method should
   be used.
   */
  CSettings() = default;
  ~CSettings() override = default;

  // specialization of CSettingsBase
  bool Initialize() override;

  /*!
   \brief Registers the given ISubSettings implementation.

   \param subSettings ISubSettings implementation
   */
  void RegisterSubSettings(ISubSettings* subSettings);
  /*!
   \brief Unregisters the given ISubSettings implementation.

   \param subSettings ISubSettings implementation
   */
  void UnregisterSubSettings(ISubSettings* subSettings);

  // implementations of CSettingsBase
  bool Load() override;
  bool Save() override;

  /*!
   \brief Loads setting values from the given (XML) file.

   \param file Path to an XML file containing setting values
   \return True if the setting values were successfully loaded, false otherwise
   */
  bool Load(const std::string &file);
  /*!
  \brief Loads setting values from the given XML element.

  \param root XML element containing setting values
  \return True if the setting values were successfully loaded, false otherwise
  */
  bool Load(const TiXmlElement* root);
  /*!
   \brief Loads setting values from the given XML element.

   \param root XML element containing setting values
   \param hide Whether to hide the loaded settings or not
   \return True if the setting values were successfully loaded, false otherwise
   */
  bool LoadHidden(const TiXmlElement *root) { return CSettingsBase::LoadHiddenValuesFromXml(root); }

  /*!
   \brief Saves the setting values to the given (XML) file.

   \param file Path to an XML file
   \return True if the setting values were successfully saved, false otherwise
   */
  bool Save(const std::string& file) const;
  /*!
   \brief Saves the setting values to the given XML node.

   \param root XML node
   \return True if the setting values were successfully saved, false otherwise
   */
  bool Save(TiXmlNode* root) const override;

  /*!
   \brief Loads the setting being represented by the given XML node with the
   given identifier.

   \param node XML node representing the setting to load
   \param settingId Setting identifier
   \return True if the setting was successfully loaded from the given XML node, false otherwise
   */
  bool LoadSetting(const TiXmlNode* node, const std::string& settingId) const;

  // overwrite (not override) from CSettingsBase
  bool GetBool(const std::string& id) const;

  /*!
   \brief Clears the complete settings.

   This removes all initialized settings, groups, categories and sections and
   returns to the uninitialized state. Any registered callbacks or
   implementations stay registered.
   */
  void Clear() override;

protected:
  // specializations of CSettingsBase
  void InitializeSettingTypes() override;
  void InitializeControls() override;
  void InitializeOptionFillers() override;
  void UninitializeOptionFillers() override;
  void InitializeConditions() override;
  void UninitializeConditions() override;
  void InitializeDefaults() override;
  void InitializeISettingsHandlers() override;
  void UninitializeISettingsHandlers() override;
  void InitializeISubSettings() override;
  void UninitializeISubSettings() override;
  void InitializeISettingCallbacks() override;
  void UninitializeISettingCallbacks() override;

  // implementation of CSettingsBase
  bool InitializeDefinitions() override;

private:
  CSettings(const CSettings&) = delete;
  CSettings const& operator=(CSettings const&) = delete;

  bool Load(const TiXmlElement* root, bool& updated);

  // implementation of ISubSettings
  bool Load(const TiXmlNode* settings) override;

  bool Initialize(const std::string &file);
  bool Reset();

  std::set<ISubSettings*> m_subSettings;
};
