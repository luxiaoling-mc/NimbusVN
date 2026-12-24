#pragma once

#include "UtilStreams.h"
#include "TVPLocalFileStream.h"

//---------------------------------------------------------------------------
// TJS storage bridges (platform implementations live in engine/common/platform)
//---------------------------------------------------------------------------
// creates the platform-specific file storage media
iTVPStorageMedia* TVPCreateFileMedia();
// engine/resource bundle stream (resolved by each platform backend/adapter)
tTVPMemoryStream* GetResourceStream(const ttstr& filename);
// TJS storage name normalization hook (platform-specific path prefix)
void TVPPreNormalizeStorageName(ttstr& name);

#ifndef S_IFDIR
#define S_IFDIR 0x4000
#endif
#ifndef S_IFREG
#define S_IFREG 0x8000
#endif
