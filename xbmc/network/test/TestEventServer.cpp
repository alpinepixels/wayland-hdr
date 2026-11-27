/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "network/EventServer.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "network/EventPacket.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>
#include <thread>

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using EVENTSERVER::CEventServer;

namespace
{
int64_t MonotonicUs()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

TEST(TestEventServer, StopIdleServerDoesNotWaitForListenTimeout)
{
  CEventServer server;
  server.StartServer();

  const auto runningDeadline = std::chrono::steady_clock::now() + 2s;
  while (!server.Running() && std::chrono::steady_clock::now() < runningDeadline)
    std::this_thread::sleep_for(1ms);

  ASSERT_TRUE(server.Running());
  std::this_thread::sleep_for(100ms);

  std::atomic<int64_t> stopRequestUs{0};
  std::atomic<int64_t> joinCompleteUs{0};
  std::thread stopper([&] {
    stopRequestUs.store(MonotonicUs());
    server.StopServer(true);
    joinCompleteUs.store(MonotonicUs());
  });

  stopper.join();

  const auto stopElapsedUs = joinCompleteUs.load() - stopRequestUs.load();
  std::cout << "EventServer shutdown timing: request-to-join-us=" << stopElapsedUs << '\n';

  EXPECT_LT(stopElapsedUs, 500000);
}

namespace
{
class WakeTestPacket : public EVENTPACKET::CEventPacket
{
public:
  WakeTestPacket(EVENTPACKET::PacketType type, std::vector<uint8_t> payload)
  {
    m_eType = type;
    m_bValid = true;
    m_iTotalPackets = 1;
    SetPayload(std::move(payload));
  }
};

class WakeTestServer : public CEventServer
{
public:
  using CEventServer::ProcessEvents;

  EVENTCLIENT::CEventClient& AddClient(unsigned long token)
  {
    auto client = std::make_unique<EVENTCLIENT::CEventClient>();
    auto& ref = *client;
    m_clients.emplace(token, std::move(client));
    return ref;
  }
};

struct ScopedEventServerWakePort
{
  std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
  std::shared_ptr<CAppInboundProtocol> current{std::make_shared<CAppInboundProtocol>(g_application)};

  ScopedEventServerWakePort() { CServiceBroker::RegisterAppPort(current); }
  ~ScopedEventServerWakePort()
  {
    CServiceBroker::RegisterAppPort(std::move(previous));
    current->Close();
  }
};

void QueueTestPacket(EVENTCLIENT::CEventClient& client,
                     EVENTPACKET::PacketType type,
                     std::vector<uint8_t> payload = {})
{
  client.AddPacket(std::make_unique<WakeTestPacket>(type, std::move(payload)));
}
} // namespace

TEST(TestEventServer, InputBatchWakesOwnerAndRetainsDrainObligation)
{
  using namespace EVENTPACKET;
  ScopedEventServerWakePort port;
  WakeTestServer server;
  auto& first = server.AddClient(1);
  auto& second = server.AddClient(2);
  EXPECT_FALSE(server.HasPendingInput());

  const auto before = port.current->WorkAvailable().Snapshot();
  QueueTestPacket(first, PT_ACTION, {AT_BUTTON, 'l', 'e', 'f', 't', 0});
  QueueTestPacket(first, PT_ACTION, {AT_BUTTON, 'r', 'i', 'g', 'h', 't', 0});
  QueueTestPacket(second, PT_ACTION, {AT_BUTTON, 'u', 'p', 0});
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before);
  std::thread producer([&] { server.ProcessEvents(); });
  const bool notified = port.current->WorkAvailable().WaitForChangeFor(before, 1s);
  producer.join();
  EXPECT_TRUE(notified);
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  EXPECT_TRUE(server.HasPendingInput());

  EVENTCLIENT::CEventAction action;
  ASSERT_TRUE(first.GetNextAction(action));
  EXPECT_EQ(action.actionName, "left");
  EXPECT_TRUE(server.HasPendingInput());
  ASSERT_TRUE(first.GetNextAction(action));
  EXPECT_EQ(action.actionName, "right");
  EXPECT_TRUE(server.HasPendingInput());
  ASSERT_TRUE(second.GetNextAction(action));
  EXPECT_EQ(action.actionName, "up");
  EXPECT_FALSE(server.HasPendingInput());
  server.ProcessEvents();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
}

TEST(TestEventServer, HeldButtonKeepsPollingUntilReleased)
{
  using namespace EVENTPACKET;
  ScopedEventServerWakePort port;
  WakeTestServer server;
  auto& client = server.AddClient(1);
  const auto before = port.current->WorkAvailable().Snapshot();

  QueueTestPacket(client, PT_BUTTON, {0, 42, 0, PTB_DOWN, 0, 0, 0});
  server.ProcessEvents();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  EXPECT_TRUE(server.HasPendingInput());

  std::string map;
  bool axis = false;
  bool joystick = false;
  float amount = 0.0f;
  EXPECT_EQ(server.GetButtonCode(map, axis, amount, joystick), 42u);
  EXPECT_TRUE(server.HasPendingInput());

  QueueTestPacket(client, PT_BUTTON, {0, 42, 0, PTB_UP, 0, 0, 0});
  server.ProcessEvents();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 2);
  EXPECT_FALSE(server.HasPendingInput());
}

TEST(TestEventServer, MouseWakesButKeepaliveAndMalformedActionDoNot)
{
  using namespace EVENTPACKET;
  ScopedEventServerWakePort port;
  WakeTestServer server;
  auto& client = server.AddClient(1);
  const auto before = port.current->WorkAvailable().Snapshot();
  QueueTestPacket(client, PT_PING);
  QueueTestPacket(client, PT_ACTION, {});
  server.ProcessEvents();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before);
  EXPECT_FALSE(server.HasPendingInput());

  QueueTestPacket(client, PT_MOUSE, {PTM_ABSOLUTE, 0, 5, 0, 7});
  server.ProcessEvents();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  EXPECT_TRUE(server.HasPendingInput());
}
