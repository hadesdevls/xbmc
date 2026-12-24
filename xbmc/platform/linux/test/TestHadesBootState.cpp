/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/linux/HadesBootState.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::PLATFORM::LINUX::HADESBOOT;

namespace
{
// what hades-bootnext status said in its host test for the PC of the user (Windows first, Hades on a USB SSD)
constexpr const char* ASUS = "uefi=yes\n"
                             "current=0003\n"
                             "current_name=UEFI: HIKSEMI, Partition 1\n"
                             "order=0000 0003 0001 0002 0004\n"
                             "next=0000\n"
                             "next_name=Windows Boot Manager\n"
                             "windows=0000\n"
                             "windows_name=Windows Boot Manager\n"
                             "writable=yes\n";

const std::string SUM_A(64, 'a');
const std::string SUM_1(64, '1');

// a PC as ASUS with other systems, each on a line "other=" with this value
BootState With(const std::vector<std::string>& others)
{
  std::string text = ASUS;
  for (const std::string& other : others)
    text += "other=" + other + "\n";
  return ParseBootState(text);
}
} // namespace

TEST(TestHadesBootState, PcOfTheUser)
{
  const BootState s = ParseBootState(ASUS);
  EXPECT_TRUE(s.known);
  EXPECT_TRUE(s.uefi);
  EXPECT_TRUE(s.writable);
  EXPECT_EQ(s.current, "0003");
  EXPECT_EQ(s.currentName, "UEFI: HIKSEMI, Partition 1");
  EXPECT_EQ(s.windows, "0000");
  EXPECT_EQ(s.next, "0000");
  EXPECT_TRUE(OffersWindows(s));
  const std::string said = Describe(s);
  EXPECT_NE(said.find("'Restart into Windows' is shown (Windows comes first in the boot order)"),
            std::string::npos)
      << said;
  EXPECT_NE(said.find("this start came from Boot0003 \"UEFI: HIKSEMI, Partition 1\""),
            std::string::npos)
      << said;
}

TEST(TestHadesBootState, HadesFirstWithLinesOfWindows)
{
  const BootState s =
      ParseBootState("uefi=yes\r\ncurrent=0005\r\nnext=0005\r\nwindows=0000\r\nwritable=yes\r\n");
  EXPECT_EQ(s.next, "0005");
  EXPECT_TRUE(OffersWindows(s));
  EXPECT_EQ(Describe(s).find("too"), std::string::npos);
}

TEST(TestHadesBootState, NotOffered)
{
  EXPECT_FALSE(OffersWindows(ParseBootState("")));
  EXPECT_FALSE(ParseBootState("").known);
  EXPECT_NE(Describe(ParseBootState("")).find("not asked"), std::string::npos);
  const BootState bios = ParseBootState("uefi=no\n");
  EXPECT_TRUE(bios.known);
  EXPECT_FALSE(OffersWindows(bios));
  EXPECT_NE(Describe(bios).find("did not start by UEFI"), std::string::npos);
  EXPECT_FALSE(OffersWindows(ParseBootState("uefi=yes\nwindows=\nwritable=yes\n")));
  EXPECT_NE(
      Describe(ParseBootState("uefi=yes\nwindows=\nwritable=yes\n")).find("no entry of Windows"),
      std::string::npos);
  const BootState ro = ParseBootState("uefi=yes\nwindows=0000\nwritable=no\n");
  EXPECT_FALSE(OffersWindows(ro));
  EXPECT_NE(Describe(ro).find("cannot be written"), std::string::npos);
  EXPECT_FALSE(OffersWindows(ParseBootState("uefi=yes\nwindows=000c\nwritable=yes\n")));
  EXPECT_FALSE(OffersWindows(ParseBootState("uefi=yes\nwindows=00000\nwritable=yes\n")));
  EXPECT_FALSE(OffersWindows(ParseBootState("windows=0000\nwritable=yes\n")));
  // (a line without "=" or with nothing before it is no line of the helper)
  EXPECT_FALSE(ParseBootState("uefi yes\n=0000\n").known);
}

TEST(TestHadesBootState, LongNamesAreCut)
{
  const BootState s = ParseBootState("windows_name=" + std::string(500, 'x') + "\n");
  EXPECT_EQ(s.windowsName.size(), 120u);
}

TEST(TestHadesBootState, AnswerOfTheHelper)
{
  SetResult r = ParseSetResult("bootnext=0000\n", 0);
  EXPECT_TRUE(r.done);
  EXPECT_EQ(r.bootNext, "0000");
  EXPECT_TRUE(ParseSetResult("bootnext=000C\n", -1).done);
  r = ParseSetResult("bootnext=0000\n", 1);
  EXPECT_FALSE(r.done);
  EXPECT_EQ(r.error, "exit 1");
  r = ParseSetResult("error=read-only\n", 1);
  EXPECT_FALSE(r.done);
  EXPECT_EQ(r.error, "read-only");
  r = ParseSetResult("", 0);
  EXPECT_FALSE(r.done);
  EXPECT_EQ(r.error, "no answer");
  EXPECT_FALSE(ParseSetResult("bootnext=none\n", 0).done);
  EXPECT_FALSE(ParseSetResult("bootnext=0000\nerror=not-written\n", 0).done);
  EXPECT_FALSE(ParseSetResult("bootnext=0000\n", 128).done);
}

TEST(TestHadesBootState, AnswerBeforeReboot)
{
  using O = KeepResult::Outcome;
  KeepResult r = ParseKeepResult("bootnext=0003\n", 0);
  EXPECT_EQ(r.outcome, O::SET);
  EXPECT_EQ(r.entry, "0003");
  EXPECT_NE(Describe(r).find("comes back to this system: BootNext=0003"), std::string::npos);
  EXPECT_EQ(ParseKeepResult("bootnext=0003\n", -1).outcome, O::SET);
  EXPECT_EQ(ParseKeepResult("bootnext=none\n", 0).outcome, O::ALREADY);
  r = ParseKeepResult("bootnext=none\nkept=0000\n", 0);
  EXPECT_EQ(r.outcome, O::CHOSEN);
  EXPECT_EQ(r.entry, "0000");
  EXPECT_NE(Describe(r).find("chosen already (BootNext=0000)"), std::string::npos);
  r = ParseKeepResult("error=no-current-entry\n", 1);
  EXPECT_EQ(r.outcome, O::NO_CURRENT);
  EXPECT_NE(Describe(r).find("started by BIOS; nothing written"), std::string::npos);
  r = ParseKeepResult("error=not-written\n", 1);
  EXPECT_EQ(r.outcome, O::FAILED);
  EXPECT_NE(Describe(r).find("(not-written)"), std::string::npos);
  EXPECT_EQ(ParseKeepResult("bootnext=0003\n", 1).outcome, O::FAILED);
  EXPECT_EQ(ParseKeepResult("", 0).outcome, O::FAILED);
  EXPECT_EQ(ParseKeepResult("", 0).error, "no answer");
  EXPECT_EQ(ParseKeepResult("sh: can't open\n", 127).error, "exit 127");
  EXPECT_EQ(ParseKeepResult("bootnext=none\nkept=junk\n", 0).outcome, O::FAILED);
}

TEST(TestHadesBootState, OtherSystems)
{
  const BootState s = With({"0004|" + SUM_A + "|yes|SteamOS",
                            "0007|" + SUM_1 + "|ask|Fedora (\\EFI\\fedora\\shimx64.efi)"});
  ASSERT_EQ(s.others.size(), 2u);
  EXPECT_EQ(s.others[0].number, "0004");
  EXPECT_EQ(s.others[0].sum, SUM_A);
  EXPECT_TRUE(s.others[0].allowed);
  EXPECT_EQ(s.others[0].name, "SteamOS");
  EXPECT_EQ(s.others[1].number, "0007");
  EXPECT_EQ(s.others[1].sum, SUM_1);
  EXPECT_FALSE(s.others[1].allowed);
  EXPECT_EQ(s.others[1].name, "Fedora (\\EFI\\fedora\\shimx64.efi)");
  EXPECT_TRUE(OffersOthers(s));
  EXPECT_TRUE(OffersWindows(s));
  EXPECT_EQ(DescribeOthers(s),
            "'Restart into another system' is shown: Boot0004 \"SteamOS\", Boot0007 \"Fedora "
            "(\\EFI\\fedora\\shimx64.efi)\" (allowed at the PC first)");
  // (Windows is offered as before, and says nothing of them)
  EXPECT_EQ(Describe(s), Describe(ParseBootState(ASUS)));
}

TEST(TestHadesBootState, OtherSystemsNotOffered)
{
  const std::string steam = "0004|" + SUM_A + "|yes|SteamOS";
  EXPECT_FALSE(OffersOthers(With({})));
  EXPECT_NE(DescribeOthers(With({})).find("is not shown"), std::string::npos);
  EXPECT_FALSE(OffersOthers(ParseBootState("uefi=yes\nwritable=no\nother=" + steam + "\n")));
  EXPECT_FALSE(OffersOthers(ParseBootState("uefi=no\nwritable=yes\nother=" + steam + "\n")));
  EXPECT_TRUE(OffersOthers(ParseBootState("uefi=yes\nwritable=yes\nother=" + steam + "\n")));
  // (each of these lines is not one of the helper, or says that it cannot be set)
  for (const std::string& line : std::vector<std::string>{
           "0004|" + SUM_A + "|no|SteamOS", "0004|" + SUM_A + "|YES|SteamOS",
           "0004|" + SUM_A + "||SteamOS", "0004|" + SUM_A + "|yes|", "0004|" + SUM_A + "|yes",
           "004|" + SUM_A + "|yes|SteamOS", "000a|" + SUM_A + "|yes|SteamOS",
           "0004|" + SUM_A + "a|yes|SteamOS", "0004|" + SUM_A.substr(1) + "|yes|SteamOS",
           "0004|" + std::string(64, 'A') + "|yes|SteamOS",
           "0004|" + SUM_A.substr(1) + "g|yes|SteamOS", "0004;id|" + SUM_A + "|yes|SteamOS",
           "0004|$(reboot)" + SUM_A.substr(9) + "|yes|SteamOS", "0004", "|||", ""})
    EXPECT_TRUE(With({line}).others.empty()) << line;
  // (and one of them does not hide the next)
  EXPECT_EQ(With({"0004", steam}).others.size(), 1u);
}

TEST(TestHadesBootState, NamesOfOtherSystems)
{
  // a name is text, never markup of a label; one without its end cut, as every value
  EXPECT_EQ(With({"0004|" + SUM_A + "|yes|[B]Steam[CR]OS"}).others.at(0).name, "(B)Steam(CR)OS");
  EXPECT_EQ(With({"0004|" + SUM_A + "|yes|a=b|c"}).others.at(0).name, "a=b|c");
  EXPECT_EQ(With({"0004|" + SUM_A + "|yes|" + std::string(500, 'x')}).others.at(0).name.size(),
            120u);
}

TEST(TestHadesBootState, WordsForAnotherSystem)
{
  OtherSystem system{"0004", SUM_A, true, "SteamOS"};
  EXPECT_EQ(ArgumentsForOther(system), "other 0004 " + SUM_A);
  system.allowed = false;
  EXPECT_EQ(ArgumentsForOther(system), "allow 0004 " + SUM_A);
  // (nothing is run for a number or a SHA-256 that is not one, and the name is never in the words)
  EXPECT_EQ(ArgumentsForOther({"4; reboot", SUM_A, true, "SteamOS"}), "");
  EXPECT_EQ(ArgumentsForOther({"", SUM_A, true, "SteamOS"}), "");
  EXPECT_EQ(ArgumentsForOther({"0004", "", true, "SteamOS"}), "");
  EXPECT_EQ(ArgumentsForOther({"0004", SUM_A.substr(1) + ";", true, "SteamOS"}), "");
  EXPECT_EQ(ArgumentsForOther({"0004", SUM_A + "\n", true, "SteamOS"}), "");
}

TEST(TestHadesBootState, AnswerForAnotherSystem)
{
  OtherSystem system{"0004", SUM_A, true, "SteamOS"};
  EXPECT_TRUE(ParseOtherResult("bootnext=0004\n", 0, system).done);
  EXPECT_TRUE(ParseOtherResult("bootnext=0004\n", -1, system).done);
  SetResult r = ParseOtherResult("bootnext=0007\n", 0, system);
  EXPECT_FALSE(r.done);
  EXPECT_EQ(r.error, "answered for Boot0007");
  EXPECT_FALSE(ParseOtherResult("request=0004\n", 0, system).done);
  EXPECT_FALSE(ParseOtherResult("bootnext=0004\n", 1, system).done);
  r = ParseOtherResult("error=not-allowed\n", 1, system);
  EXPECT_FALSE(r.done);
  EXPECT_EQ(r.error, "not-allowed");
  system.allowed = false;
  EXPECT_TRUE(ParseOtherResult("request=0004\n", 0, system).done);
  // (a next start that was set is not a request that was left: the PC would not ask)
  EXPECT_FALSE(ParseOtherResult("bootnext=0004\n", 0, system).done);
  EXPECT_FALSE(ParseOtherResult("request=0004\nerror=not-written\n", 0, system).done);
  EXPECT_FALSE(ParseOtherResult("", 0, system).done);
}

TEST(TestHadesBootState, EntrySums)
{
  EXPECT_TRUE(IsEntrySum(SUM_A));
  EXPECT_TRUE(IsEntrySum("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
  EXPECT_FALSE(IsEntrySum(""));
  EXPECT_FALSE(IsEntrySum(SUM_A.substr(1)));
  EXPECT_FALSE(IsEntrySum(SUM_A + "a"));
  EXPECT_FALSE(IsEntrySum(std::string(64, 'F')));
  EXPECT_FALSE(IsEntrySum(std::string(64, 'g')));
  EXPECT_FALSE(IsEntrySum(std::string(63, 'a') + "\n"));
}

TEST(TestHadesBootState, EntryNumbers)
{
  EXPECT_TRUE(IsEntryNumber("0000"));
  EXPECT_TRUE(IsEntryNumber("FFFF"));
  EXPECT_TRUE(IsEntryNumber("0A1B"));
  EXPECT_FALSE(IsEntryNumber("0a1b"));
  EXPECT_FALSE(IsEntryNumber("000"));
  EXPECT_FALSE(IsEntryNumber("00000"));
  EXPECT_FALSE(IsEntryNumber("00G0"));
  EXPECT_FALSE(IsEntryNumber(""));
}

TEST(TestHadesBootState, AskAtStart)
{
  const BootState windows = ParseBootState(ASUS);
  const BootState steam = With({"0001|" + SUM_A + "|ask|SteamOS"});
  EXPECT_EQ(AskAtStart(true, true, false, windows), StartQuestion::ASK);
  EXPECT_EQ(AskAtStart(true, true, false, steam), StartQuestion::ASK);
  // off is off, whatever else there is
  EXPECT_EQ(AskAtStart(false, true, false, steam), StartQuestion::OFF);
  EXPECT_EQ(AskAtStart(false, false, true, BootState{}), StartQuestion::OFF);
  // Kodi alone was started again, or the restart was asked from this system
  EXPECT_EQ(AskAtStart(true, false, false, steam), StartQuestion::NOT_FIRST);
  EXPECT_EQ(AskAtStart(true, true, true, steam), StartQuestion::RESTARTED);
  // nothing to choose: no other system, a start by BIOS, or a firmware that takes nothing
  EXPECT_EQ(AskAtStart(true, true, false, ParseBootState("uefi=yes\nwritable=yes\n")),
            StartQuestion::NO_OTHER);
  EXPECT_EQ(AskAtStart(true, true, false, ParseBootState("uefi=no\n")), StartQuestion::NO_OTHER);
  EXPECT_EQ(AskAtStart(true, true, false,
                       ParseBootState("uefi=yes\nwindows=0000\nwritable=no\nother=0001|" + SUM_A +
                                      "|yes|SteamOS\n")),
            StartQuestion::NO_OTHER);
}

TEST(TestHadesBootState, OnlyWhatComesBackLeavesANote)
{
  EXPECT_TRUE(ComesBack(ParseKeepResult("bootnext=0003\n", 0)));
  EXPECT_FALSE(ComesBack(ParseKeepResult("", 1)));
  KeepResult r;
  for (const auto& [outcome, back] :
       {std::pair{KeepResult::Outcome::SET, true}, {KeepResult::Outcome::ALREADY, true},
        {KeepResult::Outcome::CHOSEN, false}, {KeepResult::Outcome::NO_CURRENT, false},
        {KeepResult::Outcome::FAILED, false}})
  {
    r.outcome = outcome;
    EXPECT_EQ(ComesBack(r), back) << static_cast<int>(outcome);
  }
}
