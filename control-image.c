/*
 * Image plugin to VDR (C++)
 *
 * (C) 2004-2011 Andreas Brachold <vdr07 at deltab.de>
 * based on (C) 2003 Kai Tobias Burwieck <kai -at- burwieck.net>
 *
 * This code is distributed under the terms and conditions of the
 * GNU GENERAL PUBLIC LICENSE. See the file COPYING for details.
 *
 */

#include <time.h>
#include <algorithm>
#include <cstring>

#include "player-image.h"
#include "control-image.h"
#include "data-image.h"
#include "setup-image.h"
#include <vdr/i18n.h>
#include "menu-commands.h"
#include "list.h"

#ifdef HAVE_LIBEXIF
#include "exif.h"
#endif

#include <vdr/status.h>
#include <vdr/tools.h>
#include <vdr/plugin.h>
#include <vdr/eitscan.h>
#include <vdr/device.h>
#include <vdr/osd.h>

// --- cImageControl ---------------------------------------------------------

char* cImageControl::m_szLastShowStatusMsg = 0;

void cImageControl::SetSlideShow(cSlideShow *pNewSlideShow)
{
  SetSlideShow(pNewSlideShow, ImageSetup.m_bSlideShow != 0);
}

void cImageControl::SetSlideShow(cSlideShow * pNewSlideShow, bool autoplay)
{
  // Remove old session
#if APIVERSNUM < 20402
  if(cControl::Control())
#else
  bool bHasControl = false;
  {
      cMutexLock ControlMutexLock;
      if(cControl::Control(ControlMutexLock))
          bHasControl = true;
  }
  if(bHasControl)
#endif
  	cControl::Shutdown();

  if(pNewSlideShow) {
    cImageControl* pControl = new cImageControl(pNewSlideShow, autoplay);
    cControl::Launch(pControl);
  }
}
//////////////////////////////////////////////////////////////////////////////
/** C-tor Create for control-object to control the image-player
*/
cImageControl::cImageControl(cSlideShow * pNewSlideShow, bool autoplay)
 : cControl(player = new cImagePlayer(pNewSlideShow))
 , m_pCmdMenu(NULL)
 , m_pDisplayReplay(NULL)
 , m_pictureOsd(NULL)
 , m_pictureWidth(0)
 , m_pictureHeight(0)
 , m_pictureDrawnIndex(-1)
 , m_pictureDrawnStatus(-1)
 , m_pictureDrawnSlide(false)
 , m_pictureDirty(true)
 , m_pictureOutputInitialized(false)
{
  // VDR normally blocks up to 1 second waiting for a remote key.
  // Request rapid foreground iterations only until the first picture is
  // rendered, then return to the normal idle cadence.
  SetNeedsFastResponse(true);
  // Notity all cStatusMonitor
  cStatus::MsgReplaying(this, "image_next", NULL, true );
  
  m_tStarted = time(NULL);
  
  m_eOSDStatusIsOpen = eDisplayNothing;
  // Depends the Setup of ShowReplayMode is ModeOnly visable
  m_eOSDStatusVisable = Setup.ShowReplayMode?eDisplayModeOnly:eDisplayNothing;
  
  m_ePlayMode = ePlayModeNormal;
  m_bSlideShowActiv = autoplay;
  m_bSlideShowBefore = false;

  // Support for Zoom
  m_nZoomFactor = 0;
  m_nRealImageWidth = 0;
  m_nRealImageHeight = 0;

  // Restore the selected image from the directory playlist. 
  // Without this, the slideshow always starts at the first image of the folder.
  if (pNewSlideShow && pNewSlideShow->FirstImage()) {
      int index = 0;
      for (cImageData *img = pNewSlideShow->First(); img; img = pNewSlideShow->Next(img)) {
          if (img->Name()) {
              const char *name = img->Name();
              const char *bname = strrchr(name, '/');
              bname = bname ? bname + 1 : name;
              if (strcmp(bname, pNewSlideShow->FirstImage()) == 0) {
                  player->GotoImage(index);
                  break;
              }
          }
          index++;
      }
  }

  OriginalImage(false);
}


//////////////////////////////////////////////////////////////////////////////
/** D-tor Destroy control-object to control the image-player
*/
cImageControl::~cImageControl()
{
  // Notity cleanup all cStatusMonitor
  cStatus::MsgReplaying(this, "image_next", NULL, false);
  // Stop the worker and detach while the direct-output mode is still
  // active; hiding first would send it back into legacy video output.
  Stop();
  Hide();
}

void cImageControl::Show(void)
{
  // A VDR replay control launched with cControl::Launch() is attached by
  // VDR's main loop, but Show() is NOT called automatically. ProcessKey()
  // invokes this method once after the active menu has closed, so the
  // picture OSD does not compete with SuiteOSD's still-open menu OSD.
  m_pictureOutputInitialized = true;
  // cControl::Show() runs on VDR's foreground thread. Only this thread may
  // allocate and draw a raw OSD; the player thread supplies ARGB frames.
  if (ImageSetup.m_nPictureOutput != 2 && player && !m_pictureOsd) {
    if (OpenPictureOsd()) {
      SetNeedsFastResponse(true);
      player->SetDirectOutput(true, m_pictureWidth, m_pictureHeight);
      player->EnableNativeStill(static_cast<const cControl *>(this));
      // The constructor may already have queued a legacy frame; enqueue
      // the current image once more for direct output.
      player->Convert(szRotation[m_nRotation]);
      isyslog("imageplugin: using true-color OSD picture output (%dx%d)",
              m_pictureWidth, m_pictureHeight);
    } else {
      SetNeedsFastResponse(false);
      isyslog("imageplugin: true-color OSD unavailable; retaining MPEG-2 picture output");
    }
  } else if (!m_pictureOsd) {
    // Explicit legacy output remains event-driven by VDR as before.
    SetNeedsFastResponse(false);
  }
  ShowOSD();
}

void cImageControl::Hide(void)
{
  ClosePictureOsd();
  HideOSD();
    
  if(m_szLastShowStatusMsg)
    free(m_szLastShowStatusMsg);
  m_szLastShowStatusMsg = 0;
}

bool cImageControl::OpenPictureOsd(void)
{
  if (m_pictureOsd)
    return true;

  cDevice *device = cDevice::PrimaryDevice();
  if (!device)
    return false;
  int width = 0;
  int height = 0;
  double pixelAspect = 1.0;
  device->GetOsdSize(width, height, pixelAspect);
  if (width <= 0 || height <= 0)
    return false;

  // A fullscreen 32-bpp OSD is optional: leave the traditional VDR
  // MPEG-2 output untouched when the active output device cannot offer it.
  HideOSD();
  cOsd *osd = cOsdProvider::NewOsd(0, 0);
  if (!osd)
    return false;
  tArea area = {0, 0, width - 1, height - 1, 32};
  if (osd->CanHandleAreas(&area, 1) != oeOk ||
      osd->SetAreas(&area, 1) != oeOk) {
    delete osd;
    return false;
  }

  m_pictureOsd = osd;
  m_pictureWidth = width;
  m_pictureHeight = height;
  m_pictureDirty = true;
  m_pictureDrawnIndex = -1;
  m_pictureDrawnStatus = -1;
  m_pictureImage.reset();
  m_pictureNative = false;
  m_pictureOsd->DrawRectangle(0, 0, width - 1, height - 1, 0xFF000000);
  m_pictureOsd->Flush();
  return true;
}

void cImageControl::ClosePictureOsd(void)
{
  SetNeedsFastResponse(false);
  if (player)
    player->SetDirectOutput(false);
  if (m_pictureOsd) {
    delete m_pictureOsd;
    m_pictureOsd = NULL;
  }
  m_pictureImage.reset();
  m_pictureNative = false;
  m_pictureWidth = 0;
  m_pictureHeight = 0;
  m_pictureDirty = true;
}

void cImageControl::DrawPictureOsd(void)
{
  if (!m_pictureOsd || !player)
    return;

  // Only the foreground thread accesses cOsd. The decoder transfers one
  // shared image through a mutex-protected queue.
  bool native = false;
  std::shared_ptr<cImage> freshFrame = player->TakeDirectPicture(native);
  if (freshFrame || native) {
    m_pictureImage = freshFrame;
    m_pictureNative = native;
    m_pictureDirty = true;
  }
  if (!m_pictureImage && !m_pictureNative)
    return;

  const int index = ImageCurrent();
  const int status = static_cast<int>(m_eOSDStatusVisable);
  if (!m_pictureDirty && m_pictureDrawnIndex == index &&
      m_pictureDrawnStatus == status &&
      m_pictureDrawnSlide == m_bSlideShowActiv)
    return;

  m_pictureOsd->DrawRectangle(0, 0, m_pictureWidth - 1,
                              m_pictureHeight - 1, m_pictureNative ? 0x00000000 : 0xFF000000);
  if (!m_pictureNative)
    m_pictureOsd->DrawImage(cPoint(0, 0), *m_pictureImage);

  // Keep the replay information inside the same OSD, not in a separate
  // skin OSD that could replace the fullscreen photo.
  if (m_eOSDStatusVisable != eDisplayNothing) {
    const cFont *font = cFont::GetFont(fontOsd);
    if (font) {
      const int bannerHeight = font->Height() + 22 +
                               (m_eOSDStatusVisable == eDisplayProgress ? 10 : 0);
      const int top = std::max(0, m_pictureHeight - bannerHeight);
      m_pictureOsd->DrawRectangle(0, top, m_pictureWidth - 1,
                                 m_pictureHeight - 1, 0xD0000000);
      const char *name = FileName();
      if (name) {
        const char *slash = strrchr(name, '/');
        if (slash)
          name = slash + 1;
      } else {
        name = "";
      }
      cString label = cString::sprintf("%s  (%d/%d)%s", name,
                          index + 1, ImageTotal(),
                          m_bSlideShowActiv ? "  [Play]" : "");
      m_pictureOsd->DrawText(14, top + 6, *label, 0xFFFFFFFF,
                             0xD0000000, font, std::max(0, m_pictureWidth - 28));
      if (m_eOSDStatusVisable == eDisplayProgress && ImageTotal() > 0) {
        const int fill = m_pictureWidth * (index + 1) / ImageTotal();
        m_pictureOsd->DrawRectangle(0, m_pictureHeight - 5,
                                   m_pictureWidth - 1, m_pictureHeight - 1,
                                   0xFF444444);
        if (fill > 0)
          m_pictureOsd->DrawRectangle(0, m_pictureHeight - 5,
                                     fill - 1, m_pictureHeight - 1,
                                     0xFF56A9FF);
      }
    }
  }
  m_pictureOsd->Flush();
  // No need for VDR's 10-ms foreground cadence after first image arrives.
  SetNeedsFastResponse(false);
  m_pictureDirty = false;
  m_pictureDrawnIndex = index;
  m_pictureDrawnStatus = status;
  m_pictureDrawnSlide = m_bSlideShowActiv;
}

void cImageControl::ShowOSD()
{
  if (m_pictureOsd) {
    if (player && player->DirectOutputActive()) {
      DrawPictureOsd();
      return; // Do not create a competing skin replay OSD.
    }
    // A background decode failed to produce an ARGB frame. The player has
    // already resumed its MPEG-2 path; release our empty true-color OSD.
    ClosePictureOsd();
  }
  switch(m_eOSDStatusVisable) {
    case eDisplayNothing:	HideOSD();      break;
    case eDisplayModeOnly:	ShowMode();     break;
    case eDisplayProgress:	ShowProgress(); break;
  }
}

void cImageControl::HideOSD(void)
{
  if(eDisplayNothing != m_eOSDStatusIsOpen) {
    if(m_pDisplayReplay) {
		delete m_pDisplayReplay;
		m_pDisplayReplay = NULL;
    }
    m_eOSDStatusIsOpen = eDisplayNothing;
  }

  if (m_pCmdMenu) {
    delete m_pCmdMenu;
    m_pCmdMenu = NULL;
  }

}
//////////////////////////////////////////////////////////////////////////
/** Send Message if changed to any statusmonitor 
*/
void cImageControl::ShowStatusMsg()
{
  char* sz = 0;
  if(IsConvertRunning())  // Display that convert is running
  {
    if (asprintf(&sz,"%s",tr("Convert...")) < 0)
        sz = 0;
  }
  else 
  {
    switch(m_ePlayMode)
    {
      case ePlayModeNormal: 
        if (FileName()) {
            if (asprintf(&sz,"%s",FileName()) < 0) sz = 0;
        }
        break;
      case ePlayModeJump:   if (asprintf(&sz,"%s",tr("Select picture via key 1..9!")) < 0) sz = 0; break;
      case ePlayModeZoom:   if (asprintf(&sz,"%s %dx",tr("Zoom"),m_nZoomFactor) < 0) sz = 0; break;
    }
  }
  if(sz)
  { 
    if(!m_szLastShowStatusMsg 
      || 0 != strcmp(m_szLastShowStatusMsg,sz))
    {
      if(m_szLastShowStatusMsg)
        free(m_szLastShowStatusMsg);
      m_szLastShowStatusMsg = sz;
      cStatus::MsgReplaying(this, "image_next" , m_szLastShowStatusMsg, true );
    }
    else 
      free(sz);
  }
}

void cImageControl::ShowMode(void)
{
  if(eDisplayModeOnly != m_eOSDStatusIsOpen)
  {
    HideOSD(); // Prevent memory leak of previously opened OSD elements
	m_pDisplayReplay = Skins.Current()->DisplayReplay(m_eOSDStatusVisable==eDisplayModeOnly);  
    m_eOSDStatusIsOpen = eDisplayModeOnly;
  }

  int nMaxCharacter = m_pDisplayReplay->EditableWidth();	//FIXME Get OSD-Display width 
  char *sz = MALLOC(char, nMaxCharacter + 1);
  
  if(IsConvertRunning())  // Display that convert is running
  {
    strn0cpy(sz, tr("Convert..."), nMaxCharacter);
  }
  else                    // else Display depends on current play the status
  {
    switch(m_ePlayMode) 
    {
    // Display normal playstatus
    default:
      case ePlayModeNormal:
      {
		// Get the current activ filename
		const char* szFileName = FileName();
		if(!szFileName) {
			free(sz);
			return;
        }
		snprintf(sz, nMaxCharacter, "%s", szFileName);	
        break;
      }
      // Display jumpmode playstatus
      case ePlayModeJump:
      {
        strn0cpy(sz, tr("Select picture via key 1..9!"), nMaxCharacter);
        break;
      }
      // Display zoommode playstatus
      case ePlayModeZoom:
      {
        snprintf(sz, nMaxCharacter, "%s %dx",tr("Zoom"),m_nZoomFactor);
      }
    }
  }
  
  m_pDisplayReplay->SetMode(m_ePlayMode == ePlayModeNormal && m_bSlideShowActiv, true, 1);
  if(m_eOSDStatusVisable!=eDisplayModeOnly)  
	  m_pDisplayReplay->SetTitle(sz);
  free(sz);
}

void cImageControl::ShowProgress(void)
{
  // Get the current activ filename
  const char* szFileName = FileName();
  if(!szFileName)
    return;

  if(eDisplayProgress != m_eOSDStatusIsOpen) {
    HideOSD();
    m_pDisplayReplay = Skins.Current()->DisplayReplay(m_eOSDStatusVisable==eDisplayModeOnly);
    m_pDisplayReplay->SetMarks(&m_Marks);
    m_eOSDStatusIsOpen = eDisplayProgress;
  }

  int nMaxCharacter = m_pDisplayReplay->EditableWidth();	//FIXME Get OSD-Display width 
  //********************************************************************
  // build first Line
  char *sz = MALLOC(char, nMaxCharacter + 1);

  if(IsConvertRunning()) // Display that convert is running
  {
      snprintf(sz, nMaxCharacter, "%s", tr("Convert..."));
  } 
  else
  {
    switch(m_ePlayMode) {
      case ePlayModeJump:
        snprintf(sz, nMaxCharacter, "%s",
             tr("Select picture via key 1..9!"));
        break;
      case ePlayModeZoom:
        snprintf(sz, nMaxCharacter, "%s: %dx (%dx%d)",tr("Zoom"),
                      m_nZoomFactor,
                      m_nRealImageWidth * m_nZoomFactor, 
                      m_nRealImageHeight * m_nZoomFactor);
        break;
      case ePlayModeNormal:
        snprintf(sz, nMaxCharacter, "%s", szFileName);
        break;
    }
  }

    m_pDisplayReplay->SetTitle(sz);

  //********************************************************************
  // show on second line the progressbar
  m_pDisplayReplay->SetProgress(ImageCurrent(), ImageTotal());
  
  snprintf(sz, nMaxCharacter, "%3d", ImageCurrent());
  m_pDisplayReplay->SetCurrent(sz);
  snprintf(sz, nMaxCharacter, "%3d", 
    m_ePlayMode==ePlayModeJump?
      std::min(ImageCurrent()+9,ImageTotal())
      :ImageTotal());
  m_pDisplayReplay->SetTotal(sz);

  m_pDisplayReplay->Flush();
  free(sz);
}





//////////////////////////////////////////////////////////////////////////////
/** VDR-Callback entry for Key was processed
@return eOSState
@param eKeys Key - the processed Keycode
*/
eOSState cImageControl::ProcessKey(eKeys nKey)
{
  // VDR's cControl::Attach() attaches only the player; it does not call
  // cControl::Show(). Initialize the native true-colour OSD on the first
  // foreground key/idle event AFTER the launching OSD menu has exited.
  // Never retry on every kNone if the output device rejects true-colour.
  if (!m_pictureOutputInitialized && player && player->IsAttached())
    Show();

  // Check for next image
  SlideImage();

  // Deny EITScanner on Live Audio
  if(ImageSetup.m_bLiveAudio)
     EITScanner.Activity();

  eOSState eOSRet = osContinue;
  
  if(m_pCmdMenu 
    || (m_ePlayMode != ePlayModeJump && (nKey == kRed)))
  {
    return ProcessKeyCommands(nKey);
  }
  else
  {
    switch(nKey) 
    {
        //processed global keybindings
        //None key, check for ErrorMsg from Worker
        case kNone:   if(player)player->ErrorMsg(); break;
        case kOk:     ToggleShowMode();             break;
        // Toggle between Play/Pause
        case kPlay:
        case kPause:  ToggleSlideShowActiv();       break;
        // Stop Plugin    
        case kStop:     
        case kBlue:    eOSRet = ProcessKeyStopped();    break;
  
        default: //processed PlayMode depends keybindings
        {
            switch(m_ePlayMode)
            {
                case ePlayModeNormal: eOSRet = ProcessKeyPlayMode(nKey); break;
                case ePlayModeZoom:   eOSRet = ProcessKeyZoomMode(nKey); break;
                case ePlayModeJump:   eOSRet = ProcessKeyJumpMode(nKey); break;
            }
        }
    }
  }
  // show current state at OSD
  if(eOSRet == osContinue)
  {
    ShowOSD();
    ShowStatusMsg();
  }
  return eOSRet;
}

//////////////////////////////////////////////////////////////////////////////
/** Handle a Key stroke on normal playmode
@return eOSState
@param eKeys Key - the processed Keycode
*/
eOSState cImageControl::ProcessKeyPlayMode(eKeys nKey)
{

  switch (nKey & ~k_Repeat) {
  // Change time how long image is see
  case k4:    DecSlideTime();          return osContinue;
  case k6:    IncSlideTime();          return osContinue;
  }

  switch (nKey)
  {
  // Mode select
  case kBack: return ProcessKeyStopped();
  case k0:    OriginalImage(false);    break;  
  case k8:    ProcessKeyBeginJump();   break;
  case k5:    ProcessKeyBeginZoom();   break;
  
  // Rotate the image
  case k1:    LFlipImage();            break;
  case k3:    RFlipImage();            break;
      
  // Navigate between images
  case kLeft: PrevImage(1);            break;
  case kRight:NextImage(1);            break;
  case kDown: PrevImage(3);            break;
  case kUp:   NextImage(3);            break;
  case k7:    PrevImage(5);            break;
  case k9:    NextImage(5);            break;
   
  default:                             break;
  }
  
  return osContinue;
}

//////////////////////////////////////////////////////////////////////////////
/** Handle a Key stroke on jumpmode
@return eOSState
@param eKeys Key - the processed Keycode
*/
eOSState cImageControl::ProcessKeyJumpMode(eKeys nKey)
{
  switch (nKey)
  {
  case kBack:     // Restore Originalimage
  case k0:	OriginalImage(true);          break;  
  
  case k1...k9:   //Picture select
  {
    const int nPicture = nKey - k1;
    NextImage(nPicture);
    break;
  }
    
  // Navigate between images
  case kLeft:     ConvertJump(-9);         break;
  case kRight:    ConvertJump(9);          break;
  
  default:                                 break;
  }
  
  return osContinue;
}

//////////////////////////////////////////////////////////////////////////////
/** Handle a Key stroke on jumpmode
@return eOSState
@param eKeys Key - the processed Keycode
*/
eOSState cImageControl::ProcessKeyZoomMode(eKeys nKey)
{
  switch (nKey)
  {
  // Mode select
  case k0:    OriginalImage(true);        break;  
  case kBack: 
  case k8:    ZoomOut();                  break;
  case k5:    ZoomIn();                   break;
  
  // Navigate inside image
  case kLeft: MoveZoomWindow(eLeft);      break;
  case kRight:MoveZoomWindow(eRight);     break;
  case kUp:   MoveZoomWindow(eUp);        break;
  case kDown: MoveZoomWindow(eDown);      break;
  
  default:                                break;
  }
  
  return osContinue;
}

//////////////////////////////////////////////////////////////////////////////
/** Zoom inside a image
*/
void cImageControl::ZoomIn()
{
  if(m_nZoomFactor < (m_nZoomMin + 5)) //Allow 5 Zoomlevel
  {
    ++m_nZoomFactor;
    ConvertZoom();
  }
}

//////////////////////////////////////////////////////////////////////////////
/** Zoom outside a image
*/
void cImageControl::ZoomOut()
{
  if(m_nZoomFactor > m_nZoomMin)
  {
    --m_nZoomFactor;
    ConvertZoom();
  } 
  else
  {
    OriginalImage(true);
  }
}

//////////////////////////////////////////////////////////////////////////////
/** Navigate inside a zoomed image
@param eDirection nDirection - the wished navigation direction
*/
void cImageControl::MoveZoomWindow(eDirection nDirection)
{
  bool bReZoomImage = false;
  
  switch(nDirection)
  {
    case eRight:  
      if(m_nZoomXMax > 0 && m_nMoveStepX < (m_nMaxStepX-1))
      {
        ++m_nMoveStepX;
        bReZoomImage = true;
      }      
      break;
    case eLeft:
      if(m_nZoomXMax > 0 && m_nMoveStepX > (m_nMaxStepX-1)*-1)
      {
        --m_nMoveStepX;
        bReZoomImage = true;
      }      
      break;
    case eDown:
      if(m_nZoomYMax > 0 && m_nMoveStepY < (m_nMaxStepY-1))
      {
        ++m_nMoveStepY;
        bReZoomImage = true;
      }      
      break;
    case eUp: 
      if(m_nZoomYMax > 0 && m_nMoveStepY > (m_nMaxStepY-1)*-1)
      {
        --m_nMoveStepY;
        bReZoomImage = true;
      }      
      break;
  }
  if(bReZoomImage)
    ConvertZoom();
}

//////////////////////////////////////////////////////////////////////////////
/** Check if key for pluginstop was processed
@return eOSState
@param eKeys Key - the processed Keycode
*/
eOSState cImageControl::ProcessKeyStopped()
{
  if(player)
  {
    if(ePlayModeNormal != m_ePlayMode)
    {
        OriginalImage(true);
        return osContinue;
    }
  
  }

  // VDR owns the control shutdown. Do not discard Back/Stop during decode.
  // The destructor stops the worker before releasing its resources.
  return osEnd;
}


//////////////////////////////////////////////////////////////////////////////
/** Key was processed for Jumpmode
*/
void cImageControl::ProcessKeyBeginJump()
{
  m_bSlideShowBefore = m_bSlideShowActiv;
  
  m_bSlideShowActiv = false;
  
  ConvertJump(0);
  m_ePlayMode = ePlayModeJump;
}

//////////////////////////////////////////////////////////////////////////////
/** Key was processed for Zoommode
*/
void cImageControl::ProcessKeyBeginZoom()
{
  m_bSlideShowBefore = m_bSlideShowActiv;
  
  m_bSlideShowActiv = false;
  PictureZoomInitial();
  m_ePlayMode = ePlayModeZoom;
}

 //////////////////////////////////////////////////////////////////////////////
/** Toogle between all supported OSD Modes 
*/
void cImageControl::ToggleShowMode(void)
{
  switch(m_eOSDStatusVisable)
  {
    case eDisplayNothing:   m_eOSDStatusVisable = eDisplayModeOnly; break;
    case eDisplayModeOnly:  m_eOSDStatusVisable = eDisplayProgress; break;
    case eDisplayProgress:  m_eOSDStatusVisable = eDisplayNothing;  break;
  }
}

//////////////////////////////////////////////////////////////////////////////
/** Toogle between Play and Stop of the current SlideShow 
*/
void cImageControl::ToggleSlideShowActiv(void)
{
  m_nZoomFactor = 0;
  m_bSlideShowActiv = !m_bSlideShowActiv;
  m_ePlayMode = ePlayModeNormal;
}

//////////////////////////////////////////////////////////////////////////////
/** Handle a Key stroke on commandsmenu
@return eOSState
@param eKeys Key - the processed Keycode
*/
eOSState cImageControl::ProcessKeyCommands(eKeys nKey)
{
  if(m_pCmdMenu)
  {
    eOSState eOSRet = m_pCmdMenu->ProcessKey(nKey);
    switch(eOSRet)
    {
      case osEnd:
      case osBack:
        if(m_pCmdMenu->HasImageChanged())
          OriginalImage(false); 
        delete m_pCmdMenu;
        m_pCmdMenu = NULL;
        Show(); // Restore true-color OSD after the command menu closes.
        return osContinue;
      default:
        return eOSRet;
    }
  }
  else
  {
    if(!CheckAccess()) {
      OSD_ErrorNumMsg(errno,tr("Operation failed"));
      return osContinue;
    }
  
    cImageCommands* pCmd = new cImageCommands;
    if(!pCmd)
      return osContinue;
      
    // Load additional Commands (mit automatischem Fallback auf alte Config)
    cString szCmdSource = AddDirectory(cPlugin::ConfigDirectory(g_szConfigDirectory), "imagecmds.conf");
    if (!pCmd->Load(szCmdSource) || pCmd->Count() <= 0) {
        cString szOldCmdSource = AddDirectory(cPlugin::ConfigDirectory("image"), "imagecmds.conf");
        pCmd->Load(szOldCmdSource);
    }
  
    if(pCmd->Count() <= 0)  {
      delete pCmd;
      return osContinue;
    }
    
    Hide();
    
    const char* szFileName = FileName(); 
    if (!szFileName)
        return osContinue; // Cannot open commands menu without a file
    char* szTitle; 
    if (asprintf(&szTitle,"%s (%s)",tr("Commands"),basename(szFileName)) < 0)
        szTitle = 0;
    m_pCmdMenu = new cImageMenuCommands(szTitle,pCmd,szFileName);
    free(szTitle);
  
    return osContinue;
  }
}


//////////////////////////////////////////////////////////////////////////////
/** Check to get access for to viewed file
@return bool - false access was denied
*/
bool cImageControl::CheckAccess() const
{
  if(!player) // Playback stopped ?
  {
    errno = EFAULT;
    return false;
  }
  
  errno = 0; // unset error
  const char *szFileName = player->FileName();
  if(szFileName 
    && 0 == access(szFileName,F_OK))
  {
    return true;
  }        
  if(!errno) // if unknown error 
    errno = ENOENT;
  return false;
}

const char* cImageControl::szRotation [] = 
{
    "rotated", //0
    "right",   //1
    "original",//2
    "left",    //3
};

void cImageControl::OriginalImage(bool bCached)
{
  SetAspectRatioEnv();
  m_nZoomFactor = 0;
  // EXIF orientation is applied once by cImagePlayer::Convert().
  // Manual rotation is always relative to that orientation.
  m_nRotation = 2;
  m_ePlayMode = ePlayModeNormal;
  if(!CheckAccess()
    || !player->Convert((bCached && m_nRotation == 2)?"":szRotation[m_nRotation]))
  {
    OSD_ErrorNumMsg(errno,tr("Operation failed"));
  }
}

void cImageControl::RFlipImage(void)
{
  SetAspectRatioEnv();
  m_ePlayMode = ePlayModeNormal;
  m_nRotation = (m_nRotation + memberof(szRotation) - 1) % memberof(szRotation);
  
  if(!CheckAccess()
    || !player->Convert(szRotation[m_nRotation]))
  {
      OSD_ErrorNumMsg(errno,tr("Operation failed"));
  }
}

void cImageControl::LFlipImage(void)
{
  SetAspectRatioEnv();
  m_ePlayMode = ePlayModeNormal;
  ++m_nRotation;
  m_nRotation %= memberof(szRotation);

  if(!CheckAccess()
    || !player->Convert(szRotation[m_nRotation]))
  {
      OSD_ErrorNumMsg(errno,tr("Operation failed"));
  }
}

void cImageControl::PictureZoomInitial(void)
{
  cImageData* pImage = theSlideShow.GetImage();
  if(!pImage || !player)
    return;

  unsigned int nMaxWidth = player->UseWidth();
  unsigned int nMaxHeight = player->UseHeight();

  if (nMaxWidth == 0) nMaxWidth = 1;
  if (nMaxHeight == 0) nMaxHeight = 1;
  
  // Get the real image dimensions from the player, which knows them from the last decode.
  m_nRealImageWidth = player->SourceWidth();
  m_nRealImageHeight = player->SourceHeight();

  // Fallback if dimensions are not yet known (e.g. image not decoded yet)
  if (m_nRealImageWidth <= 0 || m_nRealImageHeight <= 0) {
      esyslog("imageplugin: Could not get real image dimensions for zoom. Using OSD size as fallback.");
      m_nRealImageWidth = nMaxWidth;
      m_nRealImageHeight = nMaxHeight;
  }

  strncpy(m_szZoomRotation, szRotation[m_nRotation], sizeof(m_szZoomRotation) - 1);
  m_szZoomRotation[sizeof(m_szZoomRotation) - 1] = '\0';

  if(m_nRealImageWidth > nMaxWidth 
    || m_nRealImageHeight > nMaxHeight )
    m_nZoomMin = 1;
  else
  {  
    if (m_nRealImageWidth > 0)
      m_nZoomMin = ((nMaxWidth / 100) + 1) /m_nRealImageWidth;
  }
  if (m_nZoomMin <= 0)
      m_nZoomMin = 1;
  
  // Start with minimum zoom
  m_nZoomFactor = m_nZoomMin;
  // Set Move to center
  m_nMoveStepX = 0;
  m_nMoveStepY = 0;
  
  ConvertZoom();
}

void cImageControl::ConvertZoom()
{
  SetAspectRatioEnv();
  if(!player)
    return;
  
  unsigned int nMaxWidth = player->UseWidth();
  unsigned int nMaxHeight = player->UseHeight();
  if (nMaxWidth == 0) nMaxWidth = 1;
  if (nMaxHeight == 0) nMaxHeight = 1;

  m_ePlayMode = ePlayModeZoom;

  // How may pixel are outside screen after zoom
  m_nZoomXMax = (int)(m_nRealImageWidth  * m_nZoomFactor) - (int)nMaxWidth;
  m_nZoomYMax = (int)(m_nRealImageHeight * m_nZoomFactor) - (int)nMaxHeight;

  // If image bigger than screen, how many step can i'm move in zoomed image
  if(m_nZoomXMax > 0)
  {  
    m_nMaxStepX = (m_nRealImageWidth  * m_nZoomFactor) /  nMaxWidth * 2;
    if(abs(m_nMoveStepX) >= m_nMaxStepX)
      m_nMoveStepX = m_nMoveStepX > 0 ? m_nMaxStepX -1 : -(m_nMaxStepX -1);
  }
  else 
  {
    m_nMoveStepX = 0;
    m_nMaxStepX = 0;
  }

  if(m_nZoomYMax > 0)
  {
    m_nMaxStepY = (m_nRealImageHeight * m_nZoomFactor) /  nMaxHeight * 2;
    if(abs(m_nMoveStepY) >= m_nMaxStepY)
      m_nMoveStepY = m_nMoveStepY > 0 ? m_nMaxStepY -1 : -(m_nMaxStepY -1);
  }
  else 
  {
    m_nMoveStepY = 0;
    m_nMaxStepY = 0;
  }

  // Set Offset to center
  int nLeftPos  = m_nZoomXMax/2;
  int nTopPos  = m_nZoomYMax/2;
    
  // Offset the moved position
  if(m_nMaxStepX > 0)
    nLeftPos += (m_nZoomXMax/m_nMaxStepX)*m_nMoveStepX;
  if(m_nMaxStepY > 0)
    nTopPos += (m_nZoomYMax/m_nMaxStepY)*m_nMoveStepY;

  // execute
  if(!CheckAccess()
    || !player->ConvertZoom(m_szZoomRotation, m_nZoomFactor, nLeftPos, nTopPos))
  {
    OSD_ErrorNumMsg(errno,tr("Operation failed"));
  }
}

void cImageControl::ConvertJump(int nOffset)
{
  SetAspectRatioEnv();
  m_ePlayMode = ePlayModeJump;
  if(!CheckAccess() 
    || !player->ConvertJump(nOffset))
  {
    OSD_ErrorNumMsg(errno,tr("Operation failed"));
  }
}

bool cImageControl::IsConvertRunning() const
{
  if(player) 
   return player->IsConvertRunning();
  return false;
}

void cImageControl::SetAspectRatioEnv(void) {
    int osdWidth = 0;
    int osdHeight = 0;
    double aspect = 0.0;
    
    cDevice::PrimaryDevice()->GetOsdSize(osdWidth, osdHeight, aspect);

    if (osdHeight > 0) {
        // Calculate aspect ratio.
        // Ein Schwellenwert von 1.55 wird verwendet, um 4:3 (ca. 1.33) von 16:9 (ca. 1.77) zu unterscheiden.
        double aspectRatio = (double)osdWidth / osdHeight;

        if (aspectRatio > 1.55) { // Wenn das Verhältnis größer als 1.55 ist, gehen wir von 16:9 aus.
            setenv("ASPECT_RATIO", "16:9", 1);
        } else { // Andernfalls wird 4:3 als Standard angenommen.
            setenv("ASPECT_RATIO", "4:3", 1);
        }
    }
}


void cImageControl::NextImage(int Step)
{
  if(!player)
    return;
  if(ePlayModeNormal != m_ePlayMode)
  {
    m_ePlayMode = ePlayModeNormal;
    m_bSlideShowActiv = m_bSlideShowBefore;
  }
  if(player->NextImage(Step))
    OriginalImage(true);
  m_tStarted = time(NULL);
}



void cImageControl::PrevImage(int Step)
{
  if(!player)
    return;
  if(ePlayModeNormal != m_ePlayMode)
  {
    m_ePlayMode = ePlayModeNormal;
    m_bSlideShowActiv = m_bSlideShowBefore;
  }
  if(player->PrevImage(Step))
    OriginalImage(true);
  m_tStarted = time(NULL);
}


void cImageControl::GotoImage(int Pict)
{
  if(!player)
    return;
  if(ePlayModeNormal != m_ePlayMode)
  {
    m_ePlayMode = ePlayModeNormal;
    m_bSlideShowActiv = m_bSlideShowBefore;
  }
  if(player->GotoImage(Pict))
    OriginalImage(true);
  m_tStarted = time(NULL);
}


int cImageControl::ImageTotal(void) const
{
  if(!player)
    return 0;
  return theSlideShow.ImageTotal();
}

int cImageControl::ImageCurrent(void) const
{
  if(!player)
    return 0;
  return theSlideShow.ImageCurrent();
}

const char* cImageControl::FileName(void) const
{
  if(!player)
    return 0;
  return player->FileName();
}



void cImageControl::SlideImage()
{
  if(m_bSlideShowActiv && !IsConvertRunning())
  {
    if(ImageSetup.m_nSSsec <= 
        (time(NULL) - m_tStarted))
    {
      NextImage(1);
    }
  }
}

void cImageControl::Stop(void)
{
  cImagePlayer *old = player;
  player = NULL;
  cControl::player = NULL; // also supported by older VDR headers
  delete old;
}

void cImageControl::IncSlideTime(void)
{
  if(ImageSetup.m_nSSsec < cImageSetup::m_cSSMax) {
	    ImageSetup.m_nSSsec++;
	}
}

void cImageControl::DecSlideTime(void)
{
  if(ImageSetup.m_nSSsec > cImageSetup::m_cSSMin) {
	    ImageSetup.m_nSSsec--;
	}
}
