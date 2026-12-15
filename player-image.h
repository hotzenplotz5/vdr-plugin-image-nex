/*
 * Image plugin to VDR (C++)
 *
 * (C) 2004-2011 Andreas Brachold    <vdr07 at deltab.de>
 *     2003 Kai Tobias Burwieck <kai-at-burwieck.net>
 *
 * This code is distributed under the terms and conditions of the
 * GNU GENERAL PUBLIC LICENSE. See the file COPYING for details.
 *
 */

#ifndef ___DVB_IMAGE_H
#define ___DVB_IMAGE_H

#include <vector>
#define __STL_CONFIG_H

#include <memory>
#include <atomic>
#include <cstdint>
#include <vdr/thread.h>
#include <vdr/player.h>
#include <liboutput/stillimage-player.h>

class cImageData;
class cSlideShow;
class cImage;    

struct cDecodeRequest {
    
  char* szSource;
  char  szNumber;
  unsigned int nOffLeft;
  unsigned int nOffTop;
  unsigned int nTargetWidth; // Target width on OSD
  unsigned int nTargetHeight; // Target height on OSD
  bool bClearBackground;
  // Zoom/Crop parameters
  int nZoomFactor; // 0 for no zoom, >0 for zoom level
  int nCropX;      // X offset for cropping in original image pixels (or zoomed image pixels for zoom mode)
  int nCropY;      // Y offset for cropping in original image pixels (or zoomed image pixels for zoom mode)
  int nRotationAngle; // 0, 90, 180, 270
  int nMirror; // EXIF: 0 none, 1 mirror horizontally, 2 flip vertically
  std::uint64_t generation{0};
  std::uint64_t nativeToken{0};
  std::uint64_t nativeSequence{0};
  bool nativePresented{false};

  cDecodeRequest()
  : szSource(nullptr) // Initialize all members
  , szNumber('\0')
  , nOffLeft(0)
  , nOffTop(0)
  , nTargetWidth(0)
  , nTargetHeight(0)
  , bClearBackground(false)
  , nZoomFactor(0)
  , nCropX(0)
  , nCropY(0)
  , nRotationAngle(0)
  , nMirror(0)
  {
  }

  virtual ~cDecodeRequest() {
    if(szSource)
      free(szSource);
  }
};

struct cDecodeRequestQueue
 : public std::vector<std::unique_ptr<cDecodeRequest>>
{
  virtual ~cDecodeRequestQueue()
  {
    clear();
  }

  inline size_t max_size() const 
  {
    return 64;
  }

  inline bool add(std::unique_ptr<cDecodeRequest> pCmd) {
    if(size()<max_size())
    {
      if(nullptr == pCmd->szSource || !pCmd->bClearBackground) //Pregeneration or Index
        push_back(std::move(pCmd));
      else { 
        // Remove all other viewed images from queue
        iterator i = begin();
        while(end()!=i) {
          if((*i)->szSource) {
            i = erase(i);
          }
          else
            ++i;
          }
        //Place next viewed image at front of the queue
        insert(begin(),std::move(pCmd));
      }
      return true;
    }  
    return false;
  }
  
};

class cImagePlayer
: public cStillImagePlayer
{
    
  volatile bool               m_bConvertRunning;

  cMutex                      m_Mutex;
  cDecodeRequestQueue         m_queue;
  cMutex                      m_MutexErr;
  char*                       m_szError;
  // Store dimensions of the last decoded source image
  int                         m_nSourceWidth;
  int                         m_nSourceHeight;

  // An RGBA frame is handed from the decoder thread to cControl.
  // Never call any cOsd methods from this player/worker thread.
  std::atomic<bool>            m_directOutput;
  std::atomic<int>             m_directWidth;
  std::atomic<int>             m_directHeight;
  cMutex                      m_pictureMutex;
  std::shared_ptr<cImage>      m_pendingPicture;
  bool m_pendingNativeStill{false}; // under m_pictureMutex
  std::uint64_t m_pictureGeneration{0}; // under m_Mutex
  std::uint64_t m_nativeStillToken{0}; // under m_Mutex
  std::uint64_t m_nativeStillSequence{0}; // under m_Mutex
  bool PublishDirectPicture(const cDecodeRequest *request);
  void ReleaseNativeStillLocked();
  bool TryNativeStill(cDecodeRequest *request, const uint8_t *source, int stride,
                      int cropW, int cropH, int x, int y, int width, int height,
                      int primaries, int transfer);
protected:
  void Exec(std::unique_ptr<cDecodeRequest> pCmd);

  bool DecodeNative(cDecodeRequest* pShell);
  /** Show Errorimage if operation failed*/
  void ExecFailed(cDecodeRequest* pShell,const char* szErr);

  virtual void Activate(bool On);
  virtual bool Worker(bool bDoIt);
  virtual bool DirectOutput(void) const { return m_directOutput.load(); }
public:

  cImagePlayer(cSlideShow *pCurSlideShow);
  virtual ~ cImagePlayer();
  bool IsConvertRunning() const { return m_bConvertRunning; };
  bool NextImage(int Step);
  bool PrevImage(int Step);
  bool GotoImage(unsigned int nNewPictureIndex);
  
  /** Deliver the filename from the current number of viewed Image */
  const char* FileName(void) const;

  bool Convert(const char *szChange);
  bool ConvertZoom(const char *szChange, int nZoomFaktor,
			       int nLeftPos, int nTopPos);
  bool ConvertJump(int Step);
  
  /** Returns the current and total frame index, optionally snapped to the
  nearest I-frame.*/
  virtual bool GetIndex(int &Current, int &Total, bool SnapToIFrame);
  /** ThreadSafe Method to show messages from Worker thread*/
  void ErrorMsg();

  int SourceWidth() const { return m_nSourceWidth; }
  int SourceHeight() const { return m_nSourceHeight; }
  bool DirectOutputActive() const { return m_directOutput.load(); }
  void SetDirectOutput(bool enabled, int width = 0, int height = 0);
  void EnableNativeStill(const cControl *control);
  std::shared_ptr<cImage> TakeDirectPicture(bool &native);
};

#endif				//__DVB_IMAGE_H
