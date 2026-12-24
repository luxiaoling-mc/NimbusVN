// OHOS core — platform entry, resource stream, menus
// References linux_core.cpp for implementation patterns

#include "tjsCommHead.h"
#include "Platform.h"
#include "PlatformFile.h"
#include "platform/PlatformFile.h"
#include "UtilStreams.h"
#include "TVPApplication.h"
#include "TVPMsg.h"
#include "TVPCompositor.h"
#include "platform/ohos/EngineNapi.h"

#include <cstdio>
#include <cstring>
#include <hilog/log.h>
#include <rawfile/raw_file_manager.h>
#include <rawfile/raw_file.h>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x3200
#define LOG_TAG "krkr"

//---------------------------------------------------------------------------
tTVPMemoryStream* GetResourceStream(const ttstr& filename)
{
    auto* mgr = nimbus::platform::OhosEngineHost::instance().resource_manager();
    if (!mgr) {
        // 回退到文件系统方式
        ttstr path = TVPNormalizeStorageName(nimbus::platform::default_file_dir()) + TJS_N("/Res/") + filename;
        tTJSBinaryStream* stream = TVPCreateBinaryStreamForRead(path, TJS_BS_READ);
        if (!stream) return nullptr;
        tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, stream->GetSize());
        stream->ReadBuffer(ret->GetInternalBuffer(), stream->GetSize());
        delete stream;
        return ret;
    }

    // 使用 OHOS RawFile API 从 rawfile 读取
    std::string rawPath = "Res/" + filename.AsStdString();
    RawFile* rawFile = OH_ResourceManager_OpenRawFile(mgr, rawPath.c_str());
    if (!rawFile) {
        OH_LOG_WARN(LOG_APP, "RawFile not found: %{public}s", rawPath.c_str());
        return nullptr;
    }

    long size = OH_ResourceManager_GetRawFileSize(rawFile);
    if (size <= 0) {
        OH_ResourceManager_CloseRawFile(rawFile);
        return nullptr;
    }

    tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, size);
    int bytesRead = OH_ResourceManager_ReadRawFile(rawFile, ret->GetInternalBuffer(), size);
    OH_ResourceManager_CloseRawFile(rawFile);

    if (bytesRead != size) {
        delete ret;
        return nullptr;
    }
    return ret;
}

//---------------------------------------------------------------------------
void TVPInvokeMenu(int x, int y, void* _menu)
{
    // OHOS 菜单通过 ArkTS 实现，C++ 侧无需处理
}

// ─── libpng NEON stubs (compiled without ARM NEON intrinsics) ─────
extern "C" {
void png_riffle_palette_neon(void*, void*, int, int) {}
void png_do_expand_palette_rgba8_neon(void*, void*, int, int, int) {}
void png_do_expand_palette_rgb8_neon(void*, void*, int, int, int) {}
void png_init_filter_functions_neon(void*, unsigned int) {}
}
