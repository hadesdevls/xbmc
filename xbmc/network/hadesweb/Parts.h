/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Actions.h"
#include "Channel.h"
#include "History.h"
#include "Orders.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class CFileItem;
class CVariant;

/*!
 * \file
 * \brief Hades: what a phone has of Kodi, part by part ("Hades in your browser"). Each part carries out its orders,
 *        that CHadesWeb has checked already against the permission of the phone and what the TV shows, and says what the
 *        phones are told of it. All on the application thread.
 */
namespace HADESWEB::PARTS
{

/*!
 * \brief The answer to an order, once: the first one counts, and an order that nobody answers was for nothing. Any
 *        thread
 *
 * An order that may open something on the TV is answered before: what is opened may not return until it is closed.
 */
class CAnswer
{
public:
  using Give = std::function<void(Result, Bytes&&, CChannel::What)>;
  explicit CAnswer(Give give);

  void operator()(Result result) const;
  //! ... with data, in JSON or as they are
  void operator()(const CVariant& data) const;
  void Data(std::string&& data) const;
  void Picture(Bytes&& image) const;

private:
  struct State;
  std::shared_ptr<State> m_state;
};

//! A part of what the phones that may, are told: its name, from which permission on, and what it is
using Tell = std::function<void(const char* name, Level least, const CVariant& what)>;

std::string Text(uint32_t id);
std::string Json(const CVariant& value);
int64_t Clock(); //!< ms, steady
//! Later, on the application thread; never waited for
void OnApplication(std::function<void()> what);

/*!
 * \brief What takes long, a piece at a time on the application thread, which draws the film too: `piece` works for a
 *        moment (PIECE_MS) and returns whether there is more; the next one is of another frame
 */
void InPieces(std::function<bool()> piece);
constexpr int64_t PIECE_MS = 2;

//! What was changed from here, of the settings and of the picture
CHistory& History();
//! Puts back (-1), or does again (1), what was changed last
void Step(int way, const CAnswer& answer);

// ---- the settings of the picture, the sound and the subtitles (WebSettings.cpp)
void Settings(const Order& order, const CAnswer& answer);
void TellSettings(const Tell& tell);
//! Whether each of them [name, value] is one that a phone may change, and a value that it takes
Result CheckSettings(const std::vector<std::pair<std::string, std::string>>& values);
//! Changes them, once checked. It may not return until somebody at the TV answers
void PutSettings(const std::vector<std::pair<std::string, std::string>>& values, bool remember);
//! Its value now, only of those that are offered
std::optional<std::string> SettingValue(const std::string& id);
std::string SettingName(const std::string& id);
//! All that the page is told of it, whether the TV shows it now or not
CVariant SettingTold(const std::string& id);
//! The same of one that a picture profile gives, also where it is only of the profiles ("only")
CVariant ControlTold(const std::string& id);
void StopSettings();
//! What is asked at the TV about a setting that may leave the screen black: Op::SETTING_KEEP
Result KeepSetting(bool keep);
//! Asks that at the TV and on the phone, once what it is about was changed: no answer in fifteen seconds is a no. With no
//! name it is about several of them, or, as "safe", about what there was before the safe picture
bool LooksWell(const std::string& id, const std::string& name);
bool OnTrial();
//! They were changed by another part: the page reads them again, and they are saved
void SettingsChanged();

// ---- the film that plays: its tracks, its subtitles, and when it all goes to sleep (WebFilm.cpp)
void Film(const Order& order, const CAnswer& answer);
void TellFilm(const Tell& tell);
void StopFilm();

// ---- what there is to watch, and what comes next (WebLibrary.cpp)
void Library(const Order& order, const CAnswer& answer);
void TellLibrary(const Tell& tell);
void StopLibrary();
//! Its label without the marks of the skins; a file that nobody gave a title, without what its name ends in
std::string LabelOf(const CFileItem& item);
//! What the picture of an item goes by, so that a phone knows when it is another; empty: it has none that is known
std::string PictureName(const CFileItem& item);
//! It, as a JPEG so wide, away from the application thread. \param wide the one that lies down, if there is
void GivePicture(const CFileItem& item, bool wide, uint32_t most, const CAnswer& answer);
//! That of what plays, which a phone shows from side to side: from what Kodi keeps of it, at once, and from the original
//! as soon as it is here
void GiveCover(const CFileItem& item, const CAnswer& answer);
//! PictureName(), and another name when GiveCover() has the original: whoever has the first one asks again
std::string CoverName(const CFileItem& item);

// ---- the picture: what is tried, the profiles, the analyser, the signal (WebPicture.cpp)
void Picture(const Order& order, const CAnswer& answer);
void TellPicture(const Tell& tell);
void StopPicture();
//! What the analyser sees, once there is something newer than what the page has; or that there is nothing new, soon. Any
//! thread, and none of them waits
void Live(const LiveAsk& ask, const CAnswer& answer);
//! What was tried and undone, or the other way round
Result TryAgain(const std::string& id, const std::string& value);
//! Whether one of the two tries beside each other has that value, also the one that is not on now
bool OnASide(const std::string& id, int value);
//! In History(), the text of all the profiles before and after
constexpr const char* PROFILES_CHANGED = "videoscreen.hadesprofilestext";
Result ProfilesAgain(const std::string& text);
//! The profile with that name for the video that plays; empty: as the rules say
Result ChooseProfile(const std::string& name);

// ---- the sound: the equalizer (WebSound.cpp), the correction of the room, with the files that a phone brings
// (WebRoom.cpp), and the speakers: a sound in each one, its level, its distance and its bass (WebSpeakers.cpp)
void Sound(const Order& order, const CAnswer& answer);
void TellSound(const Tell& tell);
void Room(const Order& order, const CAnswer& answer);
void TellRoom(const Tell& tell);
void StopRoom();
void Speakers(const Order& order, const CAnswer& answer);
void TellSpeakers(const Tell& tell);
void StopSpeakers();

// ---- a screen that shows nothing, and the safe picture (WebScreen.cpp)
void Screen(const Order& order, const CAnswer& answer);
void TellScreen(const Tell& tell);
void StopScreen();
//! Asks at the TV what is to be done with the safe picture, if it is there: with the page off too
void AskSafe();
//! ... and what plays began, or ended
void FilmBegins();
void FilmEnds();

// ---- the PC: how it is, its log, its report, the phones and what is new (WebPc.cpp)
void Pc(const Order& order, const CAnswer& answer);
void TellPc(const Tell& tell);
void StopPc();

// ---- the projector: its own controls, and what goes with each kind of film (WebProjector.cpp)
void Projector(const Order& order, const CAnswer& answer);
void TellProjector(const Tell& tell);

// ---- the calibration of the display, made with a meter: its files, for each kind of film (WebCalibration.cpp)
void Calibration(const Order& order, const CAnswer& answer);
void TellCalibration(const Tell& tell);
void StopCalibration();
//! In History(), which ones were in use before and after
constexpr const char* CALIBRATION_CHANGED = "videoscreen.hadeslut3dfiles";
Result CalibrationAgain(const std::string& text);
//! What a setting has for one of its files, and the file that it has; empty: it is none of them
std::string CalibrationPath(const std::string& name);
std::string CalibrationName(const std::string& path);

// ---- the display, calibrated with a colour meter: the guide of the TV (WebMeter.cpp)
void Meter(const Order& order, const CAnswer& answer);
void TellMeter(const Tell& tell);

// ---- the picture by hand: what corrects the display, and the curves (WebHand.cpp)
void Hand(const Order& order, const CAnswer& answer);
//! It is another number where any of it is another thing: the page asks again
int HandIs();
//! In History(), what the display was corrected with before and after, and the text of the curves
constexpr const char* HAND_CHANGED = "videoscreen.hadeshand";
constexpr const char* CURVES_CHANGED = "videoscreen.hadescurves";
Result HandAgain(const std::string& text);
Result CurvesAgain(const std::string& text);
//! The curve that is being drawn in the film, if any, is kept with those that are saved: what is saved next names it
Result KeepTriedCurve();

// ---- several values at once, by hand or at an hour (WebMoments.cpp)
void StartMoments();
void Moments(const Order& order, const CAnswer& answer);
void TellMoments(const Tell& tell);
void StopMoments();

} // namespace HADESWEB::PARTS
