/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IFile.h"
#include "OptionHeaders.h"
#include "utils/HttpHeader.h"
#include "utils/RingBuffer.h"

#include <atomic>
#include <map>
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
      bool OpenForWrite(const CURL& url, bool bOverWrite = false) override;
      bool ReOpen(const CURL& url) override;
      bool Exists(const CURL& url) override;
      int64_t Seek(int64_t iFilePosition, int iWhence=SEEK_SET) override;
      int64_t GetPosition() override;
      int64_t GetLength() override;
      int Stat(const CURL& url, struct __stat64* buffer) override;
      void Close() override;
      ReadLineResult ReadLine(char* buffer, std::size_t bufferSize) override
      {
        return m_state->ReadLine(buffer, bufferSize);
      }
      ssize_t Read(void* lpBuf, size_t uiBufSize) override { return m_state->Read(lpBuf, uiBufSize); }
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
      void Cancel();
      void Reset();
      void SetUserAgent(const std::string& sUserAgent) { m_userAgent = sUserAgent; }
      void SetProxy(const std::string &type, const std::string &host, uint16_t port,
                    const std::string &user, const std::string &password);
      void SetCustomRequest(const std::string &request) { m_customrequest = request; }
      void SetAcceptEncoding(const std::string& encoding) { m_acceptencoding = encoding; }
      void SetAcceptCharset(const std::string& charset) { m_acceptCharset = charset; }
      void SetTimeout(int connecttimeout) { m_connecttimeout = connecttimeout; }
      void SetLowSpeedTime(int lowspeedtime) { m_lowspeedtime = lowspeedtime; }
      void SetPostData(const std::string& postdata)
      {
        m_postdata = postdata;
        m_postdataset = true;
      }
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

      /*!
       * \brief Hades: where an address leads and what the server says it is, asked once: a HEAD,
       *        or a GET that stops at its first data where HEAD is refused, the redirects
       *        followed (as Stat() asks). A redirect is remembered (CHttpSourceMemory).
       * \param[out] target the address it ended at
       * \param[out] mimeType the type the server gave the file there
       * \param[out] fileName the name its Content-Disposition gives the file, if any
       * \return false if the server could not be asked or answered with an error
       */
      bool ProbeTarget(const CURL& url,
                       std::string& target,
                       std::string& mimeType,
                       std::string& fileName);

      //! Hades: the file name of a Content-Disposition header ("" if it names none)
      static std::string FileNameOfDisposition(const std::string& disposition);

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
          bool m_cancelled;
          //! IOControl::READ_ABORT of the file: FillBuffer() ends its wait for the network when true
          const std::atomic<bool>* m_readAbort = nullptr;
          int64_t m_fileSize;
          int64_t m_filePos;
          bool m_bFirstLoop;
          bool m_isPaused;
          bool m_sendRange;
          bool m_bLastError;
          bool m_bRetry;
          bool m_transferFailed = false; // ended with an error that FillBuffer does not retry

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
          ssize_t Read(void* lpBuf, size_t uiBufSize);
          ReadLineResult ReadLine(char* buffer, std::size_t bufferSize);
          int8_t FillBuffer(unsigned int want);
          void SetReadBuffer(const void* lpBuf, int64_t uiBufSize);

          void SetResume(void);
          long Connect(unsigned int size);
          void Disconnect();
      };

    protected:
      void ParseAndCorrectUrl(CURL &url);
      //! Hades: whether the credentials of the address (user, password, the headers Authorization
      //! and Cookie) go to m_url: only on the server of the address they came with
      //! (CREDENTIALS)
      bool CredentialsGoToUrl();
      //! Hades: the credentials kept for this address and the credentials of this fingerprint
      //! (those it was asked with before; CHttpSourceMemory), taken for the request that asks it
      //! again
      void TakeCredentialsFor(const std::string& url, const std::string& fingerprint);
      //! Hades: for a disc image, the address its address redirected to a moment ago
      //! with the same credentials (CHttpSourceMemory::FindRecentRedirect()) made m_url, so that
      //! the image is read there without asking its address again: Kodi opens an image again each
      //! time it reads its volume after a pause, and the address of an add-on's image is its
      //! resolver, asked each time.
      //! Open(), Stat() and Exists() ask the address itself, as before, where that fails. The
      //! credentials of the address stay with its own server (CredentialsGoToUrl()). True if made.
      bool TakeKnownRedirect(const CURL& url);
      void SetCommonOptions(CReadState* state, bool failOnError = true);
      void SetRequestHeaders(CReadState* state);
      void SetCorrectHeaders(CReadState* state);
      bool Service(const std::string& strURL, std::string& strHTML);
      std::string GetInfoString(int infoType);
      //! Hades: the connection of m_state made again at a position (Seek())
      long Reconnect(int64_t position, int64_t knownSize);
      //! Hades: what is done when a server refuses the connection Seek() made (CHttpSourceMemory)
      long AfterRefusal(long response, int64_t position, int64_t knownSize);

    protected:
      CReadState* m_state;
      CReadState* m_oldState;
      unsigned int m_bufferSize;
      int64_t m_writeOffset = 0;

      std::string m_url;
      //! Hades: the address a redirect came from, to ask again when the one it sent to is refused
      std::string m_origUrl;
      //! Hades: the fingerprint of the credentials m_origUrl was asked with (CHttpSourceMemory)
      std::string m_origFingerprint;
      //! Hades: the fingerprint of the credentials m_url is asked with (ParseAndCorrectUrl(),
      //! TakeCredentialsFor(); CHttpSourceMemory::Fingerprint()); empty: none
      std::string m_fingerprint;
      std::string m_credentialsOrigin; //!< Hades: CredentialsGoToUrl()
      //! Hades: the headers that the options of the address set, undone at the next address
      COptionHeaders m_optionHeaders;
      bool m_cookieOfOptions{false}; //!< Hades: m_cookie is that of the options of the address
      bool m_credentialsHeldLogged{false};
      bool m_knownRedirectOff{false}; //!< Hades: TakeKnownRedirect() takes none (the address asked)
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
      bool m_allowRetry;
      //! IOControl::READ_ABORT, given to every read state of this file
      const std::atomic<bool>* m_readAbort = nullptr;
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
