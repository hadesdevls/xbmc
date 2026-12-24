/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Noise.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

//! Hades: what a phone may ask of Kodi, and which phone may ask it. This list is all there is: an order is one byte
//! of it with a number, a text, or one of the names that Kodi itself told; never a path, an address or the name of a
//! function. What a name may be, for the settings, is a list of its own (SettingsList.h).
namespace HADESWEB
{

//! What a phone is allowed; each one may do what the one before it may. The numbers are saved (CPhones).
enum class Level : uint8_t
{
  RESCUE = 0, //!< it came with a key made on another computer, to a TV that shows nothing (rescue/Key.h): below all the
              //!< others, it may only what BY_KEY has. Kodi neither gives it nor takes it from the file of its phones
  GUEST = 1, //!< sees what plays; pauses it and turns the volume
  REMOTE = 2, //!< a remote control: uses everything, sets up nothing
  PICTURE = 3, //!< and the picture and the sound
  ADMINISTER = 4, //!< and the settings, the add-ons and the files
};

inline std::optional<Level> AsLevel(int value)
{
  if (value < static_cast<int>(Level::GUEST) || value > static_cast<int>(Level::ADMINISTER))
    return std::nullopt;
  return static_cast<Level>(value);
}

//! What installing an add-on, removing one, turning one on or off and setting one up need, and the settings: using
//! the add-ons does not (Place of the windows: Windows.h; what is asked over any window: InputLevel.h)
inline constexpr Level SETTINGS_AND_ADDONS = Level::ADMINISTER;

//! The numbers are what goes over the wire: never used again for something else
enum class Op : uint8_t
{
  UP = 1,
  DOWN = 2,
  LEFT = 3,
  RIGHT = 4,
  OK = 5,
  BACK = 6,
  HOME = 7,
  OPTIONS = 8,
  INFO = 9,
  PLAY_PAUSE = 16,
  STOP = 17,
  SEEK_BY = 18, //!< seconds, signed
  SEEK_TO = 19, //!< the second
  CHAPTER = 20, //!< 1: the next one; -1: the one before
  PAUSE_TO = 21, //!< 1 paused, 0 playing: what the button of the page said, which is as good twice as once
  VOLUME_BY = 32, //!< steps, signed
  VOLUME_TO = 33, //!< in hundredths
  MUTE = 34,
  TYPED = 48, //!< what the text that the TV asks for is so far
  TEXT_DONE = 49, //!< ... and it is whole
  COVER = 64, //!< the picture of what plays
  MORE = 65, //!< the rest of an answer that was too long for one packet (CChannel keeps it)
  UPLOAD = 66, //!< a piece of a file, for the order that takes it (CChannel keeps it)
  MORE_OF = 67, //!< as MORE, of the order with that number: a page may have two long answers on the way

  // the settings of the picture, the sound and the subtitles (SettingsList.h)
  SETTINGS = 80, //!< those of a category, with their texts and values
  SETTING_TO = 81, //!< id, value
  SETTING_NORMAL = 82, //!< as it comes: one
  SETTINGS_NORMAL = 83, //!< ... all those of a category
  SETTING_KEEP = 84, //!< what the TV asks after one that can leave the screen black: 1 it looks well, 0 it does not
  CHANGE_STEP = 85, //!< -1 undoes what was changed last from here, 1 does it again
  SETTINGS_FIND = 86, //!< all of them, in a few words each, to look for one
  PICTURE_SAFE = 87, //!< a signal that every screen takes: 1 for now; 0 back to the one before; 2 it stays

  // the film
  AUDIO_TRACK = 96,
  SUBTITLE_TRACK = 97, //!< -1: none
  AUDIO_DELAY = 98, //!< ms
  SUBTITLE_DELAY = 99, //!< ms
  SUBTITLE_SEARCH = 100, //!< with the add-ons that are for it
  SUBTITLE_TAKE = 101, //!< one of those found
  SUBTITLE_ADD = 102, //!< a file of the phone: its kind, its name; it takes what was uploaded
  SLEEP = 103, //!< in minutes; 0 not any longer; -1 when the chapter ends; -2 when the film ends
  REST = 104, //!< 1 suspend, 2 power off
  RESTART = 105, //!< 1 the same, 2 Windows

  // what there is to watch, by the numbers that Kodi gives to what it told
  ROWS = 112,
  ART = 113,
  CARD = 114,
  PLAY = 115, //!< from where it was left
  PLAY_ANEW = 116,
  NEXT = 117, //!< after what plays; of a guest, only a proposal
  QUEUE_OUT = 118,
  QUEUE_PLAY = 119,
  PROPOSAL = 120, //!< the proposal n: yes with n, no with -n
  FIND = 121,
  FIND_THERE = 122, //!< in the add-ons, on the TV
  CARD_ART = 123, //!< the wide picture of one

  // the picture
  METERS = 128, //!< what the analyser measured: which graphs, in the last four bits, and the one that the page has
  LOOK = 129, //!< the picture itself, small: the last bit, without what is being tried; and the one that it has
  TRY = 130, //!< a value of the picture, only for this film and until it is saved: id, value
  TRY_SAVE = 131, //!< where to, and the name of a new profile
  TRY_DROP = 132,
  TRY_SIDE = 133, //!< two tries beside each other: 0, 1
  PROFILE = 134, //!< for this film: which one; -1 by the rules, -2 none
  ORIGINAL = 135, //!< while it is held: 1, again every few seconds; 0
  PATTERN = 136, //!< a test picture; 0 none
  PROFILES = 137, //!< the profiles, their rules and what they can set
  PROFILES_OUT = 138, //!< ... as a file
  PROFILES_IN = 139, //!< a file of them: it takes what was uploaded
  RULE_MOVE = 140, //!< the profile n one place up; -n down
  RULE_OUT = 141,
  SIGNAL = 142, //!< what the screen says, what Hades sends and how the link is
  PAST = 143, //!< the light of the film so far
  PROFILE_PUT = 150, //!< a profile whole: which one, or "0" for a new one, and what it is

  // the sound
  EQUALIZER = 144,
  EQUALIZER_ON = 145,
  EQUALIZER_IN = 146, //!< a file of filters: it takes what was uploaded
  EQUALIZER_UNDO = 147,
  SPEAKER = 148, //!< a voice in that speaker; -1: silence
  EQUALIZER_OWN = 149, //!< "own": one for this output alone, or "general"; and the output that the page showed
  ROOM = 151, //!< the correction of the room that is in use: what it does to each speaker
  ROOM_FILE = 152, //!< "first" or "next": a file to look at, its name; it takes what was uploaded
  ROOM_LOOK = 153, //!< what the file with that name does, with the others that came
  ROOM_DO = 154, //!< "use" what was looked at, "on", "off", "undo", "out"; and the output that the page showed
  SPEAKERS_PUT = 155, //!< one value of the speakers: which one; the value, whether it goes on (0, 1), and that output
  SPEAKERS_DO = 156, //!< "on", "off", "undo", "normal"; and that output

  // the PC
  PC = 160,
  LOG = 161, //!< 0 what went wrong, 1 all; and to follow it, 2 more for each of LogMark: that of what the page has
  REPORT = 162, //!< made, without what is private
  REPORT_PART = 163,
  PHONES = 164,
  PHONE_LEVEL = 165,
  PHONE_OUT = 166,
  UPDATE = 167, //!< 0 looks for one, 1 installs it: with a yes at the TV

  // the projector (network/ProjectorPanel.h)
  PROJECTOR = 168, //!< how it is, what it has, and what it says it receives; it is asked while a page looks
  PROJECTOR_SET = 169, //!< something that it has, to a value
  PROJECTOR_DO = 170, //!< "memory" n, "lens" a step, "unlock" the lens by hand, "power" 1 or 0
  PROJECTOR_KIND = 171, //!< what goes with a kind of film: "hdr10.light", and the value; none: it is left as it is

  // the calibration of the display: a file made with a meter (windowing/gbm/DisplayLut.h)
  CALIBRATION = 172, //!< the files that there are, the one of each kind of film, and what became of it
  CALIBRATION_ADD = 173, //!< a file, that is looked at before it is kept: what it is, its name; it takes what was uploaded
  CALIBRATION_USE = 174, //!< "sdr" or "hdr", and one of the files; none: without one
  CALIBRATION_OUT = 175,
  CALIBRATION_HALF = 180, //!< the left half of the picture without it: 1, again every few seconds; 0

  // several values at once
  MOMENTS = 176,
  MOMENT = 177,
  MOMENT_SAVE = 178, //!< its name; it takes what was uploaded
  MOMENT_OUT = 179,

  // the keys for home automation (Actions.h)
  KEYS = 184, //!< the secret of one only to the phone that has just made it (CNewKeys)
  KEY_ADD = 185, //!< its name and what it may do: with a yes at the TV
  KEY_OUT = 186,

  // a screen with no picture, also from the program that answers when Kodi does not (rescue/Rescue.cpp)
  SCREEN = 187, //!< what there is to know of the screens, and what is sent to the one in use
  SCREEN_LAST = 188, //!< the signal that somebody saw last
  SCREEN_LINK = 189, //!< the output off and on again, as when the cable is taken out and put back
  SCREEN_OTHER = 190, //!< the picture on the other screen that is connected
  SCREEN_SEEN = 191, //!< whether the picture is seen: 1 yes, 0 no; it answers what the TV asks of that too
  RESTART_KODI = 192, //!< Kodi alone, also when it does not answer
  START_CLEAN = 193, //!< 1 the PC again, with Kodi as it comes and what there is kept aside; 0 back to it

  // the guide that calibrates the display with a colour meter (windowing/gbm/measure/Session.h): one, for the TV and for the
  // phones
  METER = 200, //!< its first screen, for while it is closed, and the files that it has
  METER_DO = 201, //!< "17.pick.3": what is chosen, on which of its screens; and the name of a file, where it is one
  METER_GIVE = 202, //!< "correction" for a meter and its name, or "codes" of one; it takes what was uploaded
  METER_OUT = 203, //!< one of those files, or a report
  METER_REPORT = 204, //!< the text of a report

  // the picture by hand (windowing/gbm/PictureByHand.h); the values of the film are tried as any other (Op::TRY)
  HAND = 210, //!< what the display is corrected with, and the curves that there are
  HAND_PUT = 211, //!< "sdr.black", "hdr.temperature"... and its value; "colours"; "greys.sdr" and a file: of the display
  HAND_CURVE = 212, //!< "draw" a curve in the film, "drag" it on; "keep.0", "keep.3", "name.3", "out.3"
  HAND_LINES = 213, //!< the tone curve of the picture of now: "peak of another film;profile;profile"
  TRY_MANY = 214, //!< "id=value;id=value...": several values at once, that are undone together

  // what there is to watch, after Op::CARD_ART
  QUEUE_MOVE = 215, //!< "title place after place": a title of what comes next goes after another one (NextUp.h)

  // the analyser as it goes, after Op::LOOK
  LIVE = 216, //!< what it has that is newer than what the page has, as soon as there is: LiveAsk
};

enum class Arg : uint8_t
{
  NONE,
  NUMBER, //!< 4 bytes, little endian, signed
  WORDS, //!< UTF-8 to the end of the message
  NAMED, //!< the length of a name (1), the name, and UTF-8 to the end of the message
  PIECE, //!< where in the file it goes (4 bytes, little endian), and bytes to the end of the message
};

//! What has to be in front on the TV
enum class Needs : uint8_t
{
  NOTHING,
  PLACE, //!< windows that the phone may use (Windows.h)
  WAY_OUT, //!< any window but a question for who is at the TV: Back and Home
  KEYBOARD, //!< a text asked for, over windows that the phone may use
};

struct Rule
{
  Op op;
  Level level;
  Arg arg;
  Needs needs;
  int32_t least{0};
  int32_t most{0};
  uint32_t takes{0}; //!< what was uploaded before goes with it, of so many bytes at most; 0: nothing does
};

inline constexpr size_t MOST_TEXT = 2048;
inline constexpr size_t MOST_NAME_OF = 80; //!< bytes of a name (Arg::NAMED)
inline constexpr size_t MOST_PIECE = 32 * 1024;
inline constexpr uint32_t MOST_FILE = 2 * 1024 * 1024; //!< of the text of subtitles, profiles, filters...
inline constexpr uint32_t MOST_MOMENT = 64 * 1024; //!< ... of a moment: a name and up to 40 values
inline constexpr uint32_t MOST_LUT = 16 * 1024 * 1024; //!< ... of a calibration (a .cube of 65 points a side is of 7 to 11 MB)
inline constexpr uint32_t MOST_METER = 8 * 1024 * 1024; //!< ... for a colour meter (measure/Codes.h: BYTES)
inline constexpr uint32_t MOST_ROOM = 64 * 1024 * 1024; //!< ... of the correction of a room (AERoomFile.h: MAX_BYTES)
inline constexpr uint32_t MOST_UPLOAD = MOST_ROOM; //!< ... of any file
inline constexpr int32_t DAY = 24 * 60 * 60;
inline constexpr int32_t MOST_DELAY = 60 * 1000; //!< ms, of the sound and of the subtitles

inline constexpr std::array RULES{
    Rule{Op::UP, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::DOWN, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::LEFT, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::RIGHT, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::OK, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::BACK, Level::REMOTE, Arg::NONE, Needs::WAY_OUT},
    Rule{Op::HOME, Level::REMOTE, Arg::NONE, Needs::WAY_OUT},
    Rule{Op::OPTIONS, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::INFO, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::PLAY_PAUSE, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::STOP, Level::REMOTE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SEEK_BY, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -DAY, DAY},
    Rule{Op::SEEK_TO, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 0, 7 * DAY},
    Rule{Op::CHAPTER, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -1, 1},
    Rule{Op::PAUSE_TO, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 0, 1},
    Rule{Op::VOLUME_BY, Level::GUEST, Arg::NUMBER, Needs::NOTHING, -20, 20},
    Rule{Op::VOLUME_TO, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 0, 100},
    Rule{Op::MUTE, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::TYPED, Level::REMOTE, Arg::WORDS, Needs::KEYBOARD},
    Rule{Op::TEXT_DONE, Level::REMOTE, Arg::WORDS, Needs::KEYBOARD},
    Rule{Op::COVER, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::MORE, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::MORE_OF, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX},
    Rule{Op::UPLOAD, Level::PICTURE, Arg::PIECE, Needs::NOTHING},

    Rule{Op::SETTINGS, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SETTING_TO, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SETTING_NORMAL, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SETTINGS_NORMAL, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SETTING_KEEP, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 1},
    Rule{Op::CHANGE_STEP, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, -1, 1},
    Rule{Op::SETTINGS_FIND, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::PICTURE_SAFE, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 2},

    Rule{Op::AUDIO_TRACK, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 0, 255},
    Rule{Op::SUBTITLE_TRACK, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -1, 255},
    Rule{Op::AUDIO_DELAY, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -MOST_DELAY, MOST_DELAY},
    Rule{Op::SUBTITLE_DELAY, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -MOST_DELAY, MOST_DELAY},
    Rule{Op::SUBTITLE_SEARCH, Level::REMOTE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SUBTITLE_TAKE, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 0, 199},
    Rule{Op::SUBTITLE_ADD, Level::PICTURE, Arg::NAMED, Needs::NOTHING, 0, 0, MOST_FILE},
    Rule{Op::SLEEP, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -2, 600},
    Rule{Op::REST, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 1, 2},
    Rule{Op::RESTART, Level::ADMINISTER, Arg::NUMBER, Needs::NOTHING, 1, 2},

    Rule{Op::ROWS, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::ART, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::CARD, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX}, // (0: what plays)
    Rule{Op::PLAY, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::PLAY_ANEW, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::NEXT, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::QUEUE_OUT, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::QUEUE_PLAY, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::PROPOSAL, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -INT32_MAX, INT32_MAX},
    Rule{Op::FIND, Level::GUEST, Arg::WORDS, Needs::NOTHING},
    Rule{Op::FIND_THERE, Level::REMOTE, Arg::WORDS, Needs::PLACE},
    Rule{Op::CARD_ART, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX}, // (0: what plays)

    Rule{Op::METERS, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX},
    Rule{Op::LOOK, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX},
    Rule{Op::LIVE, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX},
    Rule{Op::TRY, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::TRY_SAVE, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::TRY_DROP, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::TRY_SIDE, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 1},
    Rule{Op::PROFILE, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, -2, 15},
    Rule{Op::ORIGINAL, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 1},
    Rule{Op::PATTERN, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 4},
    Rule{Op::PROFILES, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::PROFILES_OUT, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::PROFILES_IN, Level::PICTURE, Arg::NONE, Needs::NOTHING, 0, 0, MOST_FILE},
    Rule{Op::RULE_MOVE, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, -16, 16},
    Rule{Op::RULE_OUT, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 1, 16},
    Rule{Op::SIGNAL, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::PAST, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX},
    Rule{Op::PROFILE_PUT, Level::PICTURE, Arg::NAMED, Needs::NOTHING},

    Rule{Op::EQUALIZER, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::EQUALIZER_ON, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 1},
    Rule{Op::EQUALIZER_IN, Level::PICTURE, Arg::NAMED, Needs::NOTHING, 0, 0, MOST_FILE},
    Rule{Op::EQUALIZER_UNDO, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::EQUALIZER_OWN, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SPEAKER, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, -1, 15},
    Rule{Op::ROOM, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::ROOM_FILE, Level::PICTURE, Arg::NAMED, Needs::NOTHING, 0, 0, MOST_ROOM},
    Rule{Op::ROOM_LOOK, Level::PICTURE, Arg::WORDS, Needs::NOTHING},
    Rule{Op::ROOM_DO, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SPEAKERS_PUT, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::SPEAKERS_DO, Level::PICTURE, Arg::NAMED, Needs::NOTHING},

    Rule{Op::PC, Level::ADMINISTER, Arg::NONE, Needs::NOTHING},
    Rule{Op::LOG, Level::ADMINISTER, Arg::NUMBER, Needs::NOTHING, 0, INT32_MAX},
    Rule{Op::REPORT, Level::ADMINISTER, Arg::NONE, Needs::NOTHING},
    Rule{Op::REPORT_PART, Level::ADMINISTER, Arg::NUMBER, Needs::NOTHING, 0, 4096},
    Rule{Op::PHONES, Level::ADMINISTER, Arg::NONE, Needs::NOTHING},
    Rule{Op::PHONE_LEVEL, Level::ADMINISTER, Arg::NAMED, Needs::NOTHING},
    Rule{Op::PHONE_OUT, Level::ADMINISTER, Arg::NAMED, Needs::NOTHING},
    Rule{Op::UPDATE, Level::ADMINISTER, Arg::NUMBER, Needs::NOTHING, 0, 1},

    Rule{Op::PROJECTOR, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::PROJECTOR_SET, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::PROJECTOR_DO, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::PROJECTOR_KIND, Level::PICTURE, Arg::NAMED, Needs::NOTHING},

    Rule{Op::CALIBRATION, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::CALIBRATION_ADD, Level::PICTURE, Arg::NAMED, Needs::NOTHING, 0, 0, MOST_LUT},
    Rule{Op::CALIBRATION_USE, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::CALIBRATION_OUT, Level::PICTURE, Arg::WORDS, Needs::NOTHING},
    Rule{Op::CALIBRATION_HALF, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 1},

    Rule{Op::MOMENTS, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::MOMENT, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},
    Rule{Op::MOMENT_SAVE, Level::PICTURE, Arg::NAMED, Needs::NOTHING, 0, 0, MOST_MOMENT},
    Rule{Op::MOMENT_OUT, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 1, INT32_MAX},

    Rule{Op::KEYS, Level::ADMINISTER, Arg::NONE, Needs::NOTHING},
    Rule{Op::KEY_ADD, Level::ADMINISTER, Arg::WORDS, Needs::NOTHING},
    Rule{Op::KEY_OUT, Level::ADMINISTER, Arg::NAMED, Needs::NOTHING},

    Rule{Op::SCREEN, Level::REMOTE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SCREEN_LAST, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SCREEN_LINK, Level::REMOTE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SCREEN_OTHER, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SCREEN_SEEN, Level::PICTURE, Arg::NUMBER, Needs::NOTHING, 0, 1},
    Rule{Op::RESTART_KODI, Level::REMOTE, Arg::NONE, Needs::NOTHING},
    Rule{Op::START_CLEAN, Level::ADMINISTER, Arg::NUMBER, Needs::NOTHING, 0, 1},

    Rule{Op::METER, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::METER_DO, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::METER_GIVE, Level::PICTURE, Arg::NAMED, Needs::NOTHING, 0, 0, MOST_METER},
    Rule{Op::METER_OUT, Level::PICTURE, Arg::WORDS, Needs::NOTHING},
    Rule{Op::METER_REPORT, Level::PICTURE, Arg::WORDS, Needs::NOTHING},

    Rule{Op::HAND, Level::PICTURE, Arg::NONE, Needs::NOTHING},
    Rule{Op::HAND_PUT, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::HAND_CURVE, Level::PICTURE, Arg::NAMED, Needs::NOTHING},
    Rule{Op::HAND_LINES, Level::PICTURE, Arg::WORDS, Needs::NOTHING},
    Rule{Op::TRY_MANY, Level::PICTURE, Arg::WORDS, Needs::NOTHING},

    Rule{Op::QUEUE_MOVE, Level::REMOTE, Arg::WORDS, Needs::NOTHING},
};

// A permission that is left out would be 0, which every phone has: each order says one, and once
static_assert(std::ranges::all_of(RULES, [](const Rule& r) { return r.level >= Level::GUEST && r.level <= Level::ADMINISTER; }));
static_assert(std::ranges::all_of(RULES, [](const Rule& r) { return std::ranges::count(RULES, r.op, &Rule::op) == 1; }));

inline const Rule* FindRule(uint8_t op)
{
  const auto rule = std::ranges::find_if(RULES, [op](const Rule& r) { return static_cast<uint8_t>(r.op) == op; });
  return rule == RULES.end() ? nullptr : &*rule;
}

//! An address that a page may offer: https, with nothing in it that is not of an address
constexpr bool IsHttps(std::string_view address)
{
  return address.starts_with("https://") && address.size() > 8 && address.size() <= 2048 &&
         std::ranges::all_of(address, [](char c) { return c > ' ' && c < 0x7F; }) &&
         address.find_first_of("\"<>\\") == std::string_view::npos;
}

//! UTF-8 as RFC 3629 has it: no overlong forms, no surrogates, nothing over U+10FFFF
inline bool IsUtf8(std::string_view text)
{
  for (size_t i = 0; i < text.size();)
  {
    const auto at = [&text](size_t k) { return static_cast<uint8_t>(k < text.size() ? text[k] : 0); };
    const uint8_t first = at(i);
    if (first < 0x80)
    {
      ++i;
      continue;
    }
    const size_t more = first >= 0xC2 && first <= 0xDF ? 1 : (first & 0xF0) == 0xE0 ? 2 : first >= 0xF0 && first <= 0xF4 ? 3 : 0;
    if (!more)
      return false;
    for (size_t k = 1; k <= more; ++k)
      if ((at(i + k) & 0xC0) != 0x80)
        return false;
    const uint8_t second = at(i + 1);
    if ((first == 0xE0 && second < 0xA0) || (first == 0xED && second > 0x9F) || (first == 0xF0 && second < 0x90) ||
        (first == 0xF4 && second > 0x8F))
      return false;
    i += more + 1;
  }
  return true;
}

struct Order
{
  Op op{Op::UP};
  int32_t number{0};
  std::string text;
  std::string name; //!< Arg::NAMED
  Bytes piece; //!< Arg::PIECE
  std::shared_ptr<const Bytes> file; //!< what was uploaded, where the order takes it (Rule::takes): a large one is never copied
  // whose it is, that CChannel fills in
  Level level{Level::GUEST};
  std::array<uint8_t, 16> from{};
  std::string by; //!< the name of the phone

  View File() const { return file ? View(*file) : View(); }
  //! ... of a file that is text
  std::string_view Text() const { return {reinterpret_cast<const char*>(File().data()), File().size()}; }
};

//! The names that Kodi gives to its settings and what else a phone may name: nothing else is one
inline bool IsName(std::string_view name)
{
  return !name.empty() && name.size() <= MOST_NAME_OF &&
         std::ranges::all_of(name, [](char c)
                             { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'; });
}

//! One line of text that a phone wrote: UTF-8, and nothing that a keyboard does not type
inline bool IsLine(std::string_view text)
{
  return text.size() <= MOST_TEXT && IsUtf8(text) &&
         std::ranges::none_of(text, [](char c) { return static_cast<uint8_t>(c) < 0x20 || c == 0x7F; });
}

inline int32_t Number(View four)
{
  return static_cast<int32_t>(static_cast<uint32_t>(four[0]) | static_cast<uint32_t>(four[1]) << 8 |
                              static_cast<uint32_t>(four[2]) << 16 | static_cast<uint32_t>(four[3]) << 24);
}

//! The order in an opened message; none: it has not exactly the form of one of RULES
inline std::optional<Order> ParseOrder(View message)
{
  const Rule* rule = message.empty() ? nullptr : FindRule(message[0]);
  if (!rule)
    return std::nullopt;
  View rest = message.subspan(1);
  Order order;
  order.op = rule->op;
  switch (rule->arg)
  {
    case Arg::NONE:
      if (!rest.empty())
        return std::nullopt;
      break;
    case Arg::NUMBER:
      if (rest.size() != 4)
        return std::nullopt;
      order.number = Number(rest);
      if (order.number < rule->least || order.number > rule->most)
        return std::nullopt;
      break;
    case Arg::NAMED:
      if (rest.empty() || rest.size() < 1u + rest[0])
        return std::nullopt;
      order.name.assign(rest.begin() + 1, rest.begin() + 1 + rest[0]);
      if (!IsName(order.name))
        return std::nullopt;
      rest = rest.subspan(1u + rest[0]);
      [[fallthrough]];
    case Arg::WORDS:
      order.text.assign(rest.begin(), rest.end());
      if (!IsLine(order.text))
        return std::nullopt;
      break;
    case Arg::PIECE:
      if (rest.size() <= 4 || rest.size() > 4 + MOST_PIECE)
        return std::nullopt;
      order.number = Number(rest);
      if (order.number < 0 || order.number >= static_cast<int32_t>(MOST_UPLOAD))
        return std::nullopt;
      order.piece.assign(rest.begin() + 4, rest.end());
      break;
  }
  return order;
}

//! What Op::LIVE asks for, in its number
struct LiveAsk
{
  static constexpr int HISTOGRAM = 1, WAVE = 2, CHART = 4, COLOURS = 8, LAST = 16; //!< the graphs, as in Op::METERS
  static constexpr uint32_t NUMBERS = (1u << 21) - 1; //!< those of what was measured, as a page has them: 1 to this
  int graphs{0};
  int size{0}; //!< of the picture: SMALL_WIDTHS, or HALF of the first one, for a line that is slow
  static constexpr int HALF = 3;
  bool before{false}; //!< that one too, without what is being tried
  bool picture{false};
  bool limits{false}; //!< and where it is at its limit
  uint32_t has{0}; //!< the one that the page has; 0: none, or not all of this of it

  explicit constexpr LiveAsk(int32_t number)
    : graphs(number & 31),
      size(number >> 5 & 3),
      before(number & 1 << 7),
      picture(number & 1 << 8),
      limits(number & 1 << 9),
      has(static_cast<uint32_t>(number) >> 10)
  {
  }
  static constexpr uint32_t Told(uint64_t generation) { return generation ? static_cast<uint32_t>((generation - 1) % NUMBERS) + 1 : 0; }
  /*!
   * \brief The generation that the page has, when there is \p now; 0: none that can be told
   */
  constexpr uint64_t Has(uint64_t now) const
  {
    const uint64_t since = (Told(now) + uint64_t{NUMBERS} - has) % NUMBERS;
    return has && since < now ? now - since : 0;
  }
};

//! What only asks how things are, or says again that a page looks at them: one that is left open does not keep the TV
//! awake
inline bool OnlyLooks(Op op)
{
  constexpr std::array LOOKS{Op::COVER,  Op::MORE,   Op::SETTINGS,     Op::SETTINGS_FIND, Op::ROWS, Op::ART,
                             Op::CARD,   Op::FIND,   Op::CARD_ART,     Op::METERS,        Op::LOOK, Op::PROFILES,
                             Op::SIGNAL, Op::PAST,   Op::PROFILES_OUT, Op::EQUALIZER,     Op::PC,   Op::LOG,
                             Op::REPORT, Op::PHONES, Op::REPORT_PART,  Op::MOMENTS,
                             Op::KEYS,   Op::PROJECTOR, Op::CALIBRATION, Op::CALIBRATION_HALF, Op::SCREEN,
                             Op::ROOM,   Op::HAND,   Op::HAND_LINES,   Op::METER,         Op::METER_REPORT,
                             Op::MORE_OF, Op::LIVE};
  return std::ranges::find(LOOKS, op) != LOOKS.end();
}

//! All that a phone that came with a key may ask for (Level::RESCUE). What the order may say is still that of RULES
inline constexpr std::array BY_KEY{Op::SCREEN, Op::PICTURE_SAFE, Op::REPORT, Op::REPORT_PART, Op::MORE, Op::MORE_OF};

inline bool May(Level level, Op op)
{
  const Rule* rule = FindRule(static_cast<uint8_t>(op));
  if (level == Level::RESCUE)
    return rule && std::ranges::find(BY_KEY, op) != BY_KEY.end();
  return rule && level >= rule->level;
}

//! What came of an order
enum class Result : uint8_t
{
  DONE,
  LEVEL, //!< the phone may not
  WINDOW, //!< not in the window that the TV has in front
  QUESTION, //!< the TV asks something that only who is at it may answer
  NOTHING, //!< there is nothing to do it to: nothing plays, no text is asked for
  BUSY, //!< too many at once
  NOT_THAT, //!< it is not one of what may be named, or not a value that it takes
};

inline const char* ResultName(Result result)
{
  switch (result)
  {
    case Result::DONE:
      return "done";
    case Result::LEVEL:
      return "level";
    case Result::WINDOW:
      return "window";
    case Result::QUESTION:
      return "question";
    case Result::NOTHING:
      return "nothing";
    case Result::NOT_THAT:
      return "not";
    case Result::BUSY:
      break;
  }
  return "busy";
}

/*!
 * \brief How far the volume may go up at once, whatever is asked: a finger that slips on a phone in another room is not
 *        heard at once. Down, always all of it. In hundredths of the volume; the phones share it.
 */
class CVolumeLimit
{
public:
  static constexpr double PER_SECOND = 12.0;
  static constexpr double AT_ONCE = 8.0;

  //! \param now a clock in ms that goes forward
  //! \return the volume to set, from is the one that there is
  double Allow(int64_t now, double from, double to)
  {
    m_left = std::min(AT_ONCE, m_left + PER_SECOND * static_cast<double>(std::max<int64_t>(0, now - m_when)) / 1000.0);
    m_when = now;
    if (to <= from)
      return std::max(0.0, to);
    const double up = std::min({to - from, m_left, 100.0 - from});
    m_left -= std::max(0.0, up);
    return from + std::max(0.0, up);
  }

private:
  double m_left{AT_ONCE};
  int64_t m_when{0};
};

} // namespace HADESWEB
