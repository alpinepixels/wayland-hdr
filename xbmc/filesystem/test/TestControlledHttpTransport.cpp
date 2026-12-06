/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/CurlFile.h"
#include "filesystem/FileCache.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"

#include <gtest/gtest.h>

#if defined(TARGET_POSIX)

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <future>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace
{
using namespace std::chrono_literals;
using XFILE::CCurlFile;
using XFILE::CFileCache;

constexpr std::size_t CONTENT_SIZE = 8 * 1024 * 1024;

struct Request
{
  std::string method;
  std::string path;
  std::string range;
};

class CControlledHttpServer
{
public:
  explicit CControlledHttpServer(std::size_t contentSize = CONTENT_SIZE) : m_content(contentSize)
  {
    for (std::size_t i = 0; i < m_content.size(); ++i)
      m_content[i] = static_cast<char>((i * 37 + (i >> 12) * 101) & 0xff);
  }

  ~CControlledHttpServer() { Stop(); }

  bool Start()
  {
    m_listenFd = socket(AF_INET, SOCK_STREAM, 0);
    if (m_listenFd < 0)
      return false;

    int one = 1;
    setsockopt(m_listenFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(0);
    if (bind(m_listenFd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(m_listenFd, 8) != 0)
    {
      close(m_listenFd);
      m_listenFd = -1;
      return false;
    }

    socklen_t addressLength = sizeof(address);
    if (getsockname(m_listenFd, reinterpret_cast<sockaddr*>(&address), &addressLength) != 0)
    {
      close(m_listenFd);
      m_listenFd = -1;
      return false;
    }
    m_port = ntohs(address.sin_port);
    m_thread = std::thread(&CControlledHttpServer::Run, this);
    return true;
  }

  void Stop()
  {
    if (m_listenFd < 0)
      return;

    m_stopping = true;
    {
      std::lock_guard lock(m_mutex);
      m_releaseStall = true;
      m_releaseDisconnect = true;
      if (m_activeFd >= 0)
        shutdown(m_activeFd, SHUT_RDWR);
    }
    m_condition.notify_all();
    shutdown(m_listenFd, SHUT_RDWR);
    if (m_thread.joinable())
      m_thread.join();
    close(m_listenFd);
    m_listenFd = -1;
  }

  [[nodiscard]] std::string Url(std::string_view path) const
  {
    return "http://127.0.0.1:" + std::to_string(m_port) + std::string(path);
  }

  [[nodiscard]] bool WaitForRequest(std::string_view path,
                                    std::size_t count = 1,
                                    std::chrono::milliseconds timeout = 5s)
  {
    std::unique_lock lock(m_mutex);
    return m_condition.wait_for(lock, timeout, [&] { return Count(path) >= count; });
  }

  [[nodiscard]] bool WaitForStalledRequest(std::chrono::milliseconds timeout = 5s)
  {
    std::unique_lock lock(m_mutex);
    return m_condition.wait_for(lock, timeout, [&] { return m_stallReady; });
  }

  [[nodiscard]] bool WaitForGetRequest(std::string_view path,
                                       std::size_t count = 1,
                                       std::chrono::milliseconds timeout = 5s)
  {
    std::unique_lock lock(m_mutex);
    return m_condition.wait_for(
        lock, timeout,
        [&]
        {
          return static_cast<std::size_t>(std::count_if(
                     m_requests.begin(), m_requests.end(), [&](const Request& request)
                     { return request.path == path && request.method == "GET"; })) >= count;
        });
  }

  // Count peer-observed EOF while the server deliberately withholds the body.
  // A server Stop() or a completed response must not satisfy this predicate.
  [[nodiscard]] bool WaitForStalledPeerClose(std::size_t count,
                                             std::chrono::milliseconds timeout = 5s)
  {
    std::unique_lock lock(m_mutex);
    return m_condition.wait_for(lock, timeout, [&] { return m_stalledPeerCloses >= count; });
  }

  [[nodiscard]] bool SawRange(std::string_view path, int64_t offset) const
  {
    std::lock_guard lock(m_mutex);
    const std::string range = "bytes=" + std::to_string(offset) + "-";
    return std::any_of(m_requests.begin(), m_requests.end(), [&](const Request& request)
                       { return request.path == path && request.range == range; });
  }

  void ReleaseDisconnect()
  {
    {
      std::lock_guard lock(m_mutex);
      m_releaseDisconnect = true;
    }
    m_condition.notify_all();
  }

  [[nodiscard]] std::size_t Count(std::string_view path) const
  {
    return static_cast<std::size_t>(std::count_if(m_requests.begin(), m_requests.end(),
                                                  [&](const Request& request)
                                                  { return request.path == path; }));
  }

  [[nodiscard]] std::size_t GetCount(std::string_view path) const
  {
    std::lock_guard lock(m_mutex);
    return Count(path);
  }

  [[nodiscard]] std::size_t GetGetCount(std::string_view path) const
  {
    std::lock_guard lock(m_mutex);
    return static_cast<std::size_t>(
        std::count_if(m_requests.begin(), m_requests.end(), [&](const Request& request)
                      { return request.path == path && request.method == "GET"; }));
  }

  [[nodiscard]] std::size_t GetRangeGetCount(std::string_view path) const
  {
    std::lock_guard lock(m_mutex);
    return static_cast<std::size_t>(
        std::count_if(m_requests.begin(), m_requests.end(), [&](const Request& request)
                      { return request.path == path && request.method == "GET" &&
                               !request.range.empty(); }));
  }

  [[nodiscard]] std::vector<std::string> GetRanges(std::string_view path) const
  {
    std::lock_guard lock(m_mutex);
    std::vector<std::string> ranges;
    for (const auto& request : m_requests)
    {
      if (request.path == path && request.method == "GET" && !request.range.empty())
        ranges.emplace_back(request.range);
    }
    return ranges;
  }

  [[nodiscard]] std::size_t GetBodyBytesSent() const
  {
    std::lock_guard lock(m_mutex);
    return m_bodyBytesSent;
  }

  [[nodiscard]] bool WaitForBodyBytesAtLeast(std::size_t count)
  {
    std::unique_lock lock(m_mutex);
    return m_condition.wait_for(lock, 1s, [this, count] { return m_bodyBytesSent >= count; });
  }

  [[nodiscard]] const std::vector<char>& Content() const { return m_content; }

private:
  static std::optional<std::pair<std::size_t, std::size_t>> ParseRange(std::string_view value,
                                                                       std::size_t size)
  {
    if (value.rfind("bytes=", 0) != 0)
      return std::nullopt;
    value.remove_prefix(6);
    const auto dash = value.find('-');
    if (dash == std::string_view::npos)
      return std::nullopt;

    try
    {
      const auto first = std::stoull(std::string(value.substr(0, dash)));
      if (first >= size)
        return std::nullopt;
      std::size_t last = size - 1;
      if (dash + 1 < value.size())
        last = std::min<std::size_t>(size - 1, std::stoull(std::string(value.substr(dash + 1))));
      if (last < first)
        return std::nullopt;
      return std::make_pair(first, last);
    }
    catch (...)
    {
      return std::nullopt;
    }
  }

  static bool SendAll(int fd, const char* data, std::size_t size)
  {
    while (size != 0)
    {
      const ssize_t sent = send(fd, data, size, MSG_NOSIGNAL);
      if (sent <= 0)
        return false;
      data += sent;
      size -= static_cast<std::size_t>(sent);
    }
    return true;
  }

  static bool ReadRequest(int fd, std::string& request)
  {
    std::array<char, 4096> buffer{};
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < 64 * 1024)
    {
      const ssize_t received = recv(fd, buffer.data(), buffer.size(), 0);
      if (received <= 0)
        return false;
      request.append(buffer.data(), static_cast<std::size_t>(received));
    }
    return request.find("\r\n\r\n") != std::string::npos;
  }

  static Request ParseRequest(const std::string& raw)
  {
    Request result;
    std::istringstream stream(raw);
    std::string line;
    if (std::getline(stream, line))
    {
      std::istringstream firstLine(line);
      firstLine >> result.method >> result.path;
    }
    while (std::getline(stream, line))
    {
      if (line == "\r" || line.empty())
        break;
      if (line.rfind("Range:", 0) == 0 || line.rfind("range:", 0) == 0)
      {
        result.range = line.substr(line.find(':') + 1);
        while (!result.range.empty() &&
               (result.range.front() == ' ' || result.range.front() == '\t'))
          result.range.erase(result.range.begin());
        if (!result.range.empty() && result.range.back() == '\r')
          result.range.pop_back();
      }
    }
    return result;
  }

  bool SendResponse(int fd, const Request& request, std::size_t pathCount, std::size_t getCount)
  {
    if (request.path == "/metadata" && pathCount == 1)
    {
      // Keep the first real metadata request in flight beyond the test-scoped Curl timeout.
      // The next request then proves that PerformWithTransientRetries, rather than a fixture
      // retry, re-ran the metadata operation.
      std::this_thread::sleep_for(1500ms);
      return false;
    }

    if (request.path == "/range-reject" && !request.range.empty())
    {
      const std::string header = "HTTP/1.1 416 Range Not Satisfiable\r\n"
                                 "Content-Range: bytes */" +
                                 std::to_string(m_content.size()) +
                                 "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      return SendAll(fd, header.data(), header.size());
    }

    const auto range = ParseRange(request.range, m_content.size());
    const std::size_t begin = range ? range->first : 0;
    const std::size_t end = range ? range->second : m_content.size() - 1;
    const std::size_t length = end - begin + 1;
    const int status = range ? 206 : 200;
    std::string header =
        "HTTP/1.1 " + std::to_string(status) + " " + (range ? "Partial Content" : "OK") + "\r\n";
    header += "Content-Length: " + std::to_string(length) + "\r\n";
    header += "Content-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\n";
    if (range)
      header += "Content-Range: bytes " + std::to_string(begin) + "-" + std::to_string(end) + "/" +
                std::to_string(m_content.size()) + "\r\n";
    header += "Connection: close\r\n\r\n";
    if (!SendAll(fd, header.data(), header.size()) || request.method == "HEAD")
      return true;

    const bool stall =
        request.method == "GET" &&
        (request.path == "/stall" ||
         ((request.path == "/seek" || request.path == "/supersede") && getCount == 1));
    if (stall)
    {
      // Let Curl finish Connect() while leaving the following source Read blocked.
      if (!SendAll(fd, m_content.data() + begin, 1))
        return false;
      {
        std::lock_guard lock(m_mutex);
        ++m_bodyBytesSent;
        m_stallReady = true;
      }
      m_condition.notify_all();
      std::unique_lock lock(m_mutex);
      while (!m_releaseStall && !m_stopping)
      {
        lock.unlock();
        pollfd descriptor{fd, POLLIN, 0};
        if (poll(&descriptor, 1, 50) > 0 && (descriptor.revents & (POLLIN | POLLHUP | POLLERR)))
        {
          char probe;
          const ssize_t result = recv(fd, &probe, sizeof(probe), MSG_PEEK | MSG_DONTWAIT);
          if (result == 0 || (result < 0 && errno == ECONNRESET))
          {
            lock.lock();
            if (!m_stopping && !m_releaseStall)
              ++m_stalledPeerCloses;
            lock.unlock();
            m_condition.notify_all();
            return false;
          }
        }
        lock.lock();
      }
      if (m_stopping)
        return false;
    }

    if (request.path == "/disconnect" && getCount == 1)
    {
      if (!SendAll(fd, m_content.data() + begin, 1))
        return false;
      {
        std::lock_guard lock(m_mutex);
        ++m_bodyBytesSent;
      }
      m_condition.notify_all();
      std::unique_lock lock(m_mutex);
      m_condition.wait(lock, [&] { return m_releaseDisconnect || m_stopping; });
      return false;
    }

    std::size_t bytesToSend = length;
    std::size_t dataOffset = begin;
    if (stall)
    {
      dataOffset++;
      bytesToSend--;
    }
    if (!SendAll(fd, m_content.data() + dataOffset, bytesToSend))
      return false;
    {
      std::lock_guard lock(m_mutex);
      m_bodyBytesSent += bytesToSend;
    }
    m_condition.notify_all();
    return request.path != "/disconnect" || getCount != 1;
  }

  void HandleConnection(int fd)
  {
    std::string raw;
    if (!ReadRequest(fd, raw))
      return;
    const Request request = ParseRequest(raw);
    std::size_t pathCount;
    std::size_t getCount;
    {
      std::lock_guard lock(m_mutex);
      m_requests.push_back(request);
      pathCount = static_cast<std::size_t>(std::count_if(m_requests.begin(), m_requests.end(),
                                                         [&](const Request& item)
                                                         { return item.path == request.path; }));
      getCount = static_cast<std::size_t>(
          std::count_if(m_requests.begin(), m_requests.end(), [&](const Request& item)
                        { return item.path == request.path && item.method == "GET"; }));
    }
    m_condition.notify_all();
    SendResponse(fd, request, pathCount, getCount);
  }

  void Run()
  {
    while (!m_stopping)
    {
      pollfd descriptor{m_listenFd, POLLIN, 0};
      if (poll(&descriptor, 1, 50) <= 0)
        continue;
      if (!(descriptor.revents & POLLIN))
        continue;
      const int fd = accept(m_listenFd, nullptr, nullptr);
      if (fd < 0)
        continue;
      {
        std::lock_guard lock(m_mutex);
        m_activeFd = fd;
      }
      HandleConnection(fd);
      shutdown(fd, SHUT_RDWR);
      close(fd);
      {
        std::lock_guard lock(m_mutex);
        m_activeFd = -1;
      }
    }
  }

  int m_listenFd{-1};
  int m_activeFd{-1};
  uint16_t m_port{0};
  std::atomic_bool m_stopping{false};
  std::thread m_thread;
  mutable std::mutex m_mutex;
  std::condition_variable m_condition;
  bool m_stallReady{false};
  std::size_t m_stalledPeerCloses{0};
  bool m_releaseStall{false};
  bool m_releaseDisconnect{false};
  std::vector<Request> m_requests;
  std::vector<char> m_content;
  std::size_t m_bodyBytesSent{0};
};

TEST(TestControlledHttpTransport, CancelledBufferedReadRetiresSocketBeforeClose)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());
  CCurlFile curl;
  ASSERT_TRUE(curl.Open(CURL{server.Url("/stall")}));
  ASSERT_TRUE(server.WaitForStalledRequest());

  // Connect has buffered a byte, but nobody is servicing the transfer now.
  // RequestCancel must not mutate Curl on the caller thread. The next owner
  // read must retire the live socket even though it can return immediately.
  XFILE::CSourceGeneration generations;
  XFILE::SourceOperationSequence operations;
  const auto generation = generations.Advance();
  curl.RequestCancel();
  for (int attempt = 0; attempt < 2; ++attempt)
  {
    const auto operation = operations.Next(generation, XFILE::SourceOperationKind::READ);
    XFILE::FileOperationResult result;
    char byte = 0;
    EXPECT_EQ(0, curl.Read(&byte, 1, operation, result));
    EXPECT_TRUE(result.operation.Matches(operation));
    EXPECT_EQ(XFILE::FileOperationStatusCode::CANCELLED, result.status.code);
  }
  EXPECT_TRUE(server.WaitForStalledPeerClose(1, 2s));
  curl.Close();
}

TEST(TestControlledHttpTransport, CancelledLineReadRetiresSocketBeforeClose)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());
  CCurlFile curl;
  ASSERT_TRUE(curl.Open(CURL{server.Url("/stall")}));
  ASSERT_TRUE(server.WaitForStalledRequest());
  curl.RequestCancel();
  std::array<char, 32> line{};
  EXPECT_EQ(CCurlFile::ReadLineResult::FAILURE, curl.ReadLine(line.data(), line.size()).code);
  EXPECT_TRUE(server.WaitForStalledPeerClose(1, 2s));
  curl.Close();
}

TEST(TestControlledHttpTransport, CancelledIdleSeekRetiresBeforeReplacementAdmission)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());
  CCurlFile curl;
  ASSERT_TRUE(curl.Open(CURL{server.Url("/stall")}));
  ASSERT_TRUE(server.WaitForStalledRequest());
  XFILE::CSourceGeneration generations;
  XFILE::SourceOperationSequence operations;

  // Every replacement remains stalled after one byte. Repeated supersession
  // exercises sticky revocation across reset, not only a single lucky seek.
  for (int cycle = 0; cycle < 3; ++cycle)
  {
    curl.RequestCancel();
    curl.Reset();
    const int64_t target = (cycle + 1) * 1024 * 1024 + 137;
    const auto operation = operations.Next(generations.Advance(), XFILE::SourceOperationKind::SEEK);
    XFILE::FileOperationResult result;
    auto seek = std::async(std::launch::async,
                          [&] { return curl.Seek(target, SEEK_SET, operation, result); });
    const bool retired = server.WaitForStalledPeerClose(cycle + 1, 5s);
    const bool ready = retired && seek.wait_for(5s) == std::future_status::ready;
    if (!ready)
    {
      // Watchdog failure must not leave a future joining a stalled connection.
      curl.RequestCancel();
      server.Stop();
    }
    const int64_t position = seek.get();
    ASSERT_TRUE(retired) << "obsolete socket remained live after source authority reset";
    ASSERT_TRUE(ready) << "replacement could not progress after retirement";
    ASSERT_EQ(target, position);
    EXPECT_TRUE(result.operation.Matches(operation));
    EXPECT_EQ(XFILE::FileOperationStatusCode::SUCCESS, result.status.code);
    EXPECT_TRUE(server.SawRange("/stall", target));
    char byte = 0;
    ASSERT_EQ(1, curl.Read(&byte, 1));
    EXPECT_EQ(server.Content()[target], byte);
  }
  curl.Close();
  EXPECT_TRUE(server.WaitForStalledPeerClose(4, 2s));
}

TEST(TestControlledHttpTransport, BlockedReadCancellationRetiresBeforeClose)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());
  CCurlFile curl;
  ASSERT_TRUE(curl.Open(CURL{server.Url("/stall")}));
  ASSERT_TRUE(server.WaitForStalledRequest());
  char initial = 0;
  ASSERT_EQ(1, curl.Read(&initial, 1));

  std::promise<void> started;
  auto entered = started.get_future();
  auto read = std::async(std::launch::async,
                         [&]
                         {
                           char byte = 0;
                           started.set_value();
                           return curl.Read(&byte, 1);
                         });
  entered.wait();
  curl.RequestCancel();
  const bool ready = read.wait_for(2s) == std::future_status::ready;
  if (!ready)
    server.Stop();
  const auto bytes = read.get();
  ASSERT_TRUE(ready);
  EXPECT_LE(bytes, 0);
  EXPECT_TRUE(server.WaitForStalledPeerClose(1, 2s));
  curl.Close();
}

TEST(TestControlledHttpTransport, ReadyByteReturnsWhilePeerWithholdsBody)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());
  CCurlFile curl;
  // The only response byte needed for Connect is supplied before the peer
  // enters its stall. There is no further socket readiness to wait for.
  auto open = std::async(std::launch::async, [&] { return curl.Open(CURL{server.Url("/stall")}); });
  const bool supplied = server.WaitForStalledRequest();
  const bool ready = supplied && open.wait_for(750ms) == std::future_status::ready;
  if (!ready)
  {
    curl.RequestCancel();
    server.Stop();
  }
  const bool opened = open.get();
  ASSERT_TRUE(supplied);
  ASSERT_TRUE(ready) << "waited for additional socket progress after the required byte was sent";
  ASSERT_TRUE(opened);
  char byte = 0;
  ASSERT_EQ(1, curl.Read(&byte, 1));
  EXPECT_EQ(server.Content()[0], byte);
  EXPECT_EQ(1U, server.GetGetCount("/stall"));
  curl.Close();
}

TEST(TestControlledHttpTransport, NormalReadAndSeekThroughFileCache)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  CFileCache cache(0);
  ASSERT_TRUE(cache.Open(CURL{server.Url("/seek")}));
  ASSERT_TRUE(server.WaitForStalledRequest());

  std::array<char, 1> initial{};
  ASSERT_EQ(1, cache.Read(initial.data(), initial.size()));
  std::array<char, 4096> buffer{};
  EXPECT_EQ(server.Content()[0], initial[0]);

  constexpr int64_t target = 6 * 1024 * 1024;
  ASSERT_EQ(target, cache.Seek(target, SEEK_SET));
  const ssize_t read = cache.Read(buffer.data(), buffer.size());
  ASSERT_GT(read, 0);
  EXPECT_EQ(server.Content()[target], buffer[0]);
  EXPECT_GE(server.GetGetCount("/seek"), 2U);
  cache.Close();
}

TEST(TestControlledHttpTransport, RetainedFileCacheReadDoesNotIssueAnotherRangeRequest)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_TRUE(settings);
  const int previousCacheMemory = settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE);
  struct RestoreCacheMemory
  {
    std::shared_ptr<CSettings> settings;
    int value;
    ~RestoreCacheMemory()
    {
      settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, value);
    }
  } restore{settings, previousCacheMemory};
  ASSERT_TRUE(settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, 2));

  constexpr std::string_view path = "/retained-cache";
  CFileCache cache(XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache.Open(CURL{server.Url(path)}));
  std::array<char, 1> initial{};
  ASSERT_EQ(1, cache.Read(initial.data(), initial.size()));
  EXPECT_EQ(server.Content()[0], initial[0]);
  ASSERT_TRUE(server.WaitForGetRequest(path));

  constexpr int64_t target = 4 * 1024 * 1024;
  ASSERT_EQ(target, cache.Seek(target, SEEK_SET));
  std::array<char, 4096> atTarget{};
  ASSERT_GT(cache.Read(atTarget.data(), atTarget.size()), 0);
  EXPECT_EQ(server.Content()[target], atTarget[0]);
  ASSERT_TRUE(server.WaitForGetRequest(path, 2));
  ASSERT_TRUE(server.SawRange(path, target));
  ASSERT_TRUE(server.WaitForBodyBytesAtLeast(1));

  const std::size_t rangeGetsBefore = server.GetRangeGetCount(path);
  const std::size_t bodyBytesBefore = server.GetBodyBytesSent();
  ASSERT_EQ(0, cache.Seek(0, SEEK_SET));
  std::array<char, 4096> retained{};
  ASSERT_EQ(static_cast<ssize_t>(retained.size()), cache.Read(retained.data(), retained.size()));
  EXPECT_TRUE(std::equal(retained.begin(), retained.end(), server.Content().begin()));
  EXPECT_EQ(rangeGetsBefore, server.GetRangeGetCount(path))
      << "a retained read must not initiate a physical HTTP range GET";
  RecordProperty("http_range_gets_before_retained_read", std::to_string(rangeGetsBefore));
  RecordProperty("http_range_gets_after_retained_read",
                 std::to_string(server.GetRangeGetCount(path)));
  RecordProperty("http_body_bytes_before_retained_read", std::to_string(bodyBytesBefore));
  RecordProperty("http_body_bytes_after_retained_read",
                 std::to_string(server.GetBodyBytesSent()));
  cache.Close();
}

TEST(TestControlledHttpTransport, CurlRangeRejectionUsesBoundedFallback)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  CCurlFile curl;
  ASSERT_TRUE(curl.Open(CURL{server.Url("/range-reject")}));
  std::array<char, 1024> buffer{};
  ASSERT_GT(curl.Read(buffer.data(), buffer.size()), 0);
  EXPECT_EQ(server.Content()[0], buffer[0]);
  EXPECT_GE(server.GetGetCount("/range-reject"), 2U);
  curl.Close();
}

TEST(TestControlledHttpTransport, FileCacheOwnsSourceRetryAfterMidBodyDisconnect)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  CFileCache cache(0);
  ASSERT_TRUE(cache.Open(CURL{server.Url("/disconnect")}));
  ASSERT_TRUE(server.WaitForGetRequest("/disconnect"));

  std::array<char, 1> initial{};
  ASSERT_EQ(1, cache.Read(initial.data(), initial.size()));
  server.ReleaseDisconnect();

  std::array<char, 8192> buffer{};
  std::size_t total = 0;
  for (int attempt = 0; attempt < 8 && total < buffer.size(); ++attempt)
  {
    const ssize_t read = cache.Read(buffer.data() + total, buffer.size() - total);
    ASSERT_GE(read, 0);
    if (read == 0)
      break;
    total += static_cast<std::size_t>(read);
  }
  ASSERT_EQ(buffer.size(), total);
  EXPECT_EQ(server.Content()[1], buffer[0]);
  EXPECT_GE(server.GetGetCount("/disconnect"), 2U);
  cache.Close();
}

TEST(TestControlledHttpTransport, CurlMetadataTransientConnectionIsRetried)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const int oldRetries = advancedSettings->m_curlretries;
  const int oldTimeout = advancedSettings->m_curlconnecttimeout;
  advancedSettings->m_curlretries = 1;
  advancedSettings->m_curlconnecttimeout = 1;
  CCurlFile curl;
  EXPECT_TRUE(curl.Exists(CURL{server.Url("/metadata")}));
  EXPECT_GE(server.GetCount("/metadata"), 2U);
  advancedSettings->m_curlretries = oldRetries;
  advancedSettings->m_curlconnecttimeout = oldTimeout;
}

TEST(TestControlledHttpTransport, RequestCancelWakesBlockedCurlSource)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  CFileCache cache(0);
  ASSERT_TRUE(cache.Open(CURL{server.Url("/stall")}));
  ASSERT_TRUE(server.WaitForStalledRequest());

  std::array<char, 1> initial{};
  ASSERT_EQ(1, cache.Read(initial.data(), initial.size()));

  auto readFuture = std::async(std::launch::async,
                               [&cache]
                               {
                                 std::array<char, 4096> buffer{};
                                 return cache.Read(buffer.data(), buffer.size());
                               });
  std::this_thread::sleep_for(20ms);

  const auto cancelStart = std::chrono::steady_clock::now();
  cache.RequestCancel();
  ASSERT_EQ(readFuture.wait_for(2s), std::future_status::ready);
  const auto elapsed = std::chrono::steady_clock::now() - cancelStart;
  EXPECT_LT(elapsed, 2s);
  EXPECT_LE(readFuture.get(), 0);
  cache.Close();
}

TEST(TestControlledHttpTransport, SupersedingSeekReplacesStalledSourceOperation)
{
  CControlledHttpServer server;
  ASSERT_TRUE(server.Start());

  CFileCache cache(0);
  ASSERT_TRUE(cache.Open(CURL{server.Url("/supersede")}));
  ASSERT_TRUE(server.WaitForStalledRequest());

  std::array<char, 1> initial{};
  ASSERT_EQ(1, cache.Read(initial.data(), initial.size()));

  constexpr int64_t target = 1024 * 1024;
  ASSERT_EQ(target, cache.Seek(target, SEEK_SET));
  std::array<char, 4096> buffer{};
  ASSERT_GT(cache.Read(buffer.data(), buffer.size()), 0);
  EXPECT_EQ(server.Content()[target], buffer[0]);
  EXPECT_GE(server.GetGetCount("/supersede"), 2U);
  cache.Close();
}

TEST(TestControlledHttpTransport, ControlledHttpStressTwentyOpenReadSeekCloseCycles)
{
  for (int cycle = 0; cycle < 20; ++cycle)
  {
    CControlledHttpServer server;
    ASSERT_TRUE(server.Start());
    CFileCache cache(0);
    ASSERT_TRUE(cache.Open(CURL{server.Url("/seek")}));
    ASSERT_TRUE(server.WaitForStalledRequest());
    std::array<char, 1> initial{};
    ASSERT_EQ(1, cache.Read(initial.data(), initial.size()));
    std::array<char, 1024> buffer{};
    ASSERT_EQ(2 * 1024 * 1024, cache.Seek(2 * 1024 * 1024, SEEK_SET));
    ASSERT_GT(cache.Read(buffer.data(), buffer.size()), 0);
    cache.Close();
  }
}

} // unnamed namespace

#endif // TARGET_POSIX
