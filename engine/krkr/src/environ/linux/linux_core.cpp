#include "tjsCommHead.h"

#include "Platform.h"
#include "TVPApplication.h"
#include "UtilStreams.h"
#include "PlatformVideo.h"

//---------------------------------------------------------------------------
tTVPMemoryStream* GetResourceStream(const ttstr& filename)
{
    static ttstr resourceBasePath = TVPNormalizeStorageName(TVPNativeExeDir) + TJS_N("Res/");
    tTJSBinaryStream* tmp = TVPCreateBinaryStreamForRead(resourceBasePath + filename, 0);
    tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, tmp->GetSize());
    tmp->ReadBuffer(ret->GetInternalBuffer(), tmp->GetSize());
    delete tmp;
    return ret;
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
void TVPInvokeMenu(int x, int y, void* _menu)
{

}
//---------------------------------------------------------------------------
//---------------------------------------------------------------------------
// Linux 没有系统视频播放器实现（视频走 FFmpeg/wuffmpeg 插件路径）
// 返回 nullptr，调用方会回退到 NullLayerPlayer / NullOverlayPlayer
// （见 krmovie.cpp TryCreateLayer / TryCreateOverlay）
//---------------------------------------------------------------------------
LayerVideoPlayer* CreateLayerVideoPlayer(TVPVideoEventCallback /*cb*/, void* /*cbctx*/)
{
    return nullptr;
}
OverlayVideoPlayer* CreateOverlayVideoPlayer(TVPVideoEventCallback /*cb*/, void* /*cbctx*/)
{
    return nullptr;
}
