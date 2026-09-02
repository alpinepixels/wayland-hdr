/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "addons/VFSOperationExtension.h"
#include "addons/VFSOperationLifetime.h"
#include "filesystem/SourceGeneration.h"
#include "filesystem/SourceOperation.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <future>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

namespace
{
struct FakeVFS
{
  AddonInstance_VFSEntry instance{};
  KodiToAddonFuncTable_VFSEntry legacy{};
  KodiToAddonFuncTable_VFSOperations_V1 operations{};

  std::mutex mutex;
  std::condition_variable condition;
  bool blockRead{false};
  bool readEntered{false};
  bool cancelRequested{false};
  bool allowRead{false};
  bool returnMismatchedResult{false};
  uint64_t capabilityFlags{VFS_CAP_CANCEL_REQUEST_SUPPORTED | VFS_CAP_ABORT_READ |
                           VFS_CAP_EXACT_SEEK | VFS_CAP_CENTRAL_RETRY_COMPATIBLE};
  unsigned int readCalls{0};
  unsigned int legacyReadCalls{0};
  VFS_OPERATION_ID lastOperation{};

  FakeVFS()
  {
    legacy.addonInstance = this;
    instance.toAddon = &legacy;
    operations.size = sizeof(operations);
    operations.version = KODI_VFS_OPERATIONS_ABI_VERSION;
    operations.get_capabilities = GetCapabilities;
    operations.open_operation = Open;
    operations.read_operation = Read;
    operations.seek_operation = Seek;
    operations.request_cancel = RequestCancel;
  }

  static FakeVFS& Get(const AddonInstance_VFSEntry* instance)
  {
    return *static_cast<FakeVFS*>(instance->toAddon->addonInstance);
  }

  static void SetResult(VFS_OPERATION_RESULT* result,
                        const VFS_OPERATION_ID* operation,
                        VFS_OPERATION_RESULT_CLASSIFICATION classification,
                        int64_t value = 0)
  {
    result->size = sizeof(*result);
    result->version = KODI_VFS_OPERATIONS_ABI_VERSION;
    result->operation = *operation;
    result->classification = classification;
    result->value = value;
  }

  static VFS_OPERATION_CALL_RESULT GetCapabilities(
      const AddonInstance_VFSEntry* instance,
      VFS_OPERATION_CAPABILITIES* capabilities)
  {
    capabilities->flags = Get(instance).capabilityFlags;
    return VFS_OPERATION_CALL_OK;
  }

  static VFS_OPERATION_CALL_RESULT Open(const AddonInstance_VFSEntry* instance,
                                         const VFSURL* url,
                                         const VFS_OPERATION_ID* operation,
                                         VFS_FILE_HANDLE* context,
                                         VFS_OPERATION_RESULT* result)
  {
    static_cast<void>(url);
    auto& state = Get(instance);
    {
      std::lock_guard lock(state.mutex);
      state.lastOperation = *operation;
    }
    *context = &state;
    SetResult(result, operation, VFS_RESULT_SUCCESS);
    return VFS_OPERATION_CALL_OK;
  }

  static VFS_OPERATION_CALL_RESULT Read(const AddonInstance_VFSEntry* instance,
                                         VFS_FILE_HANDLE context,
                                         uint8_t* buffer,
                                         size_t bufferSize,
                                         const VFS_OPERATION_ID* operation,
                                         VFS_OPERATION_RESULT* result)
  {
    static_cast<void>(context);
    auto& state = Get(instance);
    std::unique_lock lock(state.mutex);
    ++state.readCalls;
    state.lastOperation = *operation;
    if (state.blockRead)
    {
      state.readEntered = true;
      state.condition.notify_all();
      state.condition.wait(lock, [&state] { return state.allowRead; });
      if (state.cancelRequested)
      {
        SetResult(result, operation, VFS_RESULT_CANCELLED);
        return VFS_OPERATION_CALL_OK;
      }
    }

    SetResult(result, operation, VFS_RESULT_SUCCESS, bufferSize == 0 ? 0 : 1);
    if (state.returnMismatchedResult)
    {
      ++result->operation.sequence;
      return VFS_OPERATION_CALL_OK;
    }
    if (bufferSize != 0)
      buffer[0] = 0x5a;
    return VFS_OPERATION_CALL_OK;
  }

  static VFS_OPERATION_CALL_RESULT Seek(const AddonInstance_VFSEntry* instance,
                                         VFS_FILE_HANDLE context,
                                         int64_t position,
                                         int whence,
                                         const VFS_OPERATION_ID* operation,
                                         VFS_OPERATION_RESULT* result)
  {
    static_cast<void>(context);
    static_cast<void>(whence);
    auto& state = Get(instance);
    state.lastOperation = *operation;
    SetResult(result, operation, VFS_RESULT_SUCCESS, position);
    return VFS_OPERATION_CALL_OK;
  }

  static VFS_OPERATION_CANCEL_RESULT RequestCancel(const AddonInstance_VFSEntry* instance,
                                                    VFS_FILE_HANDLE context,
                                                    const VFS_OPERATION_ID* operation)
  {
    static_cast<void>(context);
    auto& state = Get(instance);
    std::lock_guard lock(state.mutex);
    state.lastOperation = *operation;
    state.cancelRequested = true;
    state.allowRead = true;
    state.condition.notify_all();
    return VFS_CANCEL_ACCEPTED;
  }
};

XFILE::SourceOperationIdentity MakeOperation(XFILE::CSourceGeneration::Token generation,
                                              uint64_t sequence,
                                              XFILE::SourceOperationKind kind,
                                              uint64_t parent = 0)
{
  return {generation, sequence, kind, parent};
}
} // unnamed namespace

TEST(TestVFSOperationExtension, SelectsVersionedTableAndPreservesIdentity)
{
  FakeVFS fake;
  ADDON::CVFSOperationExtension extension(&fake.operations, &fake.instance);
  ASSERT_TRUE(extension.IsSelected());
  EXPECT_TRUE((extension.Capabilities().flags & VFS_CAP_EXACT_SEEK) != 0);

  XFILE::CSourceGeneration generations;
  const auto generation = generations.Advance();
  const auto operation = MakeOperation(generation, 17, XFILE::SourceOperationKind::READ, 9);

  XFILE::FileOperationResult result;
  std::array<uint8_t, 8> buffer{};
  ASSERT_EQ(1, extension.Read(&fake, buffer.data(), buffer.size(), operation, result));
  EXPECT_TRUE(result.operation.Matches(operation));
  EXPECT_EQ(XFILE::FileOperationStatusCode::SUCCESS, result.status.code);
  EXPECT_EQ(0x5a, buffer[0]);
  EXPECT_EQ(operation.sequence, fake.lastOperation.sequence);
  EXPECT_EQ(operation.parent, fake.lastOperation.parent);
}

TEST(TestVFSOperationExtension, CapabilitiesAreNegotiatedPerInstance)
{
  FakeVFS cancellable;
  FakeVFS nonCancellable;
  nonCancellable.capabilityFlags = VFS_CAP_EXACT_SEEK;

  ADDON::CVFSOperationExtension first(&cancellable.operations, &cancellable.instance);
  ADDON::CVFSOperationExtension second(&nonCancellable.operations, &nonCancellable.instance);

  ASSERT_TRUE(first.IsSelected());
  ASSERT_TRUE(second.IsSelected());
  EXPECT_NE(0U, first.Capabilities().flags & VFS_CAP_CANCEL_REQUEST_SUPPORTED);
  EXPECT_EQ(0U, second.Capabilities().flags & VFS_CAP_CANCEL_REQUEST_SUPPORTED);

  XFILE::CSourceGeneration generations;
  const auto operation = MakeOperation(generations.Advance(), 19, XFILE::SourceOperationKind::READ);
  EXPECT_EQ(VFS_CANCEL_INVALID, second.Cancel(&nonCancellable, operation));
}

TEST(TestVFSOperationExtension, CancelledReadReturnsWithoutWritingCallerBuffer)
{
  FakeVFS fake;
  fake.blockRead = true;
  ADDON::CVFSOperationExtension extension(&fake.operations, &fake.instance);
  ASSERT_TRUE(extension.IsSelected());

  XFILE::CSourceGeneration generations;
  const auto generation = generations.Advance();
  const auto operation = MakeOperation(generation, 23, XFILE::SourceOperationKind::READ);
  XFILE::FileOperationResult result;
  std::array<uint8_t, 8> buffer;
  buffer.fill(0xa5);

  std::thread reader([&]
                     { EXPECT_EQ(-1, extension.Read(&fake, buffer.data(), buffer.size(), operation,
                                                     result)); });
  {
    std::unique_lock lock(fake.mutex);
    ASSERT_TRUE(fake.condition.wait_for(lock, std::chrono::seconds(1),
                                        [&fake] { return fake.readEntered; }));
  }

  EXPECT_EQ(VFS_CANCEL_ACCEPTED, extension.Cancel(&fake, operation));
  reader.join();

  EXPECT_EQ(XFILE::FileOperationStatusCode::CANCELLED, result.status.code);
  EXPECT_TRUE(result.operation.Matches(operation));
  EXPECT_TRUE(std::all_of(buffer.begin(), buffer.end(), [](uint8_t value) { return value == 0xa5; }));
  EXPECT_EQ(1U, fake.readCalls);
}

TEST(TestVFSOperationExtension, InvalidOperationResultDoesNotUseLegacyPath)
{
  FakeVFS fake;
  fake.operations.read_operation = [](const AddonInstance_VFSEntry*, VFS_FILE_HANDLE, uint8_t*,
                                      size_t, const VFS_OPERATION_ID*, VFS_OPERATION_RESULT*)
  { return VFS_OPERATION_CALL_INVALID; };
  ADDON::CVFSOperationExtension extension(&fake.operations, &fake.instance);
  ASSERT_TRUE(extension.IsSelected());

  XFILE::CSourceGeneration generations;
  const auto operation = MakeOperation(generations.Advance(), 31, XFILE::SourceOperationKind::READ);
  XFILE::FileOperationResult result;
  uint8_t buffer = 0;
  EXPECT_EQ(-1, extension.Read(&fake, &buffer, 1, operation, result));
  EXPECT_EQ(XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, result.status.code);
  EXPECT_EQ(0U, fake.legacyReadCalls);
  EXPECT_EQ(0, buffer);
}

TEST(TestVFSOperationExtension, MismatchedResultIdentityIsRejected)
{
  FakeVFS fake;
  fake.returnMismatchedResult = true;
  ADDON::CVFSOperationExtension extension(&fake.operations, &fake.instance);
  ASSERT_TRUE(extension.IsSelected());

  XFILE::CSourceGeneration generations;
  const auto operation = MakeOperation(generations.Advance(), 37, XFILE::SourceOperationKind::READ);
  XFILE::FileOperationResult result;
  uint8_t buffer = 0;
  EXPECT_EQ(-1, extension.Read(&fake, &buffer, 1, operation, result));
  EXPECT_EQ(XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, result.status.code);
  EXPECT_EQ(0, buffer);
}

TEST(TestVFSOperationExtension, AbiLayoutsUseStablePrefixFields)
{
  EXPECT_EQ(0U, offsetof(VFS_OPERATION_ID, size));
  EXPECT_EQ(4U, offsetof(VFS_OPERATION_ID, version));
  EXPECT_EQ(8U, offsetof(VFS_OPERATION_ID, generation));
  EXPECT_EQ(16U, offsetof(VFS_OPERATION_ID, sequence));
  EXPECT_EQ(24U, offsetof(VFS_OPERATION_ID, parent));
  EXPECT_EQ(32U, offsetof(VFS_OPERATION_ID, kind));
  EXPECT_EQ(sizeof(VFS_OPERATION_ID), 40U);

  EXPECT_EQ(0U, offsetof(VFS_OPERATION_RESULT, size));
  EXPECT_EQ(8U, offsetof(VFS_OPERATION_RESULT, operation));
  EXPECT_EQ(48U, offsetof(VFS_OPERATION_RESULT, classification));
  EXPECT_EQ(56U, offsetof(VFS_OPERATION_RESULT, value));
  EXPECT_EQ(sizeof(VFS_OPERATION_RESULT), 72U);

  EXPECT_EQ(0U, offsetof(VFS_OPERATION_CAPABILITIES, size));
  EXPECT_EQ(4U, offsetof(VFS_OPERATION_CAPABILITIES, version));
  EXPECT_EQ(8U, offsetof(VFS_OPERATION_CAPABILITIES, flags));
  EXPECT_EQ(sizeof(VFS_OPERATION_CAPABILITIES), 16U);

  // The extension is standalone: the legacy instance and callback tables
  // retain their original field layout and sizes.
  EXPECT_EQ(0U, offsetof(AddonInstance_VFSEntry, props));
  EXPECT_EQ(sizeof(void*) * 3, sizeof(AddonInstance_VFSEntry));
  EXPECT_EQ(0U, offsetof(KodiToAddonFuncTable_VFSEntry, addonInstance));
  EXPECT_EQ(sizeof(void*), sizeof(AddonToKodiFuncTable_VFSEntry));
}

TEST(TestVFSOperationExtension, RejectsAbortCapabilityWithoutCancelSupport)
{
  FakeVFS fake;
  fake.operations.get_capabilities = [](const AddonInstance_VFSEntry*,
                                        VFS_OPERATION_CAPABILITIES* capabilities)
  {
    capabilities->flags = VFS_CAP_ABORT_READ;
    return VFS_OPERATION_CALL_OK;
  };

  ADDON::CVFSOperationExtension extension(&fake.operations, &fake.instance);
  EXPECT_FALSE(extension.IsSelected());
}

TEST(TestVFSOperationLifetime, CancelRacesNormalCompletionSafely)
{
  ADDON::CVFSOperationLifetime lifetime;
  XFILE::CSourceGeneration generations;
  const auto operation = MakeOperation(generations.Advance(), 31, XFILE::SourceOperationKind::READ);
  auto context = reinterpret_cast<VFS_FILE_HANDLE>(static_cast<uintptr_t>(0x31));
  lifetime.SetContext(context);

  VFS_FILE_HANDLE activeContext = nullptr;
  ASSERT_TRUE(lifetime.BeginFileOperation(operation, activeContext));
  ASSERT_EQ(context, activeContext);

  XFILE::SourceOperationIdentity cancelledOperation;
  VFS_FILE_HANDLE cancelledContext = nullptr;
  auto cancellation = lifetime.AcquireCancellation(cancelledOperation, cancelledContext);
  ASSERT_TRUE(cancellation);
  EXPECT_TRUE(cancelledOperation.Matches(operation));
  EXPECT_EQ(context, cancelledContext);

  auto close = std::async(std::launch::async, [&lifetime] { return lifetime.TakeContext(); });
  EXPECT_TRUE(lifetime.End(operation));
  EXPECT_EQ(std::future_status::timeout, close.wait_for(std::chrono::milliseconds(10)));

  cancellation = {};
  EXPECT_EQ(context, close.get());
}

TEST(TestVFSOperationLifetime, CancelAfterRetirementDoesNotReachAddon)
{
  ADDON::CVFSOperationLifetime lifetime;
  XFILE::CSourceGeneration generations;
  const auto operation = MakeOperation(generations.Advance(), 32, XFILE::SourceOperationKind::READ);
  auto context = reinterpret_cast<VFS_FILE_HANDLE>(static_cast<uintptr_t>(0x32));
  lifetime.SetContext(context);

  VFS_FILE_HANDLE activeContext = nullptr;
  ASSERT_TRUE(lifetime.BeginFileOperation(operation, activeContext));
  ASSERT_TRUE(lifetime.End(operation));

  XFILE::SourceOperationIdentity cancelledOperation;
  VFS_FILE_HANDLE cancelledContext = nullptr;
  EXPECT_FALSE(lifetime.AcquireCancellation(cancelledOperation, cancelledContext));
  EXPECT_EQ(context, lifetime.TakeContext());
}

TEST(TestVFSOperationLifetime, CancelWrongOperationDoesNotReachActiveOperation)
{
  ADDON::CVFSOperationLifetime lifetime;
  XFILE::CSourceGeneration generations;
  const auto active = MakeOperation(generations.Advance(), 33, XFILE::SourceOperationKind::READ);
  const auto wrong = MakeOperation(active.generation, 34, XFILE::SourceOperationKind::SEEK);
  auto context = reinterpret_cast<VFS_FILE_HANDLE>(static_cast<uintptr_t>(0x33));
  lifetime.SetContext(context);

  VFS_FILE_HANDLE activeContext = nullptr;
  ASSERT_TRUE(lifetime.BeginFileOperation(active, activeContext));
  EXPECT_FALSE(lifetime.End(wrong));

  XFILE::SourceOperationIdentity cancelledOperation;
  VFS_FILE_HANDLE cancelledContext = nullptr;
  auto cancellation = lifetime.AcquireCancellation(cancelledOperation, cancelledContext);
  ASSERT_TRUE(cancellation);
  EXPECT_TRUE(cancelledOperation.Matches(active));
  EXPECT_FALSE(cancelledOperation.Matches(wrong));
  EXPECT_EQ(context, cancelledContext);
  cancellation = {};
  EXPECT_TRUE(lifetime.End(active));
  EXPECT_EQ(context, lifetime.TakeContext());
}

TEST(TestVFSOperationLifetime, OpenOperationCanBeCancelledWithoutFileHandle)
{
  ADDON::CVFSOperationLifetime lifetime;
  XFILE::CSourceGeneration generations;
  const auto operation = MakeOperation(generations.Advance(), 35, XFILE::SourceOperationKind::OPEN);
  ASSERT_TRUE(lifetime.BeginOpen(operation));

  XFILE::SourceOperationIdentity cancelledOperation;
  VFS_FILE_HANDLE cancelledContext = reinterpret_cast<VFS_FILE_HANDLE>(static_cast<uintptr_t>(1));
  auto cancellation = lifetime.AcquireCancellation(cancelledOperation, cancelledContext);
  ASSERT_TRUE(cancellation);
  EXPECT_TRUE(cancelledOperation.Matches(operation));
  EXPECT_EQ(nullptr, cancelledContext);
  cancellation = {};
  EXPECT_TRUE(lifetime.End(operation));
}
