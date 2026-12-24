/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesSpeakers.h"

#include "HadesPcmMenu.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Utils/AESpeakerTest.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogSlider.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUISliderControl.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/ISliderCallback.h"
#include "guilib/WindowIDs.h"
#include "threads/Thread.h"
#include "utils/Variant.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <thread>

using namespace std::chrono_literals;

namespace AE::SPEAKERS
{
namespace
{
using namespace SOUND::MENU;

constexpr std::array GROUPS{Group::FRONT, Group::CENTRE, Group::SIDE, Group::BACK};
constexpr std::array<unsigned int, 11> CUTS{40, 50, 60, 70, 80, 90, 100, 110, 120, 150, 200};

std::string LevelText(double db)
{
  return db == 0 ? "0 dB" : StringUtils::Format("{:+g} dB", db);
}

// As people measure it. The last one is what sound takes to go that far.
std::string DistanceText(double metres)
{
  return StringUtils::Format("{:.1f} m   {:.1f} ft   {:.1f} ms", metres, metres / 0.3048,
                             1000 * metres / METRES_PER_SECOND);
}

bool Playing()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsPlaying();
}

// The test sound, for as long as it lives.
class Voice : public CThread
{
public:
  Voice(std::vector<AEChannel> speakers, bool louder)
    : CThread("SpeakerTest"),
      m_speakers(std::move(speakers)),
      m_louder(louder)
  {
  }
  ~Voice() override { StopThread(); }
  void Play(AEChannel speaker)
  {
    m_wanted = speaker;
    if (!IsRunning())
      Create();
  }

private:
  void Process() override
  {
    PlayTest(m_speakers, m_louder,
             [this] { return m_bStop ? std::nullopt : std::optional(m_wanted.load()); });
  }

  const std::vector<AEChannel> m_speakers;
  const bool m_louder;
  std::atomic<AEChannel> m_wanted{AE_CH_NULL};
};

struct Slider : ISliderCallback
{
  explicit Slider(std::function<std::string(double)> what) : change(std::move(what)) {}
  void OnSliderChange(void*, CGUISliderControl* slider) override
  {
    if (slider)
      slider->SetTextValue(change(slider->GetFloatValue()));
  }
  std::function<std::string(double)> change;
};

bool BassMoves(const Choice& choice)
{
  return choice.on && choice.filters && choice.filters->MovesBass();
}

// The output opens with a subwoofer, or as it was, for what plays.
void OutputFor(const Choice& before, const Choice& now)
{
  if (BassMoves(before) != BassMoves(now))
    if (auto* engine = Engine())
      engine->OnSettingsChange();
}

struct Menu
{
  Session session;
  Control::State state{}; // As it was shown.
  std::vector<AEChannel> speakers{};

  SpeakerSet Now() const { return state.choice.filters ? *state.choice.filters : SpeakerSet{}; }

  std::string Title() const
  {
    return StringUtils::Format("{} ({})", Label(66703), state.place.name);
  }

  void Done(const std::optional<Control::Change>& change) const
  {
    if (!change)
      return;
    OutputFor(state.choice, change->choice);
    if (!Save<Trimmed>(*change))
      Say(Label(66703), Label(65819));
  }

  // Whoever changes something wants to hear it.
  std::optional<Control::Change> Set(const SpeakerSet& set, bool further = false) const
  {
    auto* control = Of<Trimmed>(session);
    if (!control)
      return {};
    return control->Set(state.session, state.place.key,
                        set.ChangesSound() ? Choice{std::make_shared<const SpeakerSet>(set), true}
                                           : Choice{},
                        further);
  }

  void Turn(bool on) const
  {
    if (auto* control = Of<Trimmed>(session))
      Done(control->Set(state.session, state.place.key, {state.choice.filters, on}));
  }

  void Undo() const
  {
    if (auto* control = Of<Trimmed>(session))
      Done(control->Undo(state.session, state.place.key));
  }

  // One after another, with its name.
  void Test(const std::vector<AEChannel>& which) const
  {
    auto* gui = CServiceBroker::GetGUI();
    auto* dialog =
        gui ? gui->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS)
            : nullptr;
    if (!dialog)
      return;
    if (Playing())
      return Say(Label(66718), Label(66720));
    Voice voice(speakers, Now().louder);
    dialog->SetHeading(CVariant{Label(66718)});
    dialog->SetLine(0, CVariant{SpeakerName(which.front())});
    dialog->SetLine(1, CVariant{std::string()});
    dialog->SetLine(2, CVariant{std::string()});
    dialog->ShowProgressBar(false);
    dialog->Open();
    for (const auto speaker : which)
    {
      voice.Play(speaker);
      dialog->SetLine(0, CVariant{SpeakerName(speaker)});
      const auto until = std::chrono::steady_clock::now() + 2500ms;
      while (std::chrono::steady_clock::now() < until && !dialog->IsCanceled() &&
             session == SessionNow())
      {
        dialog->Progress();
        std::this_thread::sleep_for(5ms);
      }
      if (dialog->IsCanceled())
        break;
    }
    dialog->Close();
  }

  // With the sound that it changes, heard at once.
  void Slide(AEChannel speaker, bool level) const
  {
    auto set = Now();
    auto how = set.Of(speaker);
    std::optional<Control::Change> last;
    Slider slider(
        [&](double value)
        {
          const auto before = how;
          if (level)
            how.db = std::round(value * 2) / 2 + 0.;
          else
            how.metres = std::round(value * 10) / 10;
          if (!(how == before))
          {
            set.Put(speaker, how);
            if (auto change = Set(set, last.has_value()))
              last = std::move(change);
          }
          return level ? LevelText(how.db) : DistanceText(how.metres);
        });
    Voice voice(speakers, set.louder);
    if (!Playing())
      voice.Play(speaker);
    const auto title =
        StringUtils::Format("{}   {}", SpeakerName(speaker), Label(level ? 66716 : 66717));
    if (level)
      CGUIDialogSlider::ShowAndGetInput(title, how.db, -MAX_DB, 0.5, MAX_DB, &slider, nullptr);
    else
      CGUIDialogSlider::ShowAndGetInput(title, how.metres, MIN_METRES, 0.1, MAX_METRES, &slider,
                                        nullptr);
    Done(last);
  }

  void Size(Group group) const
  {
    if (std::find(speakers.begin(), speakers.end(), AE_CH_LFE) == speakers.end())
      return Say(Title(), Label(66659));
    auto set = Now();
    auto& cut = set.cuts[static_cast<size_t>(group)];
    std::vector<unsigned int> cuts{0};
    cuts.insert(cuts.end(), CUTS.begin(), CUTS.end());
    if (std::find(cuts.begin(), cuts.end(), cut) == cuts.end())
      cuts.push_back(cut);
    std::vector<std::string> names;
    for (const auto one : cuts)
      names.push_back(one ? Label(66711, one) : Label(66710));
    const int chosen =
        Pick(Label(66712 + static_cast<uint32_t>(group)), names,
             static_cast<int>(std::find(cuts.begin(), cuts.end(), cut) - cuts.begin()));
    if (chosen < 0 || cuts[chosen] == cut)
      return;
    cut = cuts[chosen];
    Done(Set(set));
  }

  void One(AEChannel speaker)
  {
    int at = 0;
    while (Refresh())
    {
      const auto how = Now().Of(speaker);
      at = Select(SpeakerName(speaker),
                  {{Label(66716), LevelText(how.db)},
                   {Label(66717), DistanceText(how.metres)},
                   {Label(66718)}},
                  at);
      if (at < 0)
        return;
      if (at == 2)
        Test({speaker});
      else
        Slide(speaker, at == 0);
    }
  }

  bool Refresh()
  {
    const auto* control = Of<Trimmed>(session);
    if (!control)
      return false;
    auto now = control->Get();
    // (the sound has gone to another output: these are not its speakers)
    if (!state.place.key.empty() && now.place.key != state.place.key)
      return false;
    state = std::move(now);
    speakers = SpeakersOf(state.output);
    return true;
  }

  void Run()
  {
    std::string last;
    while (Refresh())
    {
      const auto set = Now();
      std::vector<Row> rows;
      std::vector<std::function<void()>> acts;
      const auto add = [&](Row row, std::function<void()> act)
      {
        rows.push_back(std::move(row));
        acts.push_back(std::move(act));
      };
      if (state.choice.filters)
      {
        const bool on = state.choice.on;
        const double lowered = set.LoweredDb();
        add({Label(66708),
             Label(on ? 16041 : 351) +
                 (lowered > 0 ? "   " + Label(66571, StringUtils::Format("{:.1f}", lowered)) : "")},
            [this, on] { Turn(!on); });
      }
      for (const auto group : GROUPS)
      {
        if (std::none_of(speakers.begin(), speakers.end(),
                         [group](AEChannel speaker) { return GroupOf(speaker) == group; }))
          continue;
        const auto cut = set.cuts[static_cast<size_t>(group)];
        add({Label(66712 + static_cast<uint32_t>(group)), cut ? Label(66711, cut) : Label(66710)},
            [this, group] { Size(group); });
      }
      if (set.MovesBass())
        add({Label(66658), Label(set.louder ? 16041 : 351)},
            [this]
            {
              auto other = Now();
              other.louder = !other.louder;
              Done(Set(other));
            });
      for (const auto speaker : speakers)
      {
        const auto how = set.Of(speaker);
        add({SpeakerName(speaker),
             StringUtils::Format("{}   {}", LevelText(how.db), DistanceText(how.metres))},
            [this, speaker] { One(speaker); });
      }
      add(Row{Label(66719)}, [this] { Test(speakers); });
      if (state.previous)
        add(Row{Label(65843)}, [this] { Undo(); });
      if (state.choice.filters)
        add(Row{Label(66721)}, [this] { Done(Set({})); });
      const int at = Select(
          WithState(Title(), state.choice.on), rows,
          SOUND::EDITOR::RowWhere(rows, [&last](const Row& row) { return row.label == last; }));
      if (at < 0)
        return;
      last = rows[at].label;
      acts[at]();
    }
  }
};
} // namespace

std::optional<Control::State> StateNow()
{
  return SOUND::MENU::StateNow<Trimmed>();
}

bool Choose(const std::string& name, Choice choice, bool further)
{
  const auto before = StateNow();
  const auto change = SetHere<Trimmed>(name, std::move(choice), further);
  if (change)
    OutputFor(before->choice, change->choice);
  return SaveSoon<Trimmed>(change);
}

bool Undo(const std::string& name)
{
  const auto before = StateNow();
  const auto change = UndoHere<Trimmed>(name);
  if (change)
    OutputFor(before->choice, change->choice);
  return SaveSoon<Trimmed>(change);
}

std::vector<AEChannel> Present()
{
  const auto state = StateNow();
  return SpeakersOf(state ? state->output : std::nullopt);
}

void PlayTest(const std::vector<AEChannel>& speakers,
              bool louder,
              const std::function<std::optional<AEChannel>()>& wanted)
{
  constexpr unsigned int RATE = 48000;
  constexpr unsigned int BLOCK = RATE / 50;
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOAT;
  format.m_sampleRate = RATE;
  for (const auto speaker : speakers)
    format.m_channelLayout += speaker;
  auto* engine = CServiceBroker::GetActiveAE();
  const auto stream = engine ? engine->MakeStream(format) : nullptr;
  if (!stream)
    return;
  TestSound sound(speakers, RATE, louder);
  std::vector<float> block(BLOCK * speakers.size());
  const auto* bytes = reinterpret_cast<const uint8_t*>(block.data());
  auto taken = std::chrono::steady_clock::now();
  while (true)
  {
    const auto speaker = wanted();
    sound.Play(speaker);
    if (!sound.Fill(block.data(), BLOCK) && !speaker)
      return;
    for (unsigned int done = 0; done < BLOCK;)
    {
      const unsigned int took = stream->AddData(&bytes, done, BLOCK - done, nullptr);
      done += took;
      const auto now = std::chrono::steady_clock::now();
      if (took)
        taken = now;
      else if (!wanted() && now - taken > 500ms) // (the output has gone)
        return;
      // (little ahead, to follow who chooses)
      if (!took || stream->GetCacheTime() > 0.15)
        std::this_thread::sleep_for(10ms);
    }
  }
}
} // namespace AE::SPEAKERS

namespace AE::SOUND::MENU
{
void SpeakersMenu(const Session& session)
{
  const auto* control = Of<SPEAKERS::Trimmed>(session);
  if (!control)
    return;
  const auto state = control->Get();
  if (state.place.key.empty())
    return Say(Label(66703), Label(10005));
#if defined(TARGET_LINUX)
  if (!state.choice.filters &&
      LoadChoice<SPEAKERS::Trimmed>(FileOf<SPEAKERS::Trimmed>(state.place.key)).damaged)
    Say(Label(66703), Label(66709));
#endif
  SPEAKERS::Menu{session}.Run();
}
} // namespace AE::SOUND::MENU
