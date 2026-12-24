/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Orders.h"
#include "guilib/WindowIDs.h"

#include <algorithm>
#include <array>
#include <span>

//! Hades: which windows of Kodi a phone may move about in, by what it is allowed (Orders.h). The list is of what is
//! allowed: a window that is not in it, a new one among them, needs Level::ADMINISTER, and a host test fails until it is
//! classified. The windows of add-ons are not here: whose they are says it (Owner).
namespace HADESWEB
{

enum class Place : uint8_t
{
  REMOTE, //!< every remote control: what is played, and what is asked about it
  PICTURE, //!< the picture and the sound
  SETUP, //!< the settings, the add-ons, the files: SETTINGS_AND_ADDONS
  TV, //!< only who is at the TV, whatever the phone is allowed
  PASSIVE, //!< it takes no key: what is under it counts
};

struct Window
{
  int id;
  Place place;
};

inline constexpr std::array WINDOWS{
    // what there is to play, and the add-ons that bring it
    Window{WINDOW_HOME, Place::REMOTE},
    Window{WINDOW_PROGRAMS, Place::REMOTE},
    Window{WINDOW_PICTURES, Place::REMOTE},
    Window{WINDOW_VIDEO_NAV, Place::REMOTE},
    Window{WINDOW_VIDEO_PLAYLIST, Place::REMOTE},
    Window{WINDOW_MUSIC_NAV, Place::REMOTE},
    Window{WINDOW_MUSIC_PLAYLIST, Place::REMOTE},
    Window{WINDOW_MUSIC_PLAYLIST_EDITOR, Place::REMOTE},
    Window{WINDOW_FAVOURITES, Place::REMOTE},
    Window{WINDOW_WEATHER, Place::REMOTE},
    Window{WINDOW_GAMES, Place::REMOTE},
    Window{WINDOW_HADES_SEARCH, Place::REMOTE},
    // while it plays
    Window{WINDOW_FULLSCREEN_VIDEO, Place::REMOTE},
    Window{WINDOW_VISUALISATION, Place::REMOTE},
    Window{WINDOW_SLIDESHOW, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_GAME, Place::REMOTE},
    Window{WINDOW_VIDEO_MENU, Place::REMOTE},
    Window{WINDOW_VIDEO_TIME_SEEK, Place::REMOTE},
    Window{WINDOW_DIALOG_VIDEO_OSD, Place::REMOTE},
    Window{WINDOW_DIALOG_MUSIC_OSD, Place::REMOTE},
    Window{WINDOW_DIALOG_PLAYER_CONTROLS, Place::REMOTE},
    Window{WINDOW_DIALOG_PLAYER_PROCESS_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_HADES_PLAYER_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_FULLSCREEN_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_AUDIO_OSD_SETTINGS, Place::REMOTE},
    Window{WINDOW_DIALOG_SUBTITLE_OSD_SETTINGS, Place::REMOTE},
    Window{WINDOW_DIALOG_VIDEO_BOOKMARKS, Place::REMOTE},
    Window{WINDOW_DIALOG_SUBTITLES, Place::REMOTE},
    Window{WINDOW_DIALOG_SELECT_VIDEO_STREAM, Place::REMOTE},
    Window{WINDOW_DIALOG_SELECT_AUDIO_STREAM, Place::REMOTE},
    Window{WINDOW_DIALOG_SELECT_SUBTITLE_STREAM, Place::REMOTE},
    Window{WINDOW_DIALOG_VIS_PRESET_LIST, Place::REMOTE},
    Window{WINDOW_DIALOG_OSD_TELETEXT, Place::REMOTE},
#ifdef HAS_OPTICAL_DRIVE
    Window{WINDOW_DIALOG_PLAY_EJECT, Place::REMOTE},
#endif
    // what is asked and told about it (what an add-on asks: whose add-on it is counts too, Owner)
    Window{WINDOW_DIALOG_YES_NO, Place::REMOTE},
    Window{WINDOW_DIALOG_OK, Place::REMOTE},
    Window{WINDOW_DIALOG_SELECT, Place::REMOTE},
    Window{WINDOW_DIALOG_PROGRESS, Place::REMOTE},
    Window{WINDOW_DIALOG_KEYBOARD, Place::REMOTE},
    Window{WINDOW_DIALOG_KEYBOARD_TOUCH, Place::REMOTE},
    Window{WINDOW_DIALOG_NUMERIC, Place::REMOTE},
    Window{WINDOW_DIALOG_GAMEPAD, Place::REMOTE},
    Window{WINDOW_DIALOG_SUB_MENU, Place::REMOTE},
    Window{WINDOW_DIALOG_CONTEXT_MENU, Place::REMOTE},
    Window{WINDOW_DIALOG_SLIDER, Place::REMOTE},
    Window{WINDOW_DIALOG_TEXT_VIEWER, Place::REMOTE},
    Window{WINDOW_DIALOG_COLOR_PICKER, Place::REMOTE},
    Window{WINDOW_DIALOG_MEDIA_FILTER, Place::REMOTE},
    Window{WINDOW_DIALOG_VIDEO_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_MUSIC_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_SONG_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_PICTURE_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_MANAGE_VIDEO_VERSIONS, Place::REMOTE},
    Window{WINDOW_DIALOG_MANAGE_VIDEO_EXTRAS, Place::REMOTE},
    Window{WINDOW_DIALOG_SMART_PLAYLIST_EDITOR, Place::REMOTE},
    Window{WINDOW_DIALOG_SMART_PLAYLIST_RULE, Place::REMOTE},
    // television
    Window{WINDOW_TV_CHANNELS, Place::REMOTE},
    Window{WINDOW_TV_RECORDINGS, Place::REMOTE},
    Window{WINDOW_TV_GUIDE, Place::REMOTE},
    Window{WINDOW_TV_TIMERS, Place::REMOTE},
    Window{WINDOW_TV_SEARCH, Place::REMOTE},
    Window{WINDOW_TV_TIMER_RULES, Place::REMOTE},
    Window{WINDOW_TV_PROVIDERS, Place::REMOTE},
    Window{WINDOW_RADIO_CHANNELS, Place::REMOTE},
    Window{WINDOW_RADIO_RECORDINGS, Place::REMOTE},
    Window{WINDOW_RADIO_GUIDE, Place::REMOTE},
    Window{WINDOW_RADIO_TIMERS, Place::REMOTE},
    Window{WINDOW_RADIO_SEARCH, Place::REMOTE},
    Window{WINDOW_RADIO_TIMER_RULES, Place::REMOTE},
    Window{WINDOW_RADIO_PROVIDERS, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_LIVETV, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_RADIO, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_LIVETV_PREVIEW, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_RADIO_PREVIEW, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_LIVETV_INPUT, Place::REMOTE},
    Window{WINDOW_FULLSCREEN_RADIO_INPUT, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_GUIDE_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_RECORDING_INFO, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_TIMER_SETTING, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_RECORDING_SETTING, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_GUIDE_SEARCH, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_GUIDE_CONTROLS, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_OSD_CHANNELS, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_CHANNEL_GUIDE, Place::REMOTE},
    Window{WINDOW_DIALOG_PVR_RADIO_RDS_INFO, Place::REMOTE},
    // games
    Window{WINDOW_DIALOG_GAME_OSD, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_VIDEO_FILTER, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_STRETCH_MODE, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_VOLUME, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_VIDEO_ROTATION, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_PORTS, Place::REMOTE},
    Window{WINDOW_DIALOG_IN_GAME_SAVES, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_SAVES, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_AGENTS, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_DISC_MANAGER, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_ACHIEVEMENTS, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_LEADERBOARDS, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_LEADERBOARD_ENTRIES, Place::REMOTE},
    Window{WINDOW_DIALOG_GAME_CHEATS, Place::REMOTE},
    // the picture and the sound
    Window{WINDOW_DIALOG_VIDEO_OSD_SETTINGS, Place::PICTURE},
    Window{WINDOW_DIALOG_CMS_OSD_SETTINGS, Place::PICTURE},
    Window{WINDOW_DIALOG_HADES_SCOPES, Place::PICTURE},
    Window{WINDOW_DIALOG_HADES_COMPARE, Place::PICTURE},
    Window{WINDOW_DIALOG_HADES_PICTURE, Place::PICTURE},
    Window{WINDOW_DIALOG_HADES_PROJECTOR, Place::PICTURE},
    Window{WINDOW_DIALOG_HADES_METER, Place::PICTURE},
    // the settings, the add-ons (their manager, not what they show), the files, and what restarts the PC
    Window{WINDOW_SETTINGS_MENU, Place::SETUP},
    Window{WINDOW_SETTINGS_SYSTEM, Place::SETUP},
    Window{WINDOW_SETTINGS_SERVICE, Place::SETUP},
    Window{WINDOW_SETTINGS_MYPVR, Place::SETUP},
    Window{WINDOW_SETTINGS_MYGAMES, Place::SETUP},
    Window{WINDOW_SETTINGS_PLAYER, Place::SETUP},
    Window{WINDOW_SETTINGS_MEDIA, Place::SETUP},
    Window{WINDOW_SETTINGS_INTERFACE, Place::SETUP},
    Window{WINDOW_SETTINGS_PROFILES, Place::SETUP},
    Window{WINDOW_SKIN_SETTINGS, Place::SETUP},
    Window{WINDOW_HADES_ROWS, Place::SETUP},
    Window{WINDOW_ADDON_BROWSER, Place::SETUP},
    Window{WINDOW_DIALOG_ADDON_INFO, Place::SETUP},
    Window{WINDOW_DIALOG_ADDON_SETTINGS, Place::SETUP},
    Window{WINDOW_FILES, Place::SETUP},
    Window{WINDOW_DIALOG_FILE_BROWSER, Place::SETUP},
    Window{WINDOW_SYSTEM_INFORMATION, Place::SETUP},
    Window{WINDOW_SCREEN_CALIBRATION, Place::SETUP},
    Window{WINDOW_EVENT_LOG, Place::SETUP},
    Window{WINDOW_LOGIN_SCREEN, Place::SETUP},
    Window{WINDOW_DIALOG_BUTTON_MENU, Place::SETUP},
    Window{WINDOW_DIALOG_VIS_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_NETWORK_SETUP, Place::SETUP},
    Window{WINDOW_DIALOG_MEDIA_SOURCE, Place::SETUP},
    Window{WINDOW_DIALOG_PROFILE_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_LOCK_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_CONTENT_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_LIBEXPORT_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_INFOPROVIDER_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_PERIPHERALS, Place::SETUP},
    Window{WINDOW_DIALOG_PERIPHERAL_SETTINGS, Place::SETUP},
    Window{WINDOW_DIALOG_PVR_GROUP_MANAGER, Place::SETUP},
    Window{WINDOW_DIALOG_PVR_CHANNEL_MANAGER, Place::SETUP},
    Window{WINDOW_DIALOG_PVR_CHANNEL_SCAN, Place::SETUP},
    Window{WINDOW_DIALOG_PVR_CLIENT_PRIORITIES, Place::SETUP},
    Window{WINDOW_DIALOG_GAME_CONTROLLERS, Place::SETUP},
    Window{WINDOW_DIALOG_GAME_ADVANCED_SETTINGS, Place::SETUP},
    // a phone that is let in
    Window{WINDOW_DIALOG_HADES_PHONE, Place::TV},
    // what only shows something
    Window{WINDOW_DIALOG_HADES_BADGES, Place::PASSIVE},
    Window{WINDOW_DIALOG_HADES_MINI_INFO, Place::PASSIVE},
    Window{WINDOW_DIALOG_VOLUME_BAR, Place::PASSIVE},
    Window{WINDOW_DIALOG_KAI_TOAST, Place::PASSIVE},
    Window{WINDOW_DIALOG_SEEK_BAR, Place::PASSIVE},
    Window{WINDOW_DIALOG_EXT_PROGRESS, Place::PASSIVE},
    Window{WINDOW_DIALOG_BUSY, Place::PASSIVE},
    Window{WINDOW_DIALOG_BUSY_NOCANCEL, Place::PASSIVE},
    Window{WINDOW_DIALOG_POINTER, Place::PASSIVE},
    Window{WINDOW_DIALOG_PVR_UPDATE_PROGRESS, Place::PASSIVE},
    Window{WINDOW_DIALOG_GAME_INDICATORS, Place::PASSIVE},
    Window{WINDOW_SCREENSAVER, Place::PASSIVE},
    Window{WINDOW_SCREENSAVER_DIM, Place::PASSIVE},
    Window{WINDOW_DEBUG_INFO, Place::PASSIVE},
    Window{WINDOW_SPLASH, Place::PASSIVE},
    Window{WINDOW_START, Place::PASSIVE},
    Window{WINDOW_STARTUP_ANIM, Place::PASSIVE},
};

//! The windows of a skin of its own
inline constexpr int SKIN_WINDOW_START = 11100;
inline constexpr int SKIN_WINDOW_END = 11199;

//! Whose a window or a question is
enum class Owner : uint8_t
{
  KODI,
  ADDON, //!< an add-on that the user installed: it is to be used
  SYSTEM_ADDON, //!< one that came with the system and sets it up (LibreELEC's settings, a check, an update)
};

inline Place PlaceOf(int window, Owner owner)
{
  if (owner == Owner::SYSTEM_ADDON)
    return Place::SETUP;
  const auto known = std::ranges::find_if(WINDOWS, [window](const Window& w) { return w.id == window; });
  if (known != WINDOWS.end())
    return known->place;
  if ((window >= SKIN_WINDOW_START && window <= SKIN_WINDOW_END) ||
      (window >= WINDOW_ADDON_START && window <= WINDOW_ADDON_END) ||
      (window >= WINDOW_PYTHON_START && window <= WINDOW_PYTHON_END && owner == Owner::ADDON))
    return Place::REMOTE;
  return Place::SETUP;
}

struct InFront
{
  int id{WINDOW_INVALID};
  Owner owner{Owner::KODI};
};

struct Front
{
  //! The window and every dialog over it: each one counts, not only the last (the keyboard over a setting)
  std::span<const InFront> windows;
  //! A question that an add-on of the system asks is open (it asks with Kodi's own dialogs)
  bool systemAsks{false};
  //! A text is asked for
  bool keyboard{false};
  //! A question for who is at the TV and nobody else is open
  bool tvAsks{false};
};

//! Whether an order may be carried out with what the TV has in front: asked where it is carried out, on the application
//! thread, each time
inline Result Check(Level level, Op op, const Front& front)
{
  const Rule* rule = FindRule(static_cast<uint8_t>(op));
  if (!rule || level < rule->level)
    return Result::LEVEL;
  if (rule->needs == Needs::NOTHING)
    return Result::DONE;
  if (front.tvAsks)
    return Result::QUESTION;
  Result result = front.systemAsks && level < SETTINGS_AND_ADDONS ? Result::WINDOW : Result::DONE;
  for (const InFront& window : front.windows)
  {
    switch (PlaceOf(window.id, window.owner))
    {
      case Place::TV:
        return Result::QUESTION;
      case Place::SETUP:
        if (level < SETTINGS_AND_ADDONS)
          result = Result::WINDOW;
        break;
      case Place::PICTURE:
        if (level < Level::PICTURE)
          result = Result::WINDOW;
        break;
      case Place::REMOTE:
      case Place::PASSIVE:
        break;
    }
  }
  if (rule->needs == Needs::WAY_OUT)
    return Result::DONE;
  if (result == Result::DONE && rule->needs == Needs::KEYBOARD && !front.keyboard)
    return Result::NOTHING;
  return result;
}

} // namespace HADESWEB
