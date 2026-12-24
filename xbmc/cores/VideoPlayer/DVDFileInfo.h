/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class CFileItem;
class CDVDDemux;
class CDVDVideoCodec;
class CStreamDetails;
class CStreamDetailSubtitle;
class CDVDInputStream;
class CTexture;
class CTextureDetails;
struct VideoPicture;

class CDVDFileInfo
{
public:
  static std::unique_ptr<CTexture> ExtractThumbToTexture(const CFileItem& fileItem,
                                                         int chapterNumber = 0);

  /*!
   * @brief Seek the demuxer to a position and decode the first picture that is not dropped.
   * @param seekTo_ms position to seek to, in milliseconds
   * @param[out] picture the decoded picture
   * @param[out] packetsTried incremented once per packet read
   * @return true when a picture was decoded
   */
  static bool SeekAndDecodeFirstPicture(CDVDDemux& demuxer,
                                        CDVDVideoCodec& codec,
                                        int videoStream,
                                        int64_t seekTo_ms,
                                        VideoPicture& picture,
                                        int& packetsTried);

  /*!
   * @brief Can a thumbnail image and file stream details be extracted from this file item?
  */
  static bool CanExtract(const CFileItem& fileItem);

  /*!
   * \brief Hades: the file that a .strm names, where its video is read as that file's would be
   *
   * A .strm (a playlist) is not read as a video (CanExtract()). One that names one file, without
   * properties for an add-on that plays it (#KODIPROP), which CanExtract() allows (a file here
   * or on the network of the home: not a stream of the Internet, an add-on's item or a disc),
   * is read as that file, when the library scans it. Only the .strm itself is read to know
   * that, and only where it is not on the Internet.
   * \param path the .strm (the file that is read for the details: the item of a scan can be the
   *        folder of a movie, whose file is the .strm)
   * \return the path of that file, or empty
   */
  static std::string StrmTarget(const std::string& path);

  /*!
   * @brief Probe the file's streams, look for its external subtitles, and store them in its tag
   * @param listingFlags added to the flags the video's folder is listed with to look for subtitles
   * @param[out] probed if given, the file's own streams, without the external subtitles, which
   * another video of the same file (eg. another episode of it) can be given by AddExternalSubtitles()
   * @param stop Hades: when it becomes true, from any thread, the open, the seek and the reads of
   *        the probe return at once, nothing is stored in the item, and the answer is false. It has
   *        to outlive the call. Null: nothing stops the probe but StopReadings()
   * @return true if the stream details have changed
   */
  static bool GetFileStreamDetails(CFileItem* pItem,
                                   int listingFlags = 0,
                                   CStreamDetails* probed = nullptr,
                                   const std::atomic<bool>* stop = nullptr);

  /*!
   * @brief Store streams probed already in an item's tag, with the item's own external subtitles
   * @param streams the streams of the item's file, as GetFileStreamDetails() probed them
   */
  static void AddExternalSubtitles(CFileItem& item, CStreamDetails streams, int listingFlags = 0);

  //! @param stop as of GetFileStreamDetails()
  static bool GetFileDuration(const std::string& path,
                              int& duration,
                              const std::atomic<bool>* stop = nullptr);

  /*!
   * @brief Hades: Kodi is closing. From now on, and for good, every open, seek and read of a file
   *        by this class returns at once (the demuxers it makes are given a cancel check): a read
   *        of a file that does not answer would otherwise be waited for by the job that extracts a
   *        thumbnail, and by the scanner, until Kodi is killed. Called from any thread.
   */
  static void StopReadings();

  //! @brief Hades: Whether StopReadings() was called: Kodi is closing. Called from any thread.
  static bool AreReadingsStopped();

private:
  static bool DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                     CDVDDemux* pDemux,
                                     CStreamDetails& details,
                                     const std::string& path = "",
                                     const std::atomic<bool>* stop = nullptr);

  /** \brief Probe the file's internal and external streams and store the info in the StreamDetails parameter.
  *   \param[out] details The file's StreamDetails consisting of internal streams and external subtitle streams.
  */
  static bool DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                     CDVDDemux* pDemuxer,
                                     const std::vector<CStreamDetailSubtitle>& subs,
                                     CStreamDetails& details);

  /** \brief Probe the streams of an external subtitle file and store the info in the StreamDetails parameter.
  *   \param[out] details The external subtitle file's StreamDetails.
  */
  static bool AddExternalSubtitleToDetails(const std::string &path, CStreamDetails &details, const std::string& filename, const std::string& subfilename = "");

  /** \brief Checks external subtitles for a given item and adds any existing ones to the stream details
  *   \param item The video item
  *   \param[out] details The stream details to add the subtitles to
  *   \sa AddExternalSubtitleToDetails
  */
  static void ProcessExternalSubtitles(const CFileItem& item,
                                       CStreamDetails& details,
                                       int listingFlags = 0);
};
