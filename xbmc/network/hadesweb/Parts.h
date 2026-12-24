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
//! It, as a small JPEG, away from the application thread. \param wide the one that lies down, if there is
void GivePicture(const CFileItem& item, bool wide, uint32_t most, const CAnswer& answer);

} // namespace HADESWEB::PARTS
