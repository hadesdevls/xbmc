/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace KODI
{
// (not "BLURAY": that is libbluray's handle, a global name, and DVDInputStreamBluray.cpp uses
// namespace KODI)
namespace BLURAYJAVA
{

/*!
 * \brief What stands between a Blu-ray disc and its Java (BD-J) menus.
 *
 * The Java code of a disc never runs in Kodi. libbluray hands a disc with BD-J titles over to
 * the BD-J service of the system, hades-bdj: a process of its own for each disc, which runs the
 * menus in the Java runtime that comes with the system, sees the disc only through Kodi, and
 * ends with it. libbluray says whether it can hand discs over (BLURAY_DISC_INFO::bdj_handled);
 * where it cannot, the files and the socket of the service say why. Nothing has to be installed:
 * the add-on "JRE for BD-J menus" (tools.jre.zulu) of LibreELEC's repository is not used.
 */
enum class BdjState
{
  READY, //!< libbluray can hand BD-J discs to the service
  NO_SERVICE, //!< the system has no BD-J service: its program or its Java runtime is missing
  NO_JAR, //!< the Java part of this libbluray version is missing
  SERVICE_NOT_RUNNING, //!< the service is installed, and its socket is not there
  UNAVAILABLE, //!< the service is there, and libbluray says that it cannot run BD-J
  START_FAILED, //!< libbluray reported a BD-J error (BD_ERROR_BDJ) on a disc it handed over
};

//! The program of the BD-J service, which runs the Java code of one disc
inline constexpr std::string_view SERVICE_PROGRAM = "/usr/lib/hades-bdj/hades-bdj-host";
//! Its Java runtime (JAVA_HOME of the service), with its "release" file
inline constexpr std::string_view SERVICE_RUNTIME = "/usr/lib/hades-bdj/jre";
//! The socket that systemd listens on for the service (hades-bdj.socket)
inline constexpr std::string_view SERVICE_SOCKET = "/run/hades-bdj/bdj.sock";
//! What libbluray reads instead of SERVICE_SOCKET, for tests
inline constexpr std::string_view SERVICE_SOCKET_ENV = "LIBBLURAY_BDJ_HOST_SOCKET";
//! Where libbluray finds the Java part of its own version (../share/java beside the library)
inline constexpr std::string_view JAR_FOLDER = "/usr/share/java";
//! The setting of BD-Live, the Internet for the Java of a disc (off by default)
inline constexpr std::string_view BDLIVE_SETTING = "bluray.hadesbdlive";
/*!
 * \brief What discs with BD-Live keep from one time they are played to the next (their binding
 *        unit data area: what they download, and files of their own): a file system of 1 GiB at
 *        most in this file, which hades-bdj-buda.service mounts for the BD-J service with BD-Live
 *        (noexec), sparse: it takes on /storage about what was written. Without it, nothing is kept.
 */
inline constexpr std::string_view BDLIVE_KEPT_FILE = "/storage/.cache/hades-bdlive/buda.img";
//! The program that makes, mounts and deletes it: "clear" exits 0 when it deleted it, 2 when a
//! disc with BD-Live is open (nothing deleted)
inline constexpr std::string_view BDLIVE_KEPT_PROGRAM = "/usr/lib/hades-bdj/hades-bdj-buda";
//! The setting (an action) that deletes it
inline constexpr std::string_view BDLIVE_CLEAR_SETTING = "bluray.hadesbdliveclear";
//! The Java runtime add-on of LibreELEC's repository, no longer used
inline constexpr std::string_view JRE_ADDON_ID = "tools.jre.zulu";
/*!
 * \brief Whether the BD-J service of this build lets the Java of a disc reach the Internet when
 *        BD-Live is on: with it on, libbluray hands the disc to hades-bdj-net@.service, which
 *        reaches IPv4 addresses of the Internet only, with names resolved by Kodi's libbluray.
 */
inline constexpr bool SERVICE_HAS_NETWORK = true;

struct BdjFacts
{
  bool bdjHandled = false; //!< BLURAY_DISC_INFO::bdj_handled
  bool programPresent = false; //!< SERVICE_PROGRAM is there
  bool runtimePresent = false; //!< the "release" file of SERVICE_RUNTIME is there
  bool jarPresent = false; //!< both jars of this libbluray version are in JAR_FOLDER
  bool socketPresent = false; //!< the socket of the service is there
  std::string socketPath; //!< the socket that libbluray uses
  std::string javaVersion; //!< JAVA_VERSION of the runtime's "release" file, empty when not known
  bool bdLive = false; //!< BD-Live is on (BDLIVE_SETTING)
};

//! The two jars of a libbluray version: libbluray-j2se-<version>.jar and libbluray-awt-j2se-...
inline std::string JarPath(std::string_view version, bool awt)
{
  return std::string(JAR_FOLDER) + (awt ? "/libbluray-awt-j2se-" : "/libbluray-j2se-") +
         std::string(version) + ".jar";
}

inline BdjState DecideBdj(const BdjFacts& facts)
{
  if (facts.bdjHandled)
    return BdjState::READY;
  if (!facts.programPresent || !facts.runtimePresent)
    return BdjState::NO_SERVICE;
  if (!facts.jarPresent)
    return BdjState::NO_JAR;
  if (!facts.socketPresent)
    return BdjState::SERVICE_NOT_RUNNING;
  return BdjState::UNAVAILABLE;
}

//! The text for the user: {core string, its translation in Estuary}; {0, 0} when there is none
struct BdjMessageIds
{
  unsigned int core;
  unsigned int estuary;
};

inline BdjMessageIds BdjMessage(BdjState state)
{
  switch (state)
  {
    case BdjState::NO_SERVICE:
      return {59866, 52119};
    case BdjState::SERVICE_NOT_RUNNING:
      return {59867, 52120};
    case BdjState::UNAVAILABLE:
      return {59868, 52121};
    case BdjState::NO_JAR:
      return {59869, 52122}; // {0}: the version of libbluray
    case BdjState::START_FAILED:
      return {59885, 52298};
    case BdjState::READY:
      break;
  }
  return {0, 0};
}

//! One line for kodi.log: what was found, or what is missing and why
inline std::string DescribeBdj(BdjState state, const BdjFacts& facts, std::string_view version)
{
  const std::string lib = "libbluray " + std::string(version);
  const std::string socket =
      facts.socketPath.empty() ? std::string(SERVICE_SOCKET) : facts.socketPath;
  const auto there = [](bool present) { return present ? " is there" : " is missing"; };
  switch (state)
  {
    case BdjState::READY:
      return "Blu-ray Java menus can run: " + lib +
             " hands a disc with Java titles to the BD-J service (socket " + socket +
             "), which runs them in its own Java runtime (" + std::string(SERVICE_RUNTIME) +
             ", Java " +
             (facts.javaVersion.empty() ? std::string("of a version not known")
                                        : facts.javaVersion) +
             "), never in Kodi; BD-Live, the Internet for the Java of a disc (setting " +
             std::string(BDLIVE_SETTING) + "): " +
             (!facts.bdLive ? std::string("off")
              : SERVICE_HAS_NETWORK
                  ? std::string("on, to the Internet only")
                  : std::string("on in the settings, but the BD-J service of this build has no "
                                "network, so the Java of a disc does not reach the Internet"));
    case BdjState::NO_SERVICE:
      return "Blu-ray Java menus cannot run: this system has no BD-J service (" +
             std::string(SERVICE_PROGRAM) + there(facts.programPresent) + ", " +
             std::string(SERVICE_RUNTIME) + "/release" + there(facts.runtimePresent) + ")";
    case BdjState::NO_JAR:
      return "Blu-ray Java menus cannot run: the BD-J service is there, but " +
             JarPath(version, false) + " and " + JarPath(version, true) +
             " are not both there; " + lib + " runs only the Java part of its own version";
    case BdjState::SERVICE_NOT_RUNNING:
      return "Blu-ray Java menus cannot run: the BD-J service is installed, but its socket " +
             socket + " is not there (hades-bdj.socket is not running)";
    case BdjState::UNAVAILABLE:
      return "Blu-ray Java menus cannot run: the BD-J service is installed and its socket " +
             socket + " is there, and " + lib +
             " says that it cannot hand discs to it (its lines above say why)";
    case BdjState::START_FAILED:
      return "Blu-ray Java menus did not start: " + lib +
             " handed the disc to the BD-J service and reported a BD-J error (its lines above "
             "say which)";
  }
  return {};
}

//! What libbluray answered, with the rest of the facts gathered from this system
struct BdjReport
{
  BdjState state = BdjState::NO_SERVICE;
  BdjFacts facts;
  std::string version; //!< of the libbluray that runs
};

/*!
 * \brief Gather the facts, decide, and say it in kodi.log (info when menus can run, warning when
 *        not). Says once, too, that the add-on "JRE for BD-J menus" is not used where it is
 *        installed.
 * \param where Who asks, for the log line
 */
BdjReport ReportBdj(bool bdjHandled, std::string_view where);

//! The message for the user (empty for READY), in the language of the GUI where Estuary has it
std::string BdjUserText(const BdjReport& report);

//! A notification with that message (nothing for READY)
void NotifyBdj(const BdjReport& report);

/*!
 * \brief libbluray reported a BD-J error (BD_ERROR_BDJ) on a disc that was opened with this
 *        report: say it in kodi.log, and tell the user why where Kodi knows. A report that said
 *        the menus can run becomes START_FAILED; one that said why not is told as it is.
 */
void ReportBdjError(const BdjReport& opened, std::string_view where);

//! The space that what discs with BD-Live keep takes on /storage, in bytes; 0 when nothing is kept
uint64_t BDLiveKeptBytes();

/*!
 * \brief "Delete what BD-Live discs keep" (BDLIVE_CLEAR_SETTING): says how much is kept, asks, and
 *        deletes it with BDLIVE_KEPT_PROGRAM, which refuses while a disc with BD-Live is open
 */
void ClearBDLiveKept();

} // namespace BLURAYJAVA
} // namespace KODI
