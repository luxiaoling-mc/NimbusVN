#include "tjsCommHead.h"
#include "Platform.h"
#include "PlatformFile.h"
#include "UtilStreams.h"

#import <Foundation/Foundation.h>

#include <mach/mach.h>
#include <sys/sysctl.h>

#include <string>

//---------------------------------------------------------------------------
tTVPMemoryStream* GetResourceStream(const ttstr& filename)
{
#if defined(_KRKR_MACOS)
    // macOS CLI build keeps Res beside the executable, matching Linux/Windows.
    // App bundle builds may place resources under Contents/Resources.
    ttstr exeResourceBase = TVPNormalizeStorageName(TVPNativeExeDir) + TJS_N("Res/");
    try
    {
        tTJSBinaryStream* tmp = TVPCreateBinaryStreamForRead(exeResourceBase + filename, 0);
        tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, tmp->GetSize());
        tmp->ReadBuffer(ret->GetInternalBuffer(), tmp->GetSize());
        delete tmp;
        return ret;
    }
    catch (...)
    {
    }
#endif

    @autoreleasepool
    {
        NSString* resRoot = [[NSBundle mainBundle] resourcePath];
        if (!resRoot)
            return nullptr;

        std::string fn = filename.AsStdString();
        NSString* name = [NSString stringWithUTF8String:fn.c_str()];
        NSString* path = [resRoot stringByAppendingPathComponent:name];
        NSData* data = [NSData dataWithContentsOfFile:path];
        if (!data)
        {
            path = [[resRoot stringByAppendingPathComponent:@"Res"] stringByAppendingPathComponent:name];
            data = [NSData dataWithContentsOfFile:path];
        }
        if (!data)
            return nullptr;

        tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, (tjs_uint)data.length);
        memcpy(ret->GetInternalBuffer(), data.bytes, data.length);
        return ret;
    }
}
//---------------------------------------------------------------------------
void TVPInvokeMenu(int x, int y, void* _menu)
{
}
//---------------------------------------------------------------------------
