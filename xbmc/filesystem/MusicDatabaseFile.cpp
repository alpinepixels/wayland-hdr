/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MusicDatabaseFile.h"

#include "URL.h"
#include "music/MusicDatabase.h"
#include "music/Song.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

using namespace XFILE;

CMusicDatabaseFile::CMusicDatabaseFile(void) = default;

CMusicDatabaseFile::~CMusicDatabaseFile(void)
{
  Close();
}

std::string CMusicDatabaseFile::TranslateUrl(const CURL& url)
{
  CMusicDatabase musicDatabase;
  if (!musicDatabase.Open())
    return "";

  std::string strFileName=URIUtils::GetFileName(url.Get());
  std::string strExtension = URIUtils::GetExtension(strFileName);
  URIUtils::RemoveExtension(strFileName);

  if (!StringUtils::IsNaturalNumber(strFileName))
    return "";

  int idSong = atoi(strFileName.c_str());

  CSong song;
  if (!musicDatabase.GetSong(idSong, song))
    return "";

  StringUtils::ToLower(strExtension);
  if (!URIUtils::HasExtension(song.strFileName, strExtension))
    return "";

  return song.strFileName;
}

bool CMusicDatabaseFile::Open(const CURL& url)
{
  return m_file.Open(TranslateUrl(url));
}

bool CMusicDatabaseFile::Open(const CURL& url, const CSourceGeneration::Token& generation)
{
  return m_file.Open(CURL(TranslateUrl(url)), generation);
}

bool CMusicDatabaseFile::Open(const CURL& url,
                              const SourceOperationIdentity& operation,
                              FileOperationResult& result)
{
  return m_file.Open(CURL(TranslateUrl(url)), operation, result);
}

bool CMusicDatabaseFile::Exists(const CURL& url)
{
  return !TranslateUrl(url).empty();
}

int CMusicDatabaseFile::Stat(const CURL& url, struct __stat64* buffer)
{
  return m_file.Stat(TranslateUrl(url), buffer);
}

ssize_t CMusicDatabaseFile::Read(void* lpBuf, size_t uiBufSize)
{
  return m_file.Read(lpBuf, uiBufSize);
}

ssize_t CMusicDatabaseFile::Read(void* lpBuf,
                                 size_t uiBufSize,
                                 const CSourceGeneration::Token& generation)
{
  return m_file.Read(lpBuf, uiBufSize, generation);
}

ssize_t CMusicDatabaseFile::Read(void* lpBuf,
                                 size_t uiBufSize,
                                 const SourceOperationIdentity& operation,
                                 FileOperationResult& result)
{
  return m_file.Read(lpBuf, uiBufSize, operation, result);
}

int64_t CMusicDatabaseFile::Seek(int64_t iFilePosition, int iWhence /*=SEEK_SET*/)
{
  return m_file.Seek(iFilePosition, iWhence);
}

int64_t CMusicDatabaseFile::Seek(int64_t iFilePosition,
                                 int iWhence,
                                 const CSourceGeneration::Token& generation)
{
  return m_file.Seek(iFilePosition, iWhence, generation);
}

int64_t CMusicDatabaseFile::Seek(int64_t iFilePosition,
                                 int iWhence,
                                 const SourceOperationIdentity& operation,
                                 FileOperationResult& result)
{
  return m_file.Seek(iFilePosition, iWhence, operation, result);
}

void CMusicDatabaseFile::SetTransportCancellation(
    const std::shared_ptr<CTransportCancellation>& cancellation)
{
  m_file.SetTransportCancellation(cancellation);
}

void CMusicDatabaseFile::RequestCancel()
{
  m_file.RequestCancel();
}

void CMusicDatabaseFile::Close()
{
  m_file.Close();
}

int64_t CMusicDatabaseFile::GetPosition()
{
  return m_file.GetPosition();
}

int64_t CMusicDatabaseFile::GetLength()
{
  return m_file.GetLength();
}
