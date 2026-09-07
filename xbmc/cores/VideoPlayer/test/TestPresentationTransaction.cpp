/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/PresentationTransaction.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
class AuthorizationValidator final : public IRendererPresentationAuthorizationValidator
{
public:
  explicit AuthorizationValidator(RendererPresentationAuthorization current) : m_current(current) {}

  [[nodiscard]] bool IsCurrent(
      const RendererPresentationAuthorization& authorization) const override
  {
    return m_current.identity.epoch == authorization.identity.epoch &&
           m_current.identity.sequence == authorization.identity.sequence &&
           m_current.identity.timelineGeneration == authorization.identity.timelineGeneration &&
           m_current.handle == authorization.handle &&
           m_current.rendererExecutionGeneration == authorization.rendererExecutionGeneration;
  }

private:
  RendererPresentationAuthorization m_current;
};

PresentationTransactionPreparation Preparation(uint64_t presentationSequence = 7,
                                               uint64_t handleGeneration = 23)
{
  PresentationTransactionPreparation preparation;
  preparation.presentation = {3, presentationSequence, 11};
  preparation.frame = {4, handleGeneration};
  preparation.rendererSlot = {2, 31};
  preparation.pts = 42.0;
  preparation.fieldRealization = {};
  VideoColorRenderRequest request;
  request.identity = preparation.presentation;
  request.handle = preparation.frame;
  request.rendererGeneration = 17;
  request.rendererExecutionGeneration = 19;
  request.displayGeneration = 29;
  request.settingsGeneration = 37;
  preparation.execution = QualifiedVideoExecution::Process(request);
  preparation.resources =
      PresentationResourceSet::SinglePrimary(preparation.presentation, preparation.frame);
  preparation.executionContext = {GraphicsBackendType::OPENGL,
                                  GraphicsPhysicalDeviceIdentity::UNKNOWN, 41};
  preparation.executionDomain = {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 43};
  return preparation;
}

RendererPresentationAuthorization Authorization(const PresentationTransaction& transaction)
{
  return {transaction.identity.presentation, transaction.identity.frame,
          transaction.execution.RendererExecutionGeneration(), std::nullopt};
}
} // unnamed namespace

TEST(PresentationTransactionTest, PreparationBindsAllExistingOwnershipIdentities)
{
  PresentationTransactionFactory factory;
  const auto result = factory.Prepare(Preparation());

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_TRUE(result.transaction.IsStructurallyValid());
  EXPECT_FALSE(result.transaction.IsAuthorizedForNativeIssue());
  EXPECT_EQ(result.transaction.identity.presentation.sequence, 7U);
  EXPECT_EQ(result.transaction.identity.frame.generation, 23U);
  EXPECT_EQ(result.transaction.identity.rendererSlot.generation, 31U);
  EXPECT_EQ(result.transaction.identity.transactionGeneration, 1U);
}

TEST(PresentationTransactionTest, LayeredContributionFactsSurviveTransactionLifetime)
{
  PresentationTransactionFactory factory;
  auto preparation = Preparation();
  auto& contributors = preparation.execution.contributors;
  contributors.primary = {71, 11};
  contributors.enhancement = {{72, 11}, 5, 1.0, 1.0, std::nullopt};
  contributors.association = {{9, 61},
                              11,
                              LayeredContributionFormat::LCEVC,
                              LayeredContributionAuthority::CONTAINER_DEMUX,
                              contributors.primary,
                              contributors.enhancement->identity};

  const auto prepared = factory.Prepare(preparation);
  ASSERT_TRUE(prepared.IsAccepted());
  EXPECT_EQ(prepared.transaction.execution.contributors.association, contributors.association);

  const auto authorization = Authorization(prepared.transaction);
  AuthorizationValidator validator(authorization);
  const auto authorized = factory.Authorize(prepared.transaction, authorization, validator);
  ASSERT_TRUE(authorized.IsAccepted());
  EXPECT_EQ(authorized.transaction.execution.contributors.association, contributors.association);
}

TEST(PresentationTransactionTest, ExactEnhancementLeaseSurvivesTransactionLifetime)
{
  PresentationTransactionFactory factory;
  auto preparation = Preparation();
  preparation.execution.contributors.primary = {71, 11};
  preparation.execution.contributors.enhancement = {{71, 11}, 5, 1.0, 1.0, std::nullopt};
  preparation.resources.auxiliaryResources = {
      {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
       PresentationResourceLeaseIdentity{71, 5}}};

  const auto prepared = factory.Prepare(preparation);
  ASSERT_TRUE(prepared.IsAccepted());
  ASSERT_EQ(prepared.transaction.resources.auxiliaryResources.size(), 1U);
  EXPECT_EQ(prepared.transaction.resources.auxiliaryResources.front().role,
            PresentationResourceRole::ENHANCEMENT_LAYER);
  EXPECT_EQ(prepared.transaction.resources.auxiliaryResources.front().auxiliaryIdentity,
            (std::optional<PresentationResourceLeaseIdentity>{{71, 5}}));

  const auto authorization = Authorization(prepared.transaction);
  AuthorizationValidator validator(authorization);
  const auto authorized = factory.Authorize(prepared.transaction, authorization, validator);
  ASSERT_TRUE(authorized.IsAccepted());
  EXPECT_EQ(authorized.transaction.resources.auxiliaryResources,
            prepared.transaction.resources.auxiliaryResources);
}

TEST(PresentationTransactionTest, PreparationRejectsMismatchedQualifiedExecution)
{
  PresentationTransactionFactory factory;
  auto preparation = Preparation();
  std::get<VideoColorRenderRequest>(preparation.execution.value).handle.generation++;

  const auto result = factory.Prepare(preparation);
  EXPECT_EQ(result.status, PresentationTransactionStatus::INVALID_PREPARATION);
  EXPECT_FALSE(result.transaction.identity.IsValid());
}

TEST(PresentationTransactionTest, AuthorizationIsTheOnlyNativeIssueTransition)
{
  PresentationTransactionFactory factory;
  const auto prepared = factory.Prepare(Preparation());
  ASSERT_TRUE(prepared.IsAccepted());

  const auto authorization = Authorization(prepared.transaction);
  AuthorizationValidator validator(authorization);
  const auto authorized = factory.Authorize(prepared.transaction, authorization, validator);

  ASSERT_TRUE(authorized.IsAccepted());
  EXPECT_TRUE(authorized.transaction.IsAuthorizedForNativeIssue());
  EXPECT_EQ(authorized.transaction.state, PresentationTransactionState::AUTHORIZED);
}

TEST(PresentationTransactionTest, StaleAuthorizationCannotAuthorizePreparedTransaction)
{
  PresentationTransactionFactory factory;
  const auto prepared = factory.Prepare(Preparation());
  ASSERT_TRUE(prepared.IsAccepted());

  auto authorization = Authorization(prepared.transaction);
  AuthorizationValidator validator(authorization);
  ++authorization.handle.generation;
  const auto result = factory.Authorize(prepared.transaction, authorization, validator);

  EXPECT_EQ(result.status, PresentationTransactionStatus::INVALID_AUTHORIZATION);
  EXPECT_FALSE(result.transaction.IsAuthorizedForNativeIssue());
}

TEST(PresentationTransactionTest, RevokedAuthorizationCannotAuthorizePreparedTransaction)
{
  PresentationTransactionFactory factory;
  const auto prepared = factory.Prepare(Preparation());
  ASSERT_TRUE(prepared.IsAccepted());

  const auto authorization = Authorization(prepared.transaction);
  auto current = authorization;
  ++current.handle.generation;
  AuthorizationValidator validator(current);
  const auto result = factory.Authorize(prepared.transaction, authorization, validator);

  EXPECT_EQ(result.status, PresentationTransactionStatus::AUTHORIZATION_REVOKED);
  EXPECT_FALSE(result.transaction.IsAuthorizedForNativeIssue());
}

TEST(PresentationTransactionTest, PreExecutionCancellationAndAbortAreTerminal)
{
  PresentationTransactionFactory factory;
  const auto prepared = factory.Prepare(Preparation());
  ASSERT_TRUE(prepared.IsAccepted());

  const auto cancelled =
      factory.CancelPreExecution(prepared.transaction, PresentationTransactionInvalidation::SEEK);
  ASSERT_TRUE(cancelled.IsAccepted());
  EXPECT_EQ(cancelled.transaction.state, PresentationTransactionState::CANCELLED);
  EXPECT_TRUE(cancelled.transaction.IsStructurallyValid());

  const auto aborted = factory.AbortPreExecution(
      prepared.transaction, PresentationTransactionInvalidation::EXECUTION_PRECONDITION_FAILED);
  ASSERT_TRUE(aborted.IsAccepted());
  EXPECT_EQ(aborted.transaction.state, PresentationTransactionState::ABORTED);
  EXPECT_TRUE(aborted.transaction.IsStructurallyValid());

  const auto authorization = Authorization(prepared.transaction);
  AuthorizationValidator validator(authorization);
  EXPECT_EQ(factory.Authorize(cancelled.transaction, authorization, validator).status,
            PresentationTransactionStatus::INVALID_TRANSITION);
  EXPECT_EQ(factory.Authorize(aborted.transaction, authorization, validator).status,
            PresentationTransactionStatus::INVALID_TRANSITION);
}

TEST(PresentationTransactionTest, DiagnosticGenerationDistinguishesRepeatedAttempts)
{
  PresentationTransactionFactory factory;
  const auto first = factory.Prepare(Preparation());
  const auto second = factory.Prepare(Preparation());

  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_EQ(first.transaction.identity.presentation.epoch,
            second.transaction.identity.presentation.epoch);
  EXPECT_EQ(first.transaction.identity.presentation.sequence,
            second.transaction.identity.presentation.sequence);
  EXPECT_EQ(first.transaction.identity.presentation.timelineGeneration,
            second.transaction.identity.presentation.timelineGeneration);
  EXPECT_EQ(first.transaction.identity.frame, second.transaction.identity.frame);
  EXPECT_NE(first.transaction.identity.transactionGeneration,
            second.transaction.identity.transactionGeneration);
  EXPECT_NE(first.transaction.identity, second.transaction.identity);
}

TEST(PresentationTransactionTest, CompletionBindingRequiresTheExactTransactionSlotAndToken)
{
  PresentationTransactionFactory factory;
  const auto prepared = factory.Prepare(Preparation());
  ASSERT_TRUE(prepared.IsAccepted());
  const auto authorization = Authorization(prepared.transaction);
  AuthorizationValidator validator(authorization);
  const auto authorized = factory.Authorize(prepared.transaction, authorization, validator);
  ASSERT_TRUE(authorized.IsAccepted());

  const RendererWorkIdentity work{authorized.transaction.identity.rendererSlot,
                                  authorized.transaction.resources.primary, 47, {}};
  const RendererCompletionToken completion{authorized.transaction.executionContext, work,
                                            RendererCompletionState::PENDING};
  const auto binding =
      PresentationTransactionFactory::BindIssuedCompletion(authorized.transaction, work, completion);
  ASSERT_TRUE(binding.IsAccepted());
  EXPECT_EQ(binding.binding->transaction, authorized.transaction.identity);

  auto staleWork = work;
  ++staleWork.slot.generation;
  EXPECT_EQ(PresentationTransactionFactory::BindIssuedCompletion(
                authorized.transaction, staleWork,
                {authorized.transaction.executionContext, staleWork,
                 RendererCompletionState::PENDING})
                .status,
            PresentationTransactionCompletionBindingStatus::STALE_WORK);

  auto staleCompletion = completion;
  ++staleCompletion.executionContext.contextGeneration;
  EXPECT_EQ(PresentationTransactionFactory::BindIssuedCompletion(authorized.transaction, work,
                                                                  staleCompletion)
                .status,
            PresentationTransactionCompletionBindingStatus::INVALID_COMPLETION);
}
