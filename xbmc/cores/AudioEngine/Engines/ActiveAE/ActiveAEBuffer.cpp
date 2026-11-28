/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAEBuffer.h"

#include "ActiveAE.h"
#include "ActiveAEFilter.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>

using namespace ActiveAE;

namespace
{
// A6.6_R1C_STREAM_PROCESS_DIAG
// Failure diagnostics are bounded independently from the stream-boundary logs.
std::atomic<std::uint64_t> g_a66ProcessDiagIngestFail{0};
std::atomic<std::uint64_t> g_a66ProcessDiagAppendFail{0};

void LogA66ProcessIngestFailure(
    bool stateTaintedBefore,
    bool inputExact,
    unsigned int inputPcmState,
    std::uint64_t inputGeneration,
    std::uint64_t inputFirstSourceOrdinal,
    std::uint64_t inputLastSourceOrdinal,
    double inputStart,
    double inputEnd,
    double inputPhysicalDurationMs,
    double outputPhysicalScale,
    bool sameAuthority,
    bool sameStream,
    bool sameGeneration,
    std::uint64_t expectedNextSourceOrdinal,
    std::uint64_t actualFirstSourceOrdinal,
    double ptsDeltaMs)
{
  if (!IsAudioForensicTraceEnabled())
    return;

  const std::uint64_t carrier =
      g_a66ProcessDiagIngestFail.fetch_add(1, std::memory_order_relaxed) + 1;

  CLog::Log(
      LOGDEBUG,
      "A66PROC ingest-fail carrier={} stateTaintedBefore={} inputExact={} "
      "inputPcmState={} inputGeneration={} inputFirstSourceOrdinal={} "
      "inputLastSourceOrdinal={} inputStart={:.6f} inputEnd={:.6f} "
      "inputPhysicalDurationMs={:.6f} outputPhysicalScale={:.9f} "
      "sameAuthority={} sameStream={} sameGeneration={} "
      "expectedNextSourceOrdinal={} actualFirstSourceOrdinal={} ptsDeltaMs={:.6f}",
      carrier, stateTaintedBefore, inputExact, inputPcmState, inputGeneration,
      inputFirstSourceOrdinal, inputLastSourceOrdinal, inputStart, inputEnd,
      inputPhysicalDurationMs, outputPhysicalScale, sameAuthority, sameStream,
      sameGeneration, expectedNextSourceOrdinal, actualFirstSourceOrdinal,
      ptsDeltaMs);
}

void LogA66ProcessAppendFailure(const char* stage,
                                bool tainted,
                                unsigned int realisedFrames,
                                unsigned int realisedRate,
                                const CSampleBuffer& output)
{
  if (!IsAudioForensicTraceEnabled())
    return;

  const std::uint64_t carrier =
      g_a66ProcessDiagAppendFail.fetch_add(1, std::memory_order_relaxed) + 1;

  CLog::Log(
      LOGDEBUG,
      "A66PROC append-fail stage={} carrier={} tainted={} realisedFrames={} "
      "realisedRate={} exact={} pcmState={} class={} generation={} sequence={} "
      "sourceOrdinal={} pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} "
      "pcmStart={:.6f} pcmEnd={:.6f} samples={}",
      stage, carrier, tainted, realisedFrames, realisedRate,
      output.HasExactPcmPresentationInterval(),
      static_cast<unsigned int>(output.pcmPresentationIntervalState),
      static_cast<unsigned int>(output.audioSubmissionClass),
      output.audioSubmissionGeneration, output.audioSubmissionSequence,
      output.audioSourceOrdinal, output.pcmPresentationFirstSourceOrdinal,
      output.pcmPresentationLastSourceOrdinal, output.pcmPresentationStartPtsMs,
      output.pcmPresentationEndPtsMs, output.pkt ? output.pkt->nb_samples : 0);
}
} // unnamed namespace

CSoundPacket::CSoundPacket(const SampleConfig& conf, int samples) : config(conf)
{
  data = CActiveAE::AllocSoundSample(config, samples, bytes_per_sample, planes, linesize);
  max_nb_samples = samples;
  nb_samples = 0;
  pause_burst_ms = 0;
}

CSoundPacket::~CSoundPacket()
{
  if (data)
    CActiveAE::FreeSoundSample(data);
}

CSampleBuffer* CSampleBuffer::Acquire()
{
  refCount++;
  return this;
}

void CSampleBuffer::Return()
{
  refCount--;
  if (pool && refCount <= 0)
    pool->ReturnBuffer(this);
}

CActiveAEBufferPool::CActiveAEBufferPool(const AEAudioFormat& format) : m_format(format)
{
  if (m_format.m_dataFormat == AE_FMT_RAW)
  {
    m_format.m_frameSize = 1;
    m_format.m_frames = 61440;
    m_format.m_channelLayout.Reset();
    m_format.m_channelLayout += AE_CH_FC;
  }
}

CActiveAEBufferPool::~CActiveAEBufferPool()
{
  CSampleBuffer *buffer;
  while(!m_allSamples.empty())
  {
    buffer = m_allSamples.front();
    m_allSamples.pop_front();
    delete buffer;
  }
}

CSampleBuffer* CActiveAEBufferPool::GetFreeBuffer()
{
  CSampleBuffer* buf = NULL;

  if (!m_freeSamples.empty())
  {
    buf = m_freeSamples.front();
    m_freeSamples.pop_front();
    buf->refCount = 1;
    buf->centerMixLevel = M_SQRT1_2;

    // A6.6_01A_PCM_PROVENANCE_HYGIENE
    //
    // Storage reuse is never provenance reuse.
    buf->ClearAudioSubmissionProvenance();
  }
  return buf;
}

void CActiveAEBufferPool::ReturnBuffer(CSampleBuffer *buffer)
{
  buffer->pkt->nb_samples = 0;
  buffer->pkt->pause_burst_ms = 0;
  m_freeSamples.push_back(buffer);
}

bool CActiveAEBufferPool::Create(unsigned int totaltime)
{
  CSampleBuffer *buffer;
  SampleConfig config;
  config.fmt = CAEUtil::GetAVSampleFormat(m_format.m_dataFormat);
  config.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_format.m_dataFormat);
  config.dither_bits = CAEUtil::DataFormatToDitherBits(m_format.m_dataFormat);
  config.channels = m_format.m_channelLayout.Count();
  config.sample_rate = m_format.m_sampleRate;
  config.channel_layout = CAEUtil::GetAVChannelLayout(m_format.m_channelLayout);

  std::uint64_t requiredBuffers;
  if (m_format.m_dataFormat == AE_FMT_RAW)
  {
    const double bufferDurationMs = m_format.m_streamInfo.GetDuration();
    if (!std::isfinite(bufferDurationMs) || bufferDurationMs <= 0.0)
    {
      CLog::Log(LOGERROR,
                "CActiveAEBufferPool::Create - invalid RAW buffer duration");
      return false;
    }

    const long double exactBuffers = std::ceil(
        static_cast<long double>(totaltime) /
        static_cast<long double>(bufferDurationMs));
    if (!std::isfinite(exactBuffers) ||
        exactBuffers >
            static_cast<long double>(std::numeric_limits<std::uint64_t>::max()))
    {
      CLog::Log(LOGERROR,
                "CActiveAEBufferPool::Create - invalid RAW buffer count");
      return false;
    }

    requiredBuffers = static_cast<std::uint64_t>(exactBuffers);
  }
  else
  {
    if (m_format.m_sampleRate == 0 || m_format.m_frames == 0)
    {
      CLog::Log(LOGERROR,
                "CActiveAEBufferPool::Create - invalid PCM buffer format");
      return false;
    }

    const std::uint64_t numerator =
        static_cast<std::uint64_t>(totaltime) *
        static_cast<std::uint64_t>(m_format.m_sampleRate);
    const std::uint64_t denominator =
        static_cast<std::uint64_t>(m_format.m_frames) * 1000ULL;

    requiredBuffers = numerator / denominator;
    if (numerator % denominator != 0)
      ++requiredBuffers;
  }

  requiredBuffers = std::max<std::uint64_t>(requiredBuffers, 5);

  for (std::uint64_t n = 0; n < requiredBuffers; ++n)
  {
    buffer = new CSampleBuffer();
    buffer->pool = this;
    buffer->pkt = std::make_unique<CSoundPacket>(config, m_format.m_frames);

    m_allSamples.push_back(buffer);
    m_freeSamples.push_back(buffer);
  }

  return true;
}

// ----------------------------------------------------------------------------------
// Resample
// ----------------------------------------------------------------------------------

CActiveAEBufferPoolResample::CActiveAEBufferPoolResample(const AEAudioFormat& inputFormat,
                                                         const AEAudioFormat& outputFormat,
                                                         AEQuality quality)
  : CActiveAEBufferPool(outputFormat), m_inputFormat(inputFormat)
{
  if (m_inputFormat.m_dataFormat == AE_FMT_RAW)
  {
    m_format.m_frameSize = 1;
    m_format.m_frames = 61440;
    m_inputFormat.m_channelLayout.Reset();
    m_inputFormat.m_channelLayout += AE_CH_FC;
  }
  m_resampleQuality = quality;
}

CActiveAEBufferPoolResample::~CActiveAEBufferPoolResample()
{
  Flush();
}

bool CActiveAEBufferPoolResample::Create(
    unsigned int totaltime, bool remap, bool upmix, bool normalize, float sublevel)
{
  if (!CActiveAEBufferPool::Create(totaltime))
    return false;

  m_remap = remap;
  m_stereoUpmix = upmix;
  m_mixSubLevel = sublevel;

  m_normalize = true;
  if ((m_format.m_channelLayout.Count() < m_inputFormat.m_channelLayout.Count() && !normalize))
    m_normalize = false;

  if (m_inputFormat.m_channelLayout != m_format.m_channelLayout ||
      m_inputFormat.m_sampleRate != m_format.m_sampleRate ||
      m_inputFormat.m_dataFormat != m_format.m_dataFormat ||
      m_inputFormat.m_frames != m_format.m_frames || m_changeResampler)
  {
    ChangeResampler();
  }
  return true;
}

void CActiveAEBufferPoolResample::ChangeResampler()
{
  // A6.6_01B2_FILTER_RESET
  //
  // A new filter instance cannot inherit presentation ancestry from the
  // previous resampler.
  m_pcmPresentationState.Reset();

  m_resampler = CAEResampleFactory::Create();

  SampleConfig dstConfig, srcConfig;
  dstConfig.channel_layout = CAEUtil::GetAVChannelLayout(m_format.m_channelLayout);
  dstConfig.channels = m_format.m_channelLayout.Count();
  dstConfig.sample_rate = m_format.m_sampleRate;
  dstConfig.fmt = CAEUtil::GetAVSampleFormat(m_format.m_dataFormat);
  dstConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_format.m_dataFormat);
  dstConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_format.m_dataFormat);

  srcConfig.channel_layout = CAEUtil::GetAVChannelLayout(m_inputFormat.m_channelLayout);
  srcConfig.channels = m_inputFormat.m_channelLayout.Count();
  srcConfig.sample_rate = m_inputFormat.m_sampleRate;
  srcConfig.fmt = CAEUtil::GetAVSampleFormat(m_inputFormat.m_dataFormat);
  srcConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_inputFormat.m_dataFormat);
  srcConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_inputFormat.m_dataFormat);

  m_resampler->Init(dstConfig, srcConfig, m_stereoUpmix, m_normalize, m_centerMixLevel,
                    m_remap ? &m_format.m_channelLayout : nullptr, m_resampleQuality,
                    m_forceResampler, m_mixSubLevel);

  m_changeResampler = false;
}

bool CActiveAEBufferPoolResample::ResampleBuffers(int64_t timestamp)
{
  bool busy = false;
  CSampleBuffer *in;

  if (!m_resampler)
  {
    if (m_changeResampler)
    {
      if (m_changeResampler)
        ChangeResampler();
      return true;
    }
    while(!m_inputSamples.empty())
    {
      in = m_inputSamples.front();
      m_inputSamples.pop_front();
      if (timestamp)
      {
        in->timestamp = timestamp;
      }
      m_outputSamples.push_back(in);
      busy = true;
    }
  }
  else if (m_procSample || !m_freeSamples.empty())
  {
    int free_samples;
    if (m_procSample)
      free_samples = m_procSample->pkt->max_nb_samples - m_procSample->pkt->nb_samples;
    else
      free_samples = m_format.m_frames;

    bool skipInput = false;
    // avoid that ffmpeg resample buffer grows too large
    if (!m_resampler->WantsNewSamples(free_samples) && !m_empty)
      skipInput = true;

    bool hasInput = !m_inputSamples.empty();

    if (hasInput || skipInput || m_drain || m_changeResampler)
    {
      if (!m_procSample)
      {
        m_procSample = GetFreeBuffer();
      }

      if (hasInput && !skipInput && !m_changeResampler)
      {
        in = m_inputSamples.front();
        if (in->centerMixLevel != m_centerMixLevel)
        {
          m_centerMixLevel = in->centerMixLevel;
          m_changeResampler = true;
          in = nullptr;
        }
        else
          m_inputSamples.pop_front();
      }
      else
        in = nullptr;

      // A6.6_01B2_INPUT_ANCESTRY
      //
      // RAW does not use the linear PCM interval domain.
      //
      // For PCM, ingest before the processing side effect. If exact ancestry
      // cannot be proven, clear any partially built output carrier immediately
      // and keep this filter instance fail-closed until its next reset.
      if (in &&
          m_inputFormat.m_dataFormat != AE_FMT_RAW)
      {
        const double inputPhysicalDurationMs =
            in->pkt->config.sample_rate > 0
                ? static_cast<double>(
                      in->pkt->nb_samples) *
                      1000.0 /
                      static_cast<double>(
                          in->pkt->config.sample_rate)
                : 0.0;

        // A6.6_01B2C_TRANSFORM_TIME_MAPPING
        //
        // SWR's RR changes physical output duration relative to this input
        // operation. Snapshot it with the source interval so a later RR
        // change cannot retroactively alter buffered ancestry.
        const bool stateTaintedBefore =
            m_pcmPresentationState.IsTainted();
        const bool inputExact =
            in->HasExactPcmPresentationInterval();
        const auto& sourceInterval =
            m_pcmPresentationState.SourceIntervalForTest();
        const bool stateHasSource =
            m_pcmPresentationState.HasExactSourceDomain();
        const bool sameAuthority =
            stateHasSource &&
            sourceInterval.pcmPresentationAuthority ==
                in->pcmPresentationAuthority;
        const bool sameStream =
            stateHasSource &&
            sourceInterval.pcmPresentationStreamId ==
                in->pcmPresentationStreamId;
        const bool sameGeneration =
            stateHasSource &&
            sourceInterval.pcmPresentationGeneration ==
                in->pcmPresentationGeneration;
        const std::uint64_t expectedNextSourceOrdinal =
            stateHasSource &&
                    sourceInterval.pcmPresentationLastSourceOrdinal != UINT64_MAX
                ? sourceInterval.pcmPresentationLastSourceOrdinal + 1
                : 0;
        const double ptsDeltaMs =
            stateHasSource
                ? in->pcmPresentationStartPtsMs -
                      sourceInterval.pcmPresentationEndPtsMs
                : 0.0;

        const bool ingestAccepted =
            m_pcmPresentationState.Ingest(
                *in,
                inputPhysicalDurationMs,
                m_resampleRatio,
                kPcmPresentationTimestampQuantizationToleranceMs);
        if (!ingestAccepted)
        {
          // A6.6_R1C_STREAM_PROCESS_DIAG
          LogA66ProcessIngestFailure(
              stateTaintedBefore, inputExact,
              static_cast<unsigned int>(in->pcmPresentationIntervalState),
              in->pcmPresentationGeneration,
              in->pcmPresentationFirstSourceOrdinal,
              in->pcmPresentationLastSourceOrdinal,
              in->pcmPresentationStartPtsMs,
              in->pcmPresentationEndPtsMs,
              inputPhysicalDurationMs,
              m_resampleRatio,
              sameAuthority,
              sameStream,
              sameGeneration,
              expectedNextSourceOrdinal,
              in->pcmPresentationFirstSourceOrdinal,
              ptsDeltaMs);
          m_procSample->ClearAudioSubmissionProvenance();
        }
      }

      int start = m_procSample->pkt->nb_samples *
                  m_procSample->pkt->bytes_per_sample *
                  m_procSample->pkt->config.channels /
                  m_procSample->pkt->planes;

      for(int i=0; i<m_procSample->pkt->planes; i++)
      {
        m_planes[i] = m_procSample->pkt->data[i] + start;
      }

      int out_samples = m_resampler->Resample(m_planes,
                                              m_procSample->pkt->max_nb_samples - m_procSample->pkt->nb_samples,
                                              in ? in->pkt->data : NULL,
                                              in ? in->pkt->nb_samples : 0,
                                              m_resampleRatio);

      bool resampleError = false;

      // in case of error, trigger re-create of resampler
      if (out_samples < 0)
      {
        out_samples = 0;
        m_changeResampler = true;
        resampleError = true;
      }

      // A6.6_01B2_REALISED_OUTPUT
      //
      // Exact presentation duration comes from PCM frames ACTUALLY emitted by
      // the filter, not from decoder byte counts and not by proportionally
      // dividing source packet duration.
      if (m_inputFormat.m_dataFormat != AE_FMT_RAW)
      {
        if (resampleError)
        {
          m_pcmPresentationState.Taint();
          m_procSample->ClearAudioSubmissionProvenance();
        }
        else if (out_samples > 0)
        {
          const unsigned int realisedFrames =
              static_cast<unsigned int>(out_samples);
          const unsigned int realisedRate =
              m_format.m_sampleRate;
          if (!m_pcmPresentationState.AppendOutput(
                  *m_procSample,
                  realisedFrames,
                  realisedRate,
                  kPcmPresentationTimestampQuantizationToleranceMs))
          {
            // A6.6_R1C_STREAM_PROCESS_DIAG
            LogA66ProcessAppendFailure(
                "resample", m_pcmPresentationState.IsTainted(), realisedFrames,
                realisedRate, *m_procSample);
            m_pcmPresentationState.Taint();
            m_procSample->ClearAudioSubmissionProvenance();
          }
        }
      }

      m_procSample->pkt->nb_samples += out_samples;
      busy = true;
      m_empty = (out_samples == 0);

      if (in)
      {
        if (!timestamp)
        {
          if (in->timestamp)
            m_lastSamplePts = in->timestamp;
          else
            in->pkt_start_offset = 0;
        }
        else
        {
          m_lastSamplePts = timestamp;
          in->pkt_start_offset = 0;
        }

        // pts of last sample we added to the buffer
        m_lastSamplePts += static_cast<int64_t>(in->pkt->nb_samples - in->pkt_start_offset) * 1000 /
                           in->pkt->config.sample_rate;
      }

      // calculate pts for last sample in m_procSample
      int bufferedSamples = m_resampler->GetBufferedSamples();
      m_procSample->pkt_start_offset = m_procSample->pkt->nb_samples;
      m_procSample->timestamp =
          m_lastSamplePts - static_cast<int64_t>(bufferedSamples) * 1000 / m_format.m_sampleRate;

      if ((m_drain || m_changeResampler) && m_empty)
      {
        if (m_fillPackets && m_procSample->pkt->nb_samples != 0)
        {
          // A6.6_01B2_PADDING_IS_NONMEDIA
          //
          // The allocation now contains synthetic zero padding in addition to
          // realised MEDIA PCM. A singular exact MEDIA interval may no longer
          // describe the complete carrier.
          m_procSample->ClearAudioSubmissionProvenance();
          m_pcmPresentationState.Taint();

          // pad with zero
          start = m_procSample->pkt->nb_samples *
                  m_procSample->pkt->bytes_per_sample *
                  m_procSample->pkt->config.channels /
                  m_procSample->pkt->planes;
          for(int i=0; i<m_procSample->pkt->planes; i++)
          {
            memset(m_procSample->pkt->data[i]+start, 0, m_procSample->pkt->linesize-start);
          }
        }

        // check if draining is finished
        if (m_drain && m_procSample->pkt->nb_samples == 0)
        {
          m_procSample->Return();
          busy = false;
        }
        else
          m_outputSamples.push_back(m_procSample);

        m_procSample = NULL;

        // A6.6_01B2_DRAIN_RETIRE
        //
        // m_empty proves the filter produced no further buffered output on
        // this drain pass. Any final emitted buffer already owns its copied
        // transformed interval; the filter-held ancestry can now retire.
        if (m_drain)
          m_pcmPresentationState.Reset();

        if (m_changeResampler)
          ChangeResampler();
      }
      // some methods like encode require completely filled packets
      else if (!m_fillPackets || (m_procSample->pkt->nb_samples == m_procSample->pkt->max_nb_samples))
      {
        m_outputSamples.push_back(m_procSample);
        m_procSample = NULL;
      }

      if (in)
        in->Return();
    }
  }
  return busy;
}

void CActiveAEBufferPoolResample::ConfigureResampler(bool normalizelevels,
                                                     bool stereoupmix,
                                                     AEQuality quality,
                                                     float sublevel)
{
  bool normalize = true;
  if ((m_format.m_channelLayout.Count() < m_inputFormat.m_channelLayout.Count()) && !normalizelevels)
  {
    normalize = false;
  }

  if (m_normalize != normalize || m_resampleQuality != quality)
  {
    m_changeResampler = true;
  }

  m_resampleQuality = quality;
  m_normalize = normalize;
}

float CActiveAEBufferPoolResample::GetDelay()
{
  float delay = 0;
  std::deque<CSampleBuffer*>::iterator itBuf;

  if (m_procSample)
    delay += (float)m_procSample->pkt->nb_samples / m_procSample->pkt->config.sample_rate;

  for(itBuf=m_inputSamples.begin(); itBuf!=m_inputSamples.end(); ++itBuf)
  {
    delay += (float)(*itBuf)->pkt->nb_samples / (*itBuf)->pkt->config.sample_rate;
  }

  for(itBuf=m_outputSamples.begin(); itBuf!=m_outputSamples.end(); ++itBuf)
  {
    delay += (float)(*itBuf)->pkt->nb_samples / (*itBuf)->pkt->config.sample_rate;
  }

  if (m_resampler)
  {
    int samples = m_resampler->GetBufferedSamples();
    delay += (float)samples / m_format.m_sampleRate;
  }

  return delay;
}

void CActiveAEBufferPoolResample::Flush()
{
  // A6.6_01B2_FLUSH_RETIRE
  m_pcmPresentationState.Reset();

  if (m_procSample)
  {
    m_procSample->Return();
    m_procSample = NULL;
  }
  while (!m_inputSamples.empty())
  {
    m_inputSamples.front()->Return();
    m_inputSamples.pop_front();
  }
  while (!m_outputSamples.empty())
  {
    m_outputSamples.front()->Return();
    m_outputSamples.pop_front();
  }
  if (m_resampler)
    ChangeResampler();
}

void CActiveAEBufferPoolResample::SetDrain(bool drain)
{
  m_drain = drain;
}

void CActiveAEBufferPoolResample::SetRR(double rr)
{
  m_resampleRatio = rr;
}

double CActiveAEBufferPoolResample::GetRR() const
{
  return m_resampleRatio;
}

void CActiveAEBufferPoolResample::FillBuffer()
{
  m_fillPackets = true;
}

bool CActiveAEBufferPoolResample::DoesNormalize() const
{
  return m_normalize;
}

void CActiveAEBufferPoolResample::ForceResampler(bool force)
{
  m_forceResampler = force;
}


// ----------------------------------------------------------------------------------
// Atempo
// ----------------------------------------------------------------------------------

CActiveAEBufferPoolAtempo::CActiveAEBufferPoolAtempo(const AEAudioFormat& format) : CActiveAEBufferPool(format)
{
  m_drain = false;
  m_empty = true;
  m_tempo = 1.0;
  m_changeFilter = false;
  m_procSample = nullptr;
  m_fillPackets = false;
}

CActiveAEBufferPoolAtempo::~CActiveAEBufferPoolAtempo()
{
  Flush();
}

bool CActiveAEBufferPoolAtempo::Create(unsigned int totaltime)
{
  if (!CActiveAEBufferPool::Create(totaltime))
    return false;

  m_pTempoFilter = std::make_unique<CActiveAEFilter>();
  m_pTempoFilter->Init(CAEUtil::GetAVSampleFormat(m_format.m_dataFormat), m_format.m_sampleRate, CAEUtil::GetAVChannelLayout(m_format.m_channelLayout));

  return true;
}

void CActiveAEBufferPoolAtempo::ChangeFilter()
{
  // A6.6_01B3_FILTER_RESET
  //
  // The new atempo graph may not inherit transform ancestry from
  // the graph that was just drained or closed.
  m_pcmPresentationState.Reset();

  m_pTempoFilter->SetTempo(m_tempo);
  m_changeFilter = false;
}

bool CActiveAEBufferPoolAtempo::ProcessBuffers()
{
  bool busy = false;
  CSampleBuffer *in;

  if (!m_pTempoFilter->IsActive())
  {
    if (m_changeFilter)
    {
      if (m_changeFilter)
        ChangeFilter();
      return true;
    }
    while(!m_inputSamples.empty())
    {
      in = m_inputSamples.front();
      m_inputSamples.pop_front();

      // Update sample PTS and extrapolate missing timestamps for atempo processing
      if (in->timestamp)
      {
        m_lastSamplePts = in->timestamp;
      }
      else
      {
        in->pkt_start_offset = 0;
        in->timestamp = m_lastSamplePts;
      }

      m_lastSamplePts += static_cast<int64_t>(in->pkt->nb_samples - in->pkt_start_offset) * 1000 /
                         m_format.m_sampleRate;

      m_outputSamples.push_back(in);
      busy = true;
    }
  }
  else if (m_procSample || !m_freeSamples.empty())
  {
    bool skipInput = false;

    // avoid that bufferscr grows too large
    if (!m_pTempoFilter->NeedData())
      skipInput = true;

    bool hasInput = !m_inputSamples.empty();

    if (hasInput || skipInput || m_drain || m_changeFilter)
    {
      if (!m_procSample)
      {
        m_procSample = GetFreeBuffer();
      }

      if (hasInput && !skipInput && !m_changeFilter)
      {
        in = m_inputSamples.front();
        m_inputSamples.pop_front();
      }
      else
        in = nullptr;

      // A6.6_01B3_INPUT_ANCESTRY
      //
      // Snapshot the transform scale with this exact input operation.
      // A later SetTempo() cannot retroactively reinterpret PCM already
      // buffered by the current FFmpeg graph.
      if (in)
      {
        const double inputPhysicalDurationMs =
            in->pkt->config.sample_rate > 0
                ? static_cast<double>(
                      in->pkt->nb_samples) *
                      1000.0 /
                      static_cast<double>(
                          in->pkt->config.sample_rate)
                : 0.0;

        const double outputPhysicalScale =
            m_tempo > 0.0f
                ? 1.0 /
                      static_cast<double>(m_tempo)
                : 0.0;

        if (!m_pcmPresentationState.Ingest(
                *in,
                inputPhysicalDurationMs,
                outputPhysicalScale,
                kPcmPresentationTimestampQuantizationToleranceMs))
        {
          LogAudioForensic(
              "PCMTRACE atempo-ingest-rejected "
              "inputExact={} inputState={} stream={} "
              "generation={} firstOrdinal={} lastOrdinal={} "
              "startMs={:.6f} endMs={:.6f} "
              "physicalDurationMs={:.6f} scale={:.9f}",
              in->HasExactPcmPresentationInterval(),
              static_cast<unsigned int>(in->pcmPresentationIntervalState),
              in->pcmPresentationStreamId,
              in->pcmPresentationGeneration,
              in->pcmPresentationFirstSourceOrdinal,
              in->pcmPresentationLastSourceOrdinal,
              in->pcmPresentationStartPtsMs,
              in->pcmPresentationEndPtsMs,
              inputPhysicalDurationMs,
              outputPhysicalScale);
          m_procSample->ClearAudioSubmissionProvenance();
        }
      }

      int start = m_procSample->pkt->nb_samples *
                  m_procSample->pkt->bytes_per_sample *
                  m_procSample->pkt->config.channels /
                  m_procSample->pkt->planes;

      for (int i=0; i<m_procSample->pkt->planes; i++)
      {
        m_planes[i] = m_procSample->pkt->data[i] + start;
      }

      int out_samples = m_pTempoFilter->ProcessFilter(m_planes,
                                                      m_procSample->pkt->max_nb_samples - m_procSample->pkt->nb_samples,
                                                      in ? in->pkt->data : nullptr,
                                                      in ? in->pkt->nb_samples : 0,
                                                      in ? in->pkt->linesize * in->pkt->planes : 0);

      bool filterError = false;

      // in case of error, trigger re-create of filter
      if (out_samples < 0)
      {
        out_samples = 0;
        m_changeFilter = true;
        filterError = true;
      }

      // A6.6_01B3_REALISED_OUTPUT
      //
      // MEDIA time is projected only from PCM frames FFmpeg actually emits.
      //
      // If atempo produces materially more physical output than the exact
      // transformed source budget can authorize, the state fails closed.
      if (filterError)
      {
        m_pcmPresentationState.Taint();
        m_procSample->ClearAudioSubmissionProvenance();
      }
      else if (out_samples > 0)
      {
        const unsigned int realisedFrames =
            static_cast<unsigned int>(out_samples);
        const unsigned int realisedRate =
            m_format.m_sampleRate;
        if (!m_pcmPresentationState.AppendOutput(
                *m_procSample,
                realisedFrames,
                realisedRate,
                kPcmPresentationTimestampQuantizationToleranceMs))
        {
          // A6.6_R1C_STREAM_PROCESS_DIAG
          LogA66ProcessAppendFailure(
              "atempo", m_pcmPresentationState.IsTainted(), realisedFrames,
              realisedRate, *m_procSample);
          m_pcmPresentationState.Taint();
          m_procSample->ClearAudioSubmissionProvenance();
        }
      }

      m_procSample->pkt->nb_samples += out_samples;
      busy = true;
      m_empty = m_pTempoFilter->IsEof();

      if (in)
      {
        if (in->timestamp)
          m_lastSamplePts = in->timestamp;
        else
          in->pkt_start_offset = 0;

        // pts of last sample we added to the buffer
        m_lastSamplePts += static_cast<int64_t>(in->pkt->nb_samples - in->pkt_start_offset) * 1000 /
                           m_format.m_sampleRate;
      }

      // calculate pts for last sample in m_procSample
      int bufferedSamples = m_pTempoFilter->GetBufferedSamples();
      m_procSample->pkt_start_offset = m_procSample->pkt->nb_samples;
      m_procSample->timestamp =
          m_lastSamplePts - static_cast<int64_t>(bufferedSamples) * 1000 / m_format.m_sampleRate;

      if ((m_drain || m_changeFilter) && m_empty)
      {
        if (m_fillPackets && m_procSample->pkt->nb_samples != 0)
        {
          // A6.6_01B3_PADDING_IS_NONMEDIA
          //
          // Synthetic zeros share this realised carrier, so the complete
          // carrier can no longer have singular exact MEDIA provenance.
          m_procSample->ClearAudioSubmissionProvenance();
          m_pcmPresentationState.Taint();

          // pad with zero
          start = m_procSample->pkt->nb_samples *
          m_procSample->pkt->bytes_per_sample *
          m_procSample->pkt->config.channels /
          m_procSample->pkt->planes;
          for (int i=0; i<m_procSample->pkt->planes; i++)
          {
            memset(m_procSample->pkt->data[i]+start, 0, m_procSample->pkt->linesize-start);
          }
        }

        // check if draining is finished
        if (m_procSample->pkt->nb_samples == 0)
        {
          m_procSample->Return();
          if (m_drain)
            busy = false;
        }
        else
          m_outputSamples.push_back(m_procSample);

        m_procSample = nullptr;

        // A6.6_01B3_DRAIN_RETIRE
        //
        // m_empty is the FFmpeg EOF boundary. The final emitted buffer has
        // already copied its transformed interval, so filter-held ancestry
        // may now retire.
        if (m_drain)
          m_pcmPresentationState.Reset();

        if (m_changeFilter)
        {
          ChangeFilter();
        }
      }
      // some methods like encode require completely filled packets
      else if (!m_fillPackets || (m_procSample->pkt->nb_samples == m_procSample->pkt->max_nb_samples))
      {
        if (m_procSample->pkt->nb_samples == 0)
        {
          m_procSample->Return();
        }
        else
        {
          m_outputSamples.push_back(m_procSample);
        }
        m_procSample = nullptr;
      }

      if (in)
        in->Return();
    }
  }
  return busy;
}

void CActiveAEBufferPoolAtempo::Flush()
{
  // A6.6_01B3_FLUSH_RETIRE
  m_pcmPresentationState.Reset();

  if (m_procSample)
  {
    m_procSample->Return();
    m_procSample = nullptr;
  }
  while (!m_inputSamples.empty())
  {
    m_inputSamples.front()->Return();
    m_inputSamples.pop_front();
  }
  while (!m_outputSamples.empty())
  {
    m_outputSamples.front()->Return();
    m_outputSamples.pop_front();
  }
  if (m_pTempoFilter)
    ChangeFilter();
}

float CActiveAEBufferPoolAtempo::GetDelay()
{
  float delay = 0;

  if (m_procSample)
    delay += (float)m_procSample->pkt->nb_samples / m_procSample->pkt->config.sample_rate;

  for (auto &buf : m_inputSamples)
  {
    delay += (float)buf->pkt->nb_samples / buf->pkt->config.sample_rate;
  }

  for (auto &buf : m_outputSamples)
  {
    delay += (float)buf->pkt->nb_samples / buf->pkt->config.sample_rate;
  }

  if (m_pTempoFilter->IsActive())
  {
    int samples = m_pTempoFilter->GetBufferedSamples();
    delay += (float)samples / m_format.m_sampleRate;
  }

  return delay;
}

void CActiveAEBufferPoolAtempo::SetTempo(float tempo)
{
  if (tempo > 2.0f)
    tempo = 2.0;
  else if (tempo < 0.5f)
    tempo = 0.5;

  if (tempo != m_tempo)
    m_changeFilter = true;

  m_tempo = tempo;
}

float CActiveAEBufferPoolAtempo::GetTempo() const
{
  return m_tempo;
}

void CActiveAEBufferPoolAtempo::FillBuffer()
{
  m_fillPackets = true;
}

void CActiveAEBufferPoolAtempo::SetDrain(bool drain)
{
  m_drain = drain;
  if (!m_drain)
    m_changeFilter = true;
}
