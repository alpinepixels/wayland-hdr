/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IFile.h"
#include "utils/HttpHeader.h"
#include "utils/RingBuffer.h"

#include <map>
#include <mutex>
#include <string>

typedef void CURL_HANDLE;
typedef void CURLM;
struct curl_slist;

namespace XFILE
{
  class CCurlFile : public IFile
  {
    private:
    public:
      enum class ProxyType
      {
        HTTP = 0,
        SOCKS4,
        SOCKS4A,
        SOCKS5,
        SOCKS5_REMOTE,
        HTTPS,
      };

      CCurlFile();
      ~CCurlFile() override;
      bool Open(const CURL& url) override;
      bool Open(const CURL& url, const CSourceGeneration::Token& generation) override;
      bool Open(const CURL& url,
                const SourceOperationIdentity& operation,
                FileOperationResult& result) override;
      bool OpenForWrite(const CURL& url, bool bOverWrite = false) override;
      bool ReOpen(const CURL& url) override;
      void SetTransportCancellation(
          const std::shared_ptr<CTransportCancellation>& cancellation) override;
      void RequestCancel() override;
      void Cancel() override;
      bool Exists(const CURL& url) override;
      int64_t Seek(int64_t iFilePosition, int iWhence=SEEK_SET) override;
      int64_t Seek(int64_t iFilePosition,
                   int iWhence,
                   const CSourceGeneration::Token& generation) override;
      int64_t Seek(int64_t iFilePosition,
                   int iWhence,
                   const SourceOperationIdentity& operation,
                   FileOperationResult& result) override;
      int64_t GetPosition() override;
      int64_t GetLength() override;
      int Stat(const CURL& url, struct __stat64* buffer) override;
      void Close() override;
      ReadLineResult ReadLine(char* buffer, std::size_t bufferSize) override;
      ssize_t Read(void* lpBuf, size_t uiBufSize) override;
      ssize_t Read(void* lpBuf,
                   size_t uiBufSize,
                   const CSourceGeneration::Token& generation) override;
      ssize_t Read(void* lpBuf,
                   size_t uiBufSize,
                   const SourceOperationIdentity& operation,
                   FileOperationResult& result) override;
      ssize_t Write(const void* lpBuf, size_t uiBufSize) override;
      const std::string GetProperty(XFILE::FileProperty type, const std::string &name = "") const override;
      const std::vector<std::string> GetPropertyValues(XFILE::FileProperty type, const std::string &name = "") const override;
      int IoControl(IOControl request, void* param) override;
      double GetDownloadSpeed() override;

      bool Post(const std::string& strURL, const std::string& strPostData, std::string& strHTML);
      bool Get(const std::string& strURL, std::string& strHTML);
      bool ReadData(std::string& strHTML);
      bool Download(const std::string& strURL, const std::string& strFileName, unsigned int* pdwSize = NULL);
      bool IsInternet();
      void Reset();
      void SetUserAgent(const std::string& sUserAgent) { m_userAgent = sUserAgent; }
      void SetProxy(const std::string &type, const std::string &host, uint16_t port,
                    const std::string &user, const std::string &password);
      void SetCustomRequest(const std::string &request) { m_customrequest = request; }
      void SetAcceptEncoding(const std::string& encoding) { m_acceptencoding = encoding; }
      void SetAcceptCharset(const std::string& charset) { m_acceptCharset = charset; }
      void SetTimeout(int connecttimeout) { m_connecttimeout = connecttimeout; }
      void SetLowSpeedTime(int lowspeedtime) { m_lowspeedtime = lowspeedtime; }
      void SetPostData(const std::string& postdata) { m_postdata = postdata; }
      void SetReferer(const std::string& referer) { m_referer = referer; }
      void SetCookie(const std::string& cookie) { m_cookie = cookie; }
      void SetMimeType(const std::string& mimetype) { SetRequestHeader("Content-Type", mimetype); }
      void SetRequestHeader(const std::string& header, const std::string& value);
      void SetRequestHeader(const std::string& header, long value);

      void ClearRequestHeaders();
      void SetBufferSize(unsigned int size);

      const CHttpHeader& GetHttpHeader() const { return m_state->m_httpheader; }
      const std::string& GetURL() const { return m_url; }
      std::string GetRedirectURL();

      /* static function that will get content type of a file */
      static bool GetHttpHeader(const CURL &url, CHttpHeader &headers);
      static bool GetMimeType(const CURL &url, std::string &content, const std::string &useragent="");
      static bool GetContentType(const CURL &url, std::string &content, const std::string &useragent = "");

      /* static function that will get cookies stored by CURL in RFC 2109 format */
      static bool GetCookies(const CURL &url, std::string &cookies);

      /* load CA certs file into memory for later use */
      static void PreloadCaCertsBlob();

      class CReadState
      {
      public:
          CReadState();
          ~CReadState();
          CURL_HANDLE* m_easyHandle;
          CURLM* m_multiHandle;

          CRingBuffer m_buffer; // our ringhold buffer
          unsigned int m_bufferSize;

          char* m_overflowBuffer; // in the rare case we would overflow the above buffer
          unsigned int m_overflowSize; // size of the overflow buffer
          int m_stillRunning; // Is background url fetch still in progress
          int64_t m_fileSize;
          int64_t m_filePos;
          bool m_bFirstLoop;
          bool m_isPaused;
          bool m_sendRange;
          bool m_bLastError;
          std::shared_ptr<CTransportCancellation> m_transportCancellation;
          std::shared_ptr<CTransportCancellation> m_operationCancellation;

          char* m_readBuffer;

          /* returned http header */
          CHttpHeader m_httpheader;
          bool IsHeaderDone(void) { return m_httpheader.IsHeaderDone(); }

          curl_slist* m_curlHeaderList;
          curl_slist* m_curlAliasList;

          size_t ReadCallback(char *buffer, size_t size, size_t nitems);
          size_t WriteCallback(char *buffer, size_t size, size_t nitems);
          size_t HeaderCallback(void *ptr, size_t size, size_t nmemb);

          bool Seek(int64_t pos);
          bool Seek(int64_t pos, FileOperationStatus& status);
          ssize_t Read(void* lpBuf, size_t uiBufSize);
          ssize_t Read(void* lpBuf, size_t uiBufSize, FileOperationStatus& status);
          ReadLineResult ReadLine(char* buffer, std::size_t bufferSize);
          int8_t FillBuffer(unsigned int want, FileOperationStatus& status);
          void SetReadBuffer(const void* lpBuf, int64_t uiBufSize);

          void SetResume(void);
          long Connect(unsigned int size);
          long Connect(unsigned int size, FileOperationStatus& status, bool requireData = false);
          void Disconnect();
          void AcquireHandles(const char* protocol, const char* hostname);
          bool AttachTransfer(FileOperationStatus& status);
          bool DetachTransfer();
          bool HasAttachedTransfer() const noexcept { return m_attached; }
          bool RetireCancelledTransfer();
          void SetTransportCancellation(
              const std::shared_ptr<CTransportCancellation>& cancellation);
          void BeginOperation();
          void CancelOperation();
          bool IsTransportCancellationRequested() const noexcept;
          void Wake();

      private:
          // The source owner alone attaches/detaches. Wake may run on a caller thread.
          std::mutex m_handleMutex;
          bool m_attached{false};
      };

    protected:
      bool OpenInternal(const CURL& url,
                        const SourceOperationIdentity* operation,
                        FileOperationResult* result);
      int64_t SeekInternal(int64_t iFilePosition,
                           int iWhence,
                           const SourceOperationIdentity* operation,
                           FileOperationResult* result);
      void RetireCancelledStandby();
      void RetireRevokedTransfers();
      void ParseAndCorrectUrl(CURL &url);
      void SetCommonOptions(CReadState* state, bool failOnError = true);
      void SetRequestHeaders(CReadState* state);
      void SetCorrectHeaders(CReadState* state);
      bool Service(const std::string& strURL, std::string& strHTML);
      std::string GetInfoString(int infoType);

    protected:
      // Serializes cancellation/wake with publication and destruction of read states.
      // Never held across transport progress or blocking reads.
      std::mutex m_stateMutex;
      CReadState* m_state;
      CReadState* m_oldState;
      std::shared_ptr<CTransportCancellation> m_transportCancellation;
      unsigned int m_bufferSize;
      int64_t m_writeOffset = 0;

      std::string m_url;
      std::string m_userAgent;
      ProxyType m_proxytype = ProxyType::HTTP;
      std::string m_proxyhost;
      uint16_t m_proxyport = 3128;
      std::string m_proxyuser;
      std::string m_proxypassword;
      std::string m_customrequest;
      std::string m_acceptencoding;
      std::string m_acceptCharset;
      std::string m_ftpauth;
      std::string m_ftpport;
      std::string m_binary;
      std::string m_postdata;
      std::string m_referer;
      std::string m_cookie;
      std::string m_username;
      std::string m_password;
      std::string m_httpauth;
      std::string m_cipherlist;
      bool m_ftppasvip;
      int m_connecttimeout;
      int m_redirectlimit;
      int m_lowspeedtime;
      bool m_opened;
      bool m_forWrite;
      bool m_inError;
      bool m_seekable;
      bool m_multisession;
      bool m_skipshout;
      bool m_postdataset;
      bool m_verifyPeer = true;
      bool m_failOnError = true;
      curl_slist* m_dnsCacheList = nullptr;

      CRingBuffer m_buffer; // our ringhold buffer
      char* m_overflowBuffer; // in the rare case we would overflow the above buffer
      unsigned int m_overflowSize = 0; // size of the overflow buffer

      int  m_stillRunning; // Is background url fetch still in progress?

      typedef std::map<std::string, std::string> MAPHTTPHEADERS;
      MAPHTTPHEADERS m_requestheaders;

      long m_httpresponse;
  };
}
