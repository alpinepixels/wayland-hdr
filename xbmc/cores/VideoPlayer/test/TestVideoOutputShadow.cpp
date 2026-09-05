/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoOutputShadow.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace KODI::VIDEO
{
class VideoOutputShadowTestAccess
{
public:
  static void SetMailboxGenerations(CurrentOutputAuthorizationMailbox& mailbox,
                                    uint64_t mailboxGeneration,
                                    uint64_t qualificationGeneration)
  {
    mailbox.m_mailboxGeneration = mailboxGeneration;
    mailbox.m_qualificationGeneration = qualificationGeneration;
  }

  static void SetObservationGeneration(VideoOutputShadowObserver& observer, uint64_t generation)
  {
    observer.m_observationGeneration = generation;
  }
};
} // namespace KODI::VIDEO

namespace
{
VideoOutputPolicyContract Policy(OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  VideoOutputPolicyContract policy;
  policy.desiredOutput.encoding = encoding;
  policy.desiredOutput.mode =
      encoding == OutputEncoding::SDR_BT709 ? VideoOutputMode::SDR : VideoOutputMode::HDR_PQ;
  if (encoding == OutputEncoding::PQ_BT2020)
  {
    policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
    policy.desiredOutput.renderTarget.luminanceSource =
        HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  }
  policy.rendererGeneration = 1;
  policy.displayGeneration = 2;
  policy.settingsGeneration = 3;
  return policy;
}

VideoOutputAdapterPreparation Preparation(OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  VideoOutputAdapterPreparation preparation;
  const bool sdr = encoding == OutputEncoding::SDR_BT709;
  preparation.surface = {4, sdr ? OutputSurfaceEncoding::SDR : OutputSurfaceEncoding::PQ,
                         static_cast<uint8_t>(sdr ? 8 : 10), OutputColorRange::FULL,
                         OutputPreparationSupport::UNSUPPORTED};
  preparation.metadata = {5,
                          sdr ? OutputSurfaceEncoding::SDR : OutputSurfaceEncoding::PQ,
                          sdr ? OutputColorPrimaries::BT709 : OutputColorPrimaries::BT2020,
                          sdr ? OutputColorTransfer::SDR : OutputColorTransfer::PQ,
                          OutputColorRange::FULL,
                          OutputPreparationSupport::SUPPORTED,
                          OutputPreparationSupport::UNSUPPORTED,
                          15};
  preparation.target = {6,
                        7,
                        encoding,
                        OutputColorRange::FULL,
                        1920,
                        1080,
                        VideoRenderTargetFormat::RGBA16_FLOAT,
                        OutputPreparationSupport::UNSUPPORTED};
  preparation.gui = {8, sdr ? GuiCompositeEncoding::SDR_DIRECT : GuiCompositeEncoding::SDR_IN_PQ,
                     203.0F, OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  return preparation;
}

CurrentOutputAuthorizationCommand Command(uint64_t sequence = 1,
                                          OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = {
      OutputAuthorizationOwner::PRESENTATION, {1, sequence, 9}, {1, sequence}, 1, 2, 3};
  command.policy = Policy(encoding);
  command.preparation = Preparation(encoding);
  return command;
}
} // namespace

TEST(TestVideoOutputShadow, MailboxQualifiesCommandsAndInvalidatesUndrainedWork)
{
  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Publish(Command()), CurrentOutputMailboxResult::PUBLISHED);
  const auto stale = mailbox.Take();
  ASSERT_TRUE(stale);
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);

  VideoOutputShadowObserver observer;
  const auto rejected = observer.Observe(*stale, mailbox.QualificationGeneration());
  EXPECT_EQ(rejected.classification, VideoOutputShadowClassification::REJECTED);
  EXPECT_EQ(rejected.reason, VideoOutputShadowReason::STALE_MAILBOX_GENERATION);
  EXPECT_FALSE(observer.Coordinator().GetPending());
  EXPECT_FALSE(observer.Coordinator().GetActive());
}

TEST(TestVideoOutputShadow, QualifiedVideoDrawTokenPreservesValidDrawTuple)
{
  auto command = Command(4, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  QualifiedVideoDrawToken token{command.authorization.identity, command.authorization.handle,
                               command.authorization.rendererGeneration, command};
  ASSERT_TRUE(token.IsValid());

  auto stale = token;
  stale.handle.generation++;
  EXPECT_TRUE(stale.IsValid());
  stale = token;
  stale.identity.sequence++;
  EXPECT_TRUE(stale.IsValid());
}

TEST(TestVideoOutputShadow, QualifiedVideoDrawTokenSeparatesDrawAndOutputContractIdentity)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  const VideoPictureIdentity drawIdentity{3, 20, 9};
  const RenderFrameHandle drawHandle{2, 20};
  const QualifiedVideoDrawToken token{drawIdentity, drawHandle, 1, command};

  EXPECT_TRUE(token.IsValid());
  EXPECT_NE(token.identity.sequence, token.outputCommand.authorization.identity.sequence);
  EXPECT_NE(token.handle, token.outputCommand.authorization.handle);
}

TEST(TestVideoOutputShadow, QualifiedVideoDrawTokenRetainsStableContractAcrossDrawFrames)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  const QualifiedVideoDrawToken first{{3, 20, 9}, {2, 20}, 1, command};
  const QualifiedVideoDrawToken second{{3, 21, 9}, {2, 21}, 1, command};
  const QualifiedVideoDrawToken third{{3, 22, 9}, {2, 22}, 1, command};

  EXPECT_TRUE(first.IsValid());
  EXPECT_TRUE(second.IsValid());
  EXPECT_TRUE(third.IsValid());
  EXPECT_EQ(first.outputCommand.mailboxGeneration, second.outputCommand.mailboxGeneration);
  EXPECT_EQ(second.outputCommand.qualificationGeneration,
            third.outputCommand.qualificationGeneration);
  EXPECT_NE(first.identity.sequence, second.identity.sequence);
  EXPECT_NE(second.handle, third.handle);
}

TEST(TestVideoOutputShadow, QualifiedVideoDrawTokenRejectsIncompatibleRendererContract)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;
  command.authorization.rendererGeneration = 2;

  const QualifiedVideoDrawToken token{{3, 20, 9}, {2, 20}, 1, command};
  EXPECT_FALSE(token.IsValid());
}

TEST(TestVideoOutputShadow, QualifiedOutputCommandEqualityIsPlatformNeutral)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  ASSERT_TRUE(command.IsTransportValid());
  EXPECT_TRUE(HasSameQualifiedOutputCommand(command, command));

  auto changed = command;
  changed.mailboxGeneration++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));

  changed = command;
  changed.qualificationGeneration++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));

  changed = command;
  changed.authorization.identity.sequence++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));

  changed = command;
  changed.authorization.handle.generation++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));

  changed = command;
  changed.authorization.rendererGeneration++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));

  changed = command;
  changed.authorization.owner = OutputAuthorizationOwner::SYSTEM_NEUTRAL;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));

  changed = command;
  changed.policy.desiredOutput.mode = VideoOutputMode::HDR_HLG;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
}

TEST(TestVideoOutputShadow, QualifiedNativePresentationRequiresCommonCorrelationFacts)
{
  auto command = Command(4, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  QualifiedNativePresentationObservation observation;
  observation.publicationGeneration = 3;
  observation.identity = {3, 20, 9};
  observation.handle = {2, 20};
  observation.rendererExecutionGeneration = 11;
  observation.outputCommand = command;

  ASSERT_TRUE(observation.IsValid());

  auto invalid = observation;
  invalid.publicationGeneration = 0;
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.identity = {};
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.handle = {2, 0};
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.rendererExecutionGeneration = 0;
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.outputCommand.mailboxGeneration = 0;
  EXPECT_FALSE(invalid.IsValid());
}

TEST(TestVideoOutputShadow,
     QualifiedNativePresentationKeepsDrawAndOutputAuthoritiesIndependent)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  QualifiedNativePresentationObservation observation;
  observation.publicationGeneration = 3;
  observation.identity = {3, 20, 9};
  observation.handle = {2, 20};
  observation.rendererExecutionGeneration = 11;
  observation.outputCommand = command;

  ASSERT_TRUE(observation.IsValid());

  EXPECT_NE(observation.identity.sequence,
            observation.outputCommand.authorization.identity.sequence);
  EXPECT_NE(observation.handle,
            observation.outputCommand.authorization.handle);

  // Renderer execution and output-contract renderer generations are separate
  // authority domains and must never be required to share a generation.
  EXPECT_NE(observation.rendererExecutionGeneration,
            observation.outputCommand.authorization.rendererGeneration);
}

TEST(TestVideoOutputShadow, QualifiedWaylandCommitRequiresPhysicalSurfaceLifetime)
{
  auto command = Command(4, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;
  QualifiedWaylandCommitSnapshot commit{3, command.authorization.identity,
                                        command.authorization.handle,
                                        command.authorization.rendererGeneration, command, 12};
  EXPECT_TRUE(commit.IsValid());
  commit.surfacePublicationGeneration = 0;
  EXPECT_FALSE(commit.IsValid());
}

TEST(TestVideoOutputShadow, QualifiedWaylandCommitSeparatesDrawAndOutputContractIdentity)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  const QualifiedWaylandCommitSnapshot commit{3,
                                              {3, 20, 9},
                                              {2, 20},
                                              1,
                                              command,
                                              12};
  EXPECT_TRUE(commit.IsValid());
}

TEST(TestVideoOutputShadow, PublishedCommandIsImmutableCompleteTransport)
{
  CurrentOutputAuthorizationMailbox mailbox;
  auto produced = Command(17, OutputEncoding::SDR_BT709);
  const auto authorization = produced.authorization;
  ASSERT_EQ(mailbox.Publish(produced), CurrentOutputMailboxResult::PUBLISHED);

  // The producer may disappear or mutate its stack copy immediately after publication; the
  // mailbox keeps the complete command value, including policy and existing mailbox identity.
  produced.policy.desiredOutput.encoding = OutputEncoding::INVALID;
  const auto event = mailbox.Peek();
  ASSERT_TRUE(event);
  ASSERT_TRUE(event->command);
  const auto delivered = *event->command;
  EXPECT_TRUE(delivered.IsTransportValid());
  EXPECT_EQ(delivered.policy.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(delivered.authorization.identity.sequence, authorization.identity.sequence);
  EXPECT_NE(delivered.mailboxGeneration, 0U);
  EXPECT_NE(delivered.qualificationGeneration, 0U);

  // A consumer may drain the mailbox after the publisher took its immutable assigned copy. That
  // copy remains the exact transport command; it must not be re-read from the consumed mailbox.
  ASSERT_TRUE(mailbox.Consume(*event));
  EXPECT_FALSE(mailbox.Peek());
  EXPECT_TRUE(delivered.IsTransportValid());
  EXPECT_EQ(delivered.mailboxGeneration, event->command->mailboxGeneration);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  auto replacement = Command(18, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(mailbox.Publish(replacement), CurrentOutputMailboxResult::PUBLISHED);
  ASSERT_TRUE(mailbox.Peek());
  EXPECT_EQ(mailbox.Peek()->type, CurrentOutputMailboxEventType::INVALIDATION);
  const auto latest = mailbox.LatestCommand();
  ASSERT_TRUE(latest);
  EXPECT_TRUE(latest->IsTransportValid());
  EXPECT_EQ(latest->authorization.identity.sequence, 18U);
}

TEST(TestVideoOutputShadow, IdenticalContractsRemainUnchangedWithoutNewPendingGeneration)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto first = observer.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_EQ(first.classification, VideoOutputShadowClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(first.transitionGeneration);

  ASSERT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto unchanged = observer.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(unchanged.classification, VideoOutputShadowClassification::UNCHANGED);
  EXPECT_EQ(unchanged.transitionGeneration, first.transitionGeneration);
  EXPECT_FALSE(unchanged.shouldLog);
  ASSERT_TRUE(observer.Authorization());
  EXPECT_EQ(observer.Authorization()->identity.sequence, 2U);
  ASSERT_TRUE(observer.Coordinator().GetPending());
  EXPECT_EQ(observer.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(observer.Coordinator().GetActive());
  EXPECT_TRUE(observer.Coordinator().GetRetiring().empty());
}

TEST(TestVideoOutputShadow, DifferentContractsReplaceOnlyRequestedShadowIntent)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto first = observer.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(first.transitionGeneration);

  ASSERT_EQ(mailbox.Publish(Command(2, OutputEncoding::SDR_BT709)),
            CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto changed = observer.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(changed.classification, VideoOutputShadowClassification::CONTRACT_CHANGED);
  ASSERT_TRUE(changed.transitionGeneration);
  EXPECT_NE(changed.transitionGeneration, first.transitionGeneration);
  ASSERT_TRUE(observer.Coordinator().GetPending());
  EXPECT_EQ(observer.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(observer.Coordinator().GetActive());
  EXPECT_TRUE(observer.Coordinator().GetRetiring().empty());
  EXPECT_FALSE(observer.Coordinator().GetPending()->preparedResources.surface);
  EXPECT_FALSE(observer.Coordinator().GetPending()->preparedResources.metadata);
  EXPECT_FALSE(observer.Coordinator().GetPending()->preparedResources.target);
  EXPECT_FALSE(observer.Coordinator().GetPending()->preparedResources.gui);
}

TEST(TestVideoOutputShadow, MissingPreparationIsTypedAndTransitionOnly)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  auto command = Command();
  command.preparation.reset();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  ASSERT_TRUE(event->command);
  const auto delivered = *event->command;
  EXPECT_TRUE(delivered.IsTransportValid());
  EXPECT_TRUE(mailbox.Empty());
  const auto first = observer.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(first.classification, VideoOutputShadowClassification::REJECTED);
  EXPECT_EQ(first.reason, VideoOutputShadowReason::MISSING_ADAPTER_PREPARATION);
  EXPECT_TRUE(first.shouldLog);
  ASSERT_TRUE(observer.Authorization());
  ASSERT_TRUE(observer.CurrentCommand());
  EXPECT_EQ(observer.Authorization()->identity.epoch, delivered.authorization.identity.epoch);
  EXPECT_EQ(observer.Authorization()->identity.sequence, delivered.authorization.identity.sequence);
  EXPECT_EQ(observer.Authorization()->identity.timelineGeneration,
            delivered.authorization.identity.timelineGeneration);
  EXPECT_EQ(observer.Authorization()->handle, delivered.authorization.handle);
  EXPECT_EQ(observer.Authorization()->rendererGeneration, delivered.authorization.rendererGeneration);
  EXPECT_EQ(observer.Authorization()->displayGeneration, delivered.authorization.displayGeneration);
  EXPECT_EQ(observer.Authorization()->settingsGeneration, delivered.authorization.settingsGeneration);
  EXPECT_EQ(observer.CurrentCommand()->mailboxGeneration, delivered.mailboxGeneration);
  EXPECT_EQ(observer.CurrentCommand()->qualificationGeneration,
            delivered.qualificationGeneration);
  EXPECT_EQ(observer.CurrentCommand()->policy.desiredOutput.encoding,
            delivered.policy.desiredOutput.encoding);
  EXPECT_EQ(observer.CurrentCommand()->policy.desiredOutput.mode,
            delivered.policy.desiredOutput.mode);
  EXPECT_FALSE(observer.Coordinator().GetPending());
  EXPECT_FALSE(observer.Coordinator().GetActive());
  EXPECT_TRUE(observer.Coordinator().GetRetiring().empty());

  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto repeated = observer.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(repeated.reason, first.reason);
  EXPECT_FALSE(repeated.shouldLog);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_EQ(observer.Observe(*event, mailbox.QualificationGeneration()).classification,
            VideoOutputShadowClassification::STALE_INVALIDATION);
  EXPECT_FALSE(observer.Authorization());
  EXPECT_FALSE(observer.CurrentCommand());
}

TEST(TestVideoOutputShadow, MissingPreparationMalformedCommandDoesNotRetainAuthority)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  auto command = Command();
  command.preparation.reset();
  command.policy.rendererGeneration = 0;
  ASSERT_FALSE(command.IsTransportValid());
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);

  const auto observation = observer.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(observation.classification, VideoOutputShadowClassification::REJECTED);
  EXPECT_EQ(observation.reason, VideoOutputShadowReason::INVALID_COMMAND_TRANSPORT);
  EXPECT_FALSE(observer.Authorization());
  EXPECT_FALSE(observer.CurrentCommand());
  EXPECT_FALSE(observer.Coordinator().GetPending());
}

TEST(TestVideoOutputShadow, ThousandsOfPublicationsCoalesceToLatestCommand)
{
  CurrentOutputAuthorizationMailbox mailbox;
  for (uint64_t sequence = 1; sequence <= 10000; ++sequence)
  {
    ASSERT_EQ(mailbox.Publish(Command(sequence)), CurrentOutputMailboxResult::PUBLISHED);
    EXPECT_LE(mailbox.PendingCount(), 1U);
  }

  const auto event = mailbox.Take();
  ASSERT_TRUE(event && event->command);
  EXPECT_EQ(event->command->authorization.identity.sequence, 10000U);
  EXPECT_TRUE(mailbox.Empty());
}

TEST(TestVideoOutputShadow, InvalidationOfTakenCommandWinsBeforeObservation)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  ASSERT_EQ(mailbox.Publish(Command()), CurrentOutputMailboxResult::PUBLISHED);
  const auto command = mailbox.Take();
  ASSERT_TRUE(command);
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);

  const auto rejected = observer.Observe(*command, mailbox.QualificationGeneration());
  EXPECT_EQ(rejected.classification, VideoOutputShadowClassification::REJECTED);
  EXPECT_EQ(rejected.reason, VideoOutputShadowReason::STALE_MAILBOX_GENERATION);
  EXPECT_FALSE(observer.Coordinator().GetPending());

  const auto invalidation = mailbox.Take();
  ASSERT_TRUE(invalidation);
  const auto cleared = observer.Observe(*invalidation, mailbox.QualificationGeneration());
  EXPECT_EQ(cleared.classification, VideoOutputShadowClassification::STALE_INVALIDATION);
}

TEST(TestVideoOutputShadow, StaleInvalidationCannotClearNewerIntent)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  const auto oldInvalidation = mailbox.Take();
  ASSERT_TRUE(oldInvalidation);
  ASSERT_EQ(observer.Observe(*oldInvalidation, mailbox.QualificationGeneration()).classification,
            VideoOutputShadowClassification::STALE_INVALIDATION);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  auto currentInvalidation = mailbox.Take();
  ASSERT_TRUE(currentInvalidation);
  ASSERT_EQ(
      observer.Observe(*currentInvalidation, mailbox.QualificationGeneration()).classification,
      VideoOutputShadowClassification::STALE_INVALIDATION);
  ASSERT_EQ(mailbox.Publish(Command(7)), CurrentOutputMailboxResult::PUBLISHED);
  auto command = mailbox.Take();
  ASSERT_TRUE(command);
  ASSERT_EQ(observer.Observe(*command, mailbox.QualificationGeneration()).classification,
            VideoOutputShadowClassification::NEW_AUTHORIZATION);

  const auto stale = observer.Observe(*oldInvalidation, mailbox.QualificationGeneration());
  EXPECT_EQ(stale.classification, VideoOutputShadowClassification::REJECTED);
  EXPECT_EQ(stale.reason, VideoOutputShadowReason::STALE_MAILBOX_GENERATION);
  ASSERT_TRUE(observer.Coordinator().GetPending());
  EXPECT_EQ(observer.Authorization()->identity.sequence, 7U);
}

TEST(TestVideoOutputShadow, GenerationExhaustionIsFailureAtomic)
{
  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  VideoOutputShadowTestAccess::SetMailboxGenerations(
      mailbox, std::numeric_limits<uint64_t>::max() - 1, std::numeric_limits<uint64_t>::max());
  const auto pendingBefore = mailbox.PendingCount();
  EXPECT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::GENERATION_EXHAUSTED);
  EXPECT_EQ(mailbox.QualificationGeneration(), std::numeric_limits<uint64_t>::max());
  EXPECT_EQ(mailbox.PendingCount(), pendingBefore);

  VideoOutputShadowTestAccess::SetMailboxGenerations(mailbox, std::numeric_limits<uint64_t>::max(),
                                                     std::numeric_limits<uint64_t>::max() - 1);
  EXPECT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::GENERATION_EXHAUSTED);
  EXPECT_EQ(mailbox.PendingCount(), pendingBefore);
}

TEST(TestVideoOutputShadow, ObservationGenerationExhaustionPreservesIntentAndDiagnostics)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  ASSERT_EQ(mailbox.Publish(Command()), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  ASSERT_EQ(observer.Observe(*event, mailbox.QualificationGeneration()).classification,
            VideoOutputShadowClassification::NEW_AUTHORIZATION);
  const auto authorization = observer.Authorization();
  const auto transition = observer.Coordinator().GetPending()->transitionGeneration;

  VideoOutputShadowTestAccess::SetObservationGeneration(observer,
                                                        std::numeric_limits<uint64_t>::max());
  ASSERT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Peek();
  ASSERT_TRUE(event);
  const auto exhausted = observer.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(exhausted.reason, VideoOutputShadowReason::GENERATION_EXHAUSTED);
  EXPECT_FALSE(exhausted.shouldLog);
  ASSERT_TRUE(observer.Authorization());
  EXPECT_EQ(observer.Authorization()->identity.sequence, authorization->identity.sequence);
  EXPECT_EQ(observer.Coordinator().GetPending()->transitionGeneration, transition);
  EXPECT_EQ(mailbox.PendingCount(), 1U);
}

TEST(TestVideoOutputShadow, DiagnosticsAreTransitionOnlyAcrossChangeInvalidationAndRecovery)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputShadowObserver observer;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(observer.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_FALSE(observer.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Publish(Command(3, OutputEncoding::SDR_BT709)),
            CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(observer.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(observer.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Publish(Command(4)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(observer.Observe(*event, mailbox.QualificationGeneration()).shouldLog);
}
