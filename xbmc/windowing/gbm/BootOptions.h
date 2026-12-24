/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/lib/ISettingCallback.h"
#include "windowing/gbm/drm/BootOption.h"
#include "windowing/gbm/drm/HdrPacketAsk.h"

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class CSetting;

namespace KODI::WINDOWING::GBM
{

class CDRMConnector;

/*!
 * Hades: the settings of the kernel options of the boot menus (drm/BootOption.h): which one the
 * connector of the output names, what the boot menus say of it, and changing it there when the
 * setting is changed.
 */
class CBootOptions : public ISettingCallback
{
public:
  CBootOptions() = default;
  ~CBootOptions() override;

  //! The callbacks of the settings (once the settings are there); and taken away again
  void Register();
  void Unregister();

  //! When the output is read: the option that its connector names, what the boot menus say of it
  //! (the setting is set to that, and its default to what the card has by itself), and what the
  //! running kernel has; all of it in kodi.log
  void Read(CDRMConnector& connector);

  //! The setting is offered on the output that Kodi uses
  bool Offers(std::string_view setting) const;

  //! What the card of the output that Kodi uses does with the option where nobody chose
  bool ByItself() const { return m_byItself; }

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  //! A video of the ordinary output ended: where there is something to ask about HDR over the HDMI
  //! port of this Intel graphics (drm/HdrPacketAsk.h), the question is posted, for the menus
  //! \param display the display, by its EDID; empty: not known
  void VideoEnded(const HDR_PACKET::Film& film, const std::string& display);
  //! ... and asked there (the application thread, between two frames)
  void AskHdr(HDR_PACKET::Ask ask, const std::string& display);

  //! Runs a program of the system without a shell, in the C locale and with only its own PATH; its
  //! exit status (-1: it could not be run or did not end normally), and what it wrote on its output
  //! and on its errors
  static int Run(const std::vector<std::string>& arguments,
                 std::string& output,
                 std::string& errors);

private:
  //! The setting of the option shows on or off, without acting on it; its default is what the card
  //! does by itself, so that a reset of the settings goes back to that
  void Show(const BOOT_OPTION::Option& option, bool on, bool byItself);
  //! What the boot menus say of the option now
  static BOOT_OPTION::State Ask(const BOOT_OPTION::Option& option, std::string& said);

  std::atomic<const BOOT_OPTION::Option*> m_offered{nullptr};
  std::atomic<bool> m_byItself{false};
  std::string m_display; //!< the last display that VideoEnded() was told
  bool m_registered{false};
};

} // namespace KODI::WINDOWING::GBM
