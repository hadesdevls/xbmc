/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/AspectRatio.h"
#include "guilib/TextureManager.h"
#include "jobs/IJobCallback.h"
#include "jobs/Job.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class CTexture;

/*!
 \ingroup textures,jobs
 \brief Image loader job class

 Used by the CGUILargeTextureManager to perform asynchronous loading of textures.

 Hades: an image is loaded by up to two jobs. The first (at CJob::PRIORITY_NORMAL) loads it from the
 texture cache, or, without the cache, from a file that is not remote; where it would have to fetch
 it (from where it is, into the cache), it does not, and says so (NeedsFetch()). The second
 (FetchJob(), at CJob::PRIORITY_FETCH, which has an allowance of its own) fetches it. So a cached
 image never waits behind a fetch, and no more images are fetched at once than before. An image that
 is taken out of a video, which is decoded for it (VideoJob()), waits for the one before it while
 something plays, after 78andyp's change for Kodi (xbmc/xbmc pull request 31601): the bookmarks window
 opened over a film decoded that film up to four times at once.

 \sa CGUILargeTextureManager and CJob
 */
class CImageLoader : public CJob
{
public:
  CImageLoader(const std::string& path,
               unsigned int targetWidth,
               unsigned int targetHeight,
               CAspectRatio::AspectRatio aspectRatio,
               const bool useCache);
  ~CImageLoader() override;

  /*!
   \brief Work function that loads in a particular image.
   */
  bool DoWork() override;

  /*!
   \brief Hades: whether the image is to be fetched by a job of its own (FetchJob()), this one having
          loaded nothing
   */
  bool NeedsFetch() const { return m_needsFetch; }

  /*!
   \brief Hades: the job that fetches the image this one did not (NeedsFetch()), at the same size,
          to be given to the job manager at CJob::PRIORITY_FETCH
   */
  std::unique_ptr<CImageLoader> FetchJob() const;

  /*!
   \brief Hades: whether the image that is to be fetched (NeedsFetch()) is taken out of a video
   */
  bool IsVideo() const { return m_isVideo; }

  /*!
   \brief Hades: the job that takes an image out of a video, to be given to the job manager at
          CJob::PRIORITY_FETCH
   \param wanted whether the image is still wanted: a decode that has not begun when it no longer is
          ends at once
   */
  static std::unique_ptr<CImageLoader> VideoJob(const std::string& path,
                                                unsigned int targetWidth,
                                                unsigned int targetHeight,
                                                CAspectRatio::AspectRatio aspectRatio,
                                                std::shared_ptr<const std::atomic<bool>> wanted);

  bool          m_use_cache; ///< Whether or not to use any caching with this image
  std::string    m_path; ///< path of image to load
  std::unique_ptr<CTexture> m_texture; ///< Texture object to load the image into \sa CTexture.

private:
  unsigned int m_targetWidth; ///< target width of the image
  unsigned int m_targetHeight; ///< target height of the image
  CAspectRatio::AspectRatio m_aspectRatio; ///< aspect ratio mode of the image
  //! Hades: this job fetches the image (FetchJob())
  bool m_fetch{false};
  //! Hades: ... and its copy in the cache did not load, so it is not tried again
  bool m_cachedFailed{false};
  //! Hades: the path of the image as the texture manager gives it, once known
  std::string m_texturePath;
  //! Hades: this job would have had to fetch the image, and did not (NeedsFetch())
  bool m_needsFetch{false};
  bool m_isVideo{false}; //!< Hades: IsVideo()
  //! Hades: VideoJob(): whether the image is still wanted
  std::shared_ptr<const std::atomic<bool>> m_wanted;
};

/*!
 \ingroup textures
 \brief Background texture loading manager

 Used to load textures for the user interface asynchronously, allowing fluid framerates
 while background loading textures.

 \sa IJobCallback, CGUITexture
 */
class CGUILargeTextureManager : public IJobCallback
{
public:
  CGUILargeTextureManager();
  ~CGUILargeTextureManager() override;

  /*!
   \brief Callback from CImageLoader on completion of a loaded image

   Transfers texture information from the loading job to our allocated texture list.

   \sa CImageLoader, IJobCallback
   */
  void OnJobComplete(unsigned int jobID, bool success, CJob *job) override;

  /*!
   \brief Request a texture to be loaded in the background.

   Loaded textures are reference counted, hence this call may immediately return with the texture
   object filled if the texture has been previously loaded, else will return with an empty texture
   object if it is being loaded. A zero target size keeps the image's own size on that side, and
   with no target size the image loads at screen size, unless the aspect ratio is center.

   \param path path of the image to load.
   \param texture texture object to hold the resulting texture
   \param width target width of the image.
   \param height target height of the image.
   \param firstRequest true if this is the first time we are requesting this texture
   \param useCache whether to load from image cache.
   \return true if the image exists, else false.
   \sa CGUITextureArray and CGUITexture
   */
  bool GetImage(const std::string& path,
                CTextureArray& texture,
                unsigned int width,
                unsigned int height,
                CAspectRatio::AspectRatio aspectRatio,
                bool firstRequest,
                bool useCache = true);

  /*!
   \brief Request a texture to be unloaded.

   When textures are finished with, this function should be called.  This decrements the texture's
   reference count, and schedules it to be unloaded once the reference count reaches zero.  If the
   texture is still queued for loading, or is in the process of loading, the image load is cancelled.

   \param path path of the image to release.
   \param width target width of the image to release.
   \param height target height of the image to release.
   \param immediately if set true the image is immediately unloaded once its reference count reaches zero
                      rather than being unloaded after a delay.
   */
  void ReleaseImage(const std::string& path,
                    unsigned int width,
                    unsigned int height,
                    CAspectRatio::AspectRatio aspectRatio,
                    bool immediately = false);

  /*!
   \brief Cleanup images that are no longer in use.

   Loaded textures are reference counted, and upon reaching reference count 0 through ReleaseImage()
   they are flagged as unused with the current time.  After a delay they may be unloaded, hence
   CleanupUnusedImages() should be called periodically to ensure this occurs.

   \param immediately set to true to cleanup images regardless of whether the delay has passed
   */
  void CleanupUnusedImages(bool immediately = false);

  /*!
   \brief Get the largest loaded decode of an image, to draw while another size loads.
   \param path path of the image.
   \param aspectRatio aspect ratio mode of the control that will draw it.
   \param texture texture object to hold the decode.
   \return true if a decode was found, else false.
   */
  bool GetInterimImage(const std::string& path,
                       CAspectRatio::AspectRatio aspectRatio,
                       CTextureArray& texture);

private:
  class CLargeTexture
  {
  public:
    explicit CLargeTexture(const std::string& path,
                           unsigned int targetWidth,
                           unsigned int targetHeight,
                           CAspectRatio::AspectRatio aspectRatio);
    virtual ~CLargeTexture();

    void AddRef();
    bool DecrRef(bool deleteImmediately);
    bool DeleteIfRequired(bool deleteImmediately = false);
    void SetTexture(std::unique_ptr<CTexture> texture);
    void ShareTexture(const CTextureArray& texture) { m_texture = texture; }

    const std::string& GetPath() const { return m_path; }
    const CTextureArray& GetTexture() const { return m_texture; }
    unsigned int GetTargetWidth() const { return m_targetWidth; }
    unsigned int GetTargetHeight() const { return m_targetHeight; }
    CAspectRatio::AspectRatio GetAspectRatio() const { return m_aspectRatio; }

  private:
    static const unsigned int TIME_TO_DELETE = 2000;

    unsigned int m_refCount;
    std::string m_path;
    CTextureArray m_texture;
    unsigned int m_targetWidth;
    unsigned int m_targetHeight;
    CAspectRatio::AspectRatio m_aspectRatio;
    unsigned int m_timeToDelete;
  };

  void QueueImage(const std::string& path,
                  unsigned int width,
                  unsigned int height,
                  CAspectRatio::AspectRatio aspectRatio,
                  bool useCache = true);

  //! Hades: takes the next images out of their videos: one at a time while something plays, otherwise as many
  //! as are fetched at once
  void StartVideoJobs();

  //! (by the id of the job that loads it; Hades: 0 while it waits for its turn to be taken out of a video)
  std::vector< std::pair<unsigned int, CLargeTexture *> > m_queued;
  std::vector<CLargeTexture *> m_allocated;
  typedef std::vector<CLargeTexture *>::iterator listIterator;
  typedef std::vector< std::pair<unsigned int, CLargeTexture *> >::iterator queueIterator;

  //! Hades: the jobs that take an image out of a video now, until they end, and whether that image is
  //! still wanted
  std::map<unsigned int, std::shared_ptr<std::atomic<bool>>> m_videoJobs;

  CCriticalSection m_listSection;
};

