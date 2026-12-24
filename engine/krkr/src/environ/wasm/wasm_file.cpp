// WASM platform file adapter (TJS storage bridge).
// All platform file I/O / HTTP Range reads live in engine/common/platform/wasm.
#include "tjsCommHead.h"
#include "Platform.h"
#include "PlatformFile.h"
#include "TVPStorage.h"
#include "TVPMsg.h"
#include "UtilStreams.h"
#include "tjsError.h"

#include "platform/PlatformFile.h"

#include <cstring>
#include <string>

namespace {

bool is_listable_path(const std::string& path)
{
    auto under = [&](const char* root) {
        const size_t n = std::strlen(root);
        if (path.compare(0, n, root) != 0) return false;
        return path.size() == n || path[n] == '/';
    };
    return under("/save") || under("/savedata") || under("/games");
}

} // namespace

// ========================================================================
// tTVPFileMedia
// ========================================================================
class tTVPFileMedia : public iTVPStorageMedia
{
    tjs_uint RefCount;
public:
    tTVPFileMedia() { RefCount = 1; }
    ~tTVPFileMedia() { ; }
    void AddRef() { RefCount++; }
    void Release() { if (RefCount == 1) delete this; else RefCount--; }
    void GetName(ttstr& name) { name = TJS_N("file"); }
    void NormalizeDomainName(ttstr& name);
    void NormalizePathName(ttstr& name);
    bool CheckExistentStorage(const ttstr& name);
    tTJSBinaryStream* Open(const ttstr& name, tjs_uint32 flags);
    void GetListAt(const ttstr& name, iTVPStorageLister* lister);
    void GetLocallyAccessibleName(ttstr& name);
};

void tTVPFileMedia::NormalizeDomainName(ttstr& name)
{
    tjs_char* p = name.Independ();
    while (*p) { if (*p >= TJS_N('A') && *p <= TJS_N('Z')) *p += TJS_N('a') - TJS_N('A'); p++; }
}

void tTVPFileMedia::NormalizePathName(ttstr& name) {}

bool tTVPFileMedia::CheckExistentStorage(const ttstr& name)
{
    if (name.IsEmpty()) return false;
    ttstr _name(name);
    GetLocallyAccessibleName(_name);
    const std::string spath = _name.AsStdString();
    if (spath.empty()) return false;
    return nimbus::platform::exists(spath);
}

tTJSBinaryStream* tTVPFileMedia::Open(const ttstr& name, tjs_uint32 flags)
{
    if (name.IsEmpty())
        TVPThrowExceptionMessage(TVPCannotOpenStorage, TJS_N("\"\""));
    ttstr _name(name);
    GetLocallyAccessibleName(_name);
    return TVPCreateLocalFileStream(name, _name, flags);
}

void tTVPFileMedia::GetListAt(const ttstr& _name, iTVPStorageLister* lister)
{
    ttstr name(_name);
    GetLocallyAccessibleName(name);
    const std::string spath = name.AsStdString();
    if (!is_listable_path(spath)) return;
    nimbus::platform::list_directory(spath,
                                     [&](const nimbus::platform::DirEntry& e)
                                     {
                                         lister->Add(ttstr(e.name));
                                     });
}

void tTVPFileMedia::GetLocallyAccessibleName(ttstr& name)
{
    ttstr newname;
    const tjs_char* ptr = name.c_str();
    if (TJS_strncmp(ptr, TJS_N("file://./"), 9) == 0) {
        ptr += 9;
        if (ptr[1] == TJS_N(':') && ptr[2] == TJS_N('/')) ptr += 3;
        newname = TJS_N("/") + ttstr(ptr);
    } else if (ptr[0] == TJS_N('.') && (ptr[1] == TJS_N('/') || ptr[1] == 0)) {
        newname = TJS_N("/") + ttstr(ptr + (ptr[1] == TJS_N('/') ? 2 : 1));
    } else if (ptr[0] != TJS_N('/')) {
        newname = TJS_N("/") + ttstr(ptr);
    } else {
        newname = name;
    }
    tjs_char* pp = newname.Independ();
    while (*pp) { if (*pp == TJS_N('\\')) *pp = TJS_N('/'); pp++; }
    name = newname;
}

iTVPStorageMedia* TVPCreateFileMedia()
{
    return new tTVPFileMedia;
}

// Exported stub for Emscripten
extern "C" void wasmIDBListCallback(int count, void* ptr) {}
