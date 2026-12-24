/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Parts.h"
#include "ServiceBroker.h"
#include "Told.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/Variant.h"

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

namespace HADESWEB::PARTS
{

struct CAnswer::State
{
  explicit State(Give fn) : give(std::move(fn)) {}
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  // (an order that nobody answered: the phone does not wait for what is not coming)
  ~State() { Say(Result::NOTHING, {}, CChannel::What::PICTURE); }
  void Say(Result result, Bytes&& given, CChannel::What what)
  {
    if (!said.exchange(true))
      give(result, std::move(given), what);
  }
  Give give;
  std::atomic<bool> said{false};
};

CAnswer::CAnswer(Give give) : m_state(std::make_shared<State>(std::move(give)))
{
}

void CAnswer::operator()(Result result) const
{
  m_state->Say(result, {}, CChannel::What::PICTURE);
}

void CAnswer::operator()(const CVariant& data) const
{
  Data(Json(data));
}

void CAnswer::Data(std::string&& data) const
{
  m_state->Say(Result::DONE, Bytes(data.begin(), data.end()), CChannel::What::DATA);
}

void CAnswer::Picture(Bytes&& image) const
{
  m_state->Say(image.empty() ? Result::NOTHING : Result::DONE, std::move(image), CChannel::What::PICTURE);
}

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string Json(const CVariant& value)
{
  return JsonOf(value);
}

int64_t Clock()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void OnApplication(std::function<void()> what)
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
    std::function<void()> what;
  };
  auto* call = new Call{{}, std::move(what)};
  call->message.userptr = call;
  // (freed if Kodi stops before it is run)
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    const std::unique_ptr<Call> owned(static_cast<Call*>(data));
    owned->what();
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}

void InPieces(std::function<bool()> piece)
{
  CServiceBroker::GetJobManager()->Submit(
      [piece = std::make_shared<std::function<bool()>>(std::move(piece))]
      {
        for (bool more = true; more;)
        {
          auto said = std::make_shared<std::promise<bool>>();
          auto comes = said->get_future();
          OnApplication([said, piece] { said->set_value((*piece)()); });
          said.reset();
          // (it does not come where Kodi stops, or is busy for long: nobody waits for it any longer then)
          if (comes.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            return;
          try
          {
            more = comes.get();
          }
          catch (const std::future_error&)
          {
            return;
          }
          // (the messages of one frame are all carried out in it: the next piece is of another frame)
          if (more)
            std::this_thread::sleep_for(std::chrono::milliseconds(12));
        }
      },
      CJob::PRIORITY_NORMAL);
}

CHistory& History()
{
  static CHistory history;
  return history;
}

void Step(int way, const CAnswer& answer)
{
  auto& history = History();
  const auto changes = way < 0 ? history.Back() : history.Again();
  if (changes.empty())
    return answer(Result::NOTHING);
  // (what is of a part goes back by itself; the settings, all of them together, after)
  std::vector<std::pair<std::string, std::string>> to;
  Result parts = Result::DONE;
  for (const Change& change : changes)
  {
    const std::string& value = way < 0 ? change.before : change.after;
    Result one = Result::DONE;
    if (change.tried)
      one = TryAgain(change.id, value);
    else if (change.id == PROFILES_CHANGED)
      one = ProfilesAgain(value);
    else if (change.id == CALIBRATION_CHANGED)
      one = CalibrationAgain(value);
    else if (change.id == HAND_CHANGED)
      one = HandAgain(value);
    else if (change.id == CURVES_CHANGED)
      one = CurvesAgain(value);
    else
      to.emplace_back(change.id, value);
    if (one != Result::DONE)
      parts = one;
  }
  if (to.empty())
    return answer(parts);
  const Result can = CheckSettings(to);
  answer(can);
  if (can == Result::DONE)
    return PutSettings(to, false);
  // (it cannot be now: the way there is not lost)
  way < 0 ? history.Again() : history.Back();
}

} // namespace HADESWEB::PARTS
