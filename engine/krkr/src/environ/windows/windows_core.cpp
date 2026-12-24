#include "tjsCommHead.h"

#include "Platform.h"
#include "PlatformFile.h"
#include "platform/PlatformFile.h"
#include "TVPMsg.h"
#include "TVPApplication.h"
#include "TVPSystem.h"
#include "WindowManager.h"

#include "tjsNativeMenuItem.h"

#include <sys/utime.h>
#include <Windows.h>
#include <Psapi.h>

//---------------------------------------------------------------------------
// tTVPFileMedia
//---------------------------------------------------------------------------
class tTVPFileMedia : public iTVPStorageMedia
{
    tjs_uint RefCount;

public:
    tTVPFileMedia() { RefCount = 1; }
    ~tTVPFileMedia() { ; }

    void AddRef() { RefCount++; }
    void Release()
    {
        if (RefCount == 1)
            delete this;
        else
            RefCount--;
    }

    void GetName(ttstr& name) { name = TJS_N("file"); }

    void NormalizeDomainName(ttstr& name);
    void NormalizePathName(ttstr& name);
    bool CheckExistentStorage(const ttstr& name);
    tTJSBinaryStream* Open(const ttstr& name, tjs_uint32 flags);
    void GetListAt(const ttstr& name, iTVPStorageLister* lister);
    void GetLocallyAccessibleName(ttstr& name);

public:
    void GetLocalName(ttstr& name);
};
//---------------------------------------------------------------------------
void tTVPFileMedia::NormalizeDomainName(ttstr& name)
{
    // normalize domain name
    // make all characters small
    tjs_char* p = name.Independ();
    while (*p)
    {
        if (*p >= TJS_N('A') && *p <= TJS_N('Z'))
            *p += TJS_N('a') - TJS_N('A');
        p++;
    }
}
//---------------------------------------------------------------------------
void tTVPFileMedia::NormalizePathName(ttstr& name)
{
    // normalize path name
    // make all characters small
    tjs_char* p = name.Independ();
    while (*p)
    {
        if (*p >= TJS_N('A') && *p <= TJS_N('Z'))
            *p += TJS_N('a') - TJS_N('A');
        p++;
    }
}
//---------------------------------------------------------------------------
bool tTVPFileMedia::CheckExistentStorage(const ttstr& name)
{
    if (name.IsEmpty())
        return false;

    ttstr _name(name);
    GetLocalName(_name);

    return nimbus::platform::is_file(_name.AsStdString());
}
//---------------------------------------------------------------------------
tTJSBinaryStream* tTVPFileMedia::Open(const ttstr& name, tjs_uint32 flags)
{
    // open storage named "name".
    // currently only local/network(by OS) storage systems are supported.
    if (name.IsEmpty())
        TVPThrowExceptionMessage(TVPCannotOpenStorage, TJS_N("\"\""));

    ttstr origname = name;
    ttstr _name(name);
    GetLocalName(_name);

    return TVPCreateLocalFileStream(origname, _name, flags);
}
//---------------------------------------------------------------------------
void tTVPFileMedia::GetListAt(const ttstr& _name, iTVPStorageLister* lister)
{
    ttstr name(_name);
    GetLocalName(name);
    nimbus::platform::list_directory(
        name.AsStdString(),
        [lister](const nimbus::platform::DirEntry& e)
        {
            if (e.is_dir) return;
            ttstr lname(e.name);
            tjs_char* p = lname.Independ();
            while (*p)
            {
                if (*p >= TJS_N('A') && *p <= TJS_N('Z')) *p += TJS_N('a') - TJS_N('A');
                p++;
            }
            lister->Add(lname);
        });
}
//---------------------------------------------------------------------------
void tTVPFileMedia::GetLocallyAccessibleName(ttstr& name)
{
    ttstr newname;

    const tjs_char* ptr = name.c_str();

    if (TJS_strncmp(ptr, TJS_N("./"), 2))
    {
        // differs from "./",
        // this may be a UNC file name.
        // UNC first two chars must be "\\\\" ?
        // AFAIK 32-bit version of Windows assumes that '/' can be used as a path
        // delimiter. Can UNC "\\\\" be replaced by "//" though ?

        newname = ttstr(TJS_N("\\\\")) + ptr;
    }
    else
    {
        ptr += 2; // skip "./"
        if (!*ptr)
        {
            newname = TJS_N("");
        }
        else
        {
            tjs_char dch = *ptr;
            if (*ptr < TJS_N('a') || *ptr > TJS_N('z'))
            {
                newname = TJS_N("");
            }
            else
            {
                ptr++;
                if (*ptr != TJS_N('/'))
                {
                    newname = TJS_N("");
                }
                else
                {
                    newname = ttstr(dch) + TJS_N(":") + ptr;
                }
            }
        }
    }

    // change path delimiter to '\\'
    tjs_char* pp = newname.Independ();
    while (*pp)
    {
        if (*pp == TJS_N('/'))
            *pp = TJS_N('\\');
        pp++;
    }
    name = newname;
}
//---------------------------------------------------------------------------
void tTVPFileMedia::GetLocalName(ttstr& name)
{
    ttstr tmp = name;
    GetLocallyAccessibleName(tmp);
    if (tmp.IsEmpty())
        TVPThrowExceptionMessage(TVPCannotGetLocalName, name);
    name = tmp;
}
//---------------------------------------------------------------------------
iTVPStorageMedia* TVPCreateFileMedia()
{
    return new tTVPFileMedia;
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
tTVPMemoryStream* GetResourceStream(const ttstr& filename)
{
    static ttstr resourceBasePath = TVPNormalizeStorageName(TVPNativeExeDir) + TJS_N("Res/");
    tTJSBinaryStream* tmp = TVPCreateBinaryStreamForRead(resourceBasePath + filename, 0);
    if (!tmp) return nullptr;
    tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, tmp->GetSize());
    tmp->ReadBuffer(ret->GetInternalBuffer(), tmp->GetSize());
    delete tmp;
    return ret;
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
void TVPPreNormalizeStorageName(ttstr& name)
{
    // if the name is an OS's native expression, change it according with the
    // TVP storage system naming rule.
    tjs_int namelen = name.GetLen();
    if (namelen == 0)
        return;
    if (namelen >= 2)
    {
        if ((name[0] >= TJS_N('a') && name[0] <= TJS_N('z') ||
             name[0] >= TJS_N('A') && name[0] <= TJS_N('Z')) &&
            name[1] == TJS_N(':'))
        {
            // Windows drive:path expression
            ttstr newname(TJS_N("file://./"));
            newname += name[0];
            newname += (name.c_str() + 2);
            name = newname;
            return;
        }
    }

    if (namelen >= 3)
    {
        if (name[0] == TJS_N('\\') && name[1] == TJS_N('\\') ||
            name[0] == TJS_N('/') && name[1] == TJS_N('/'))
        {
            // unc expression
            name = ttstr(TJS_N("file:")) + name;
            return;
        }
    }
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
static tTJSNI_MenuItem* sdl_current_menu = NULL;
static HWND sdl_hwnd = NULL;
struct MenuMapping
{
    int cmdId;
    tTJSNI_MenuItem* item;
};
static std::vector<MenuMapping> g_menuMap;

static std::wstring UTF8ToWide(const char* utf8)
{
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (len <= 0) return std::wstring();
    std::wstring ret(len - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &ret[0], len);
    return ret;
}

void BuildMenu(HMENU hMenu, tTJSNI_MenuItem* menuItem, int& idCounter)
{
    int count = menuItem->GetChildren().size();
    for (int i = 0; i < count; i++)
    {
        tTJSNI_MenuItem* subitem = static_cast<tTJSNI_MenuItem*>(menuItem->GetChildren().at(i));
        ttstr caption;
        subitem->GetCaption(caption);

        if (caption.IsEmpty() || caption == TJS_N("+"))
            continue;

        if (caption == TJS_N("-"))
        {
            AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
            continue;
        }
        std::wstring wcaption = UTF8ToWide(caption.c_str());
        if (!subitem->GetChildren().empty())
        {
            HMENU hSubMenu = CreatePopupMenu();
            BuildMenu(hSubMenu, subitem, idCounter);
            AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hSubMenu, wcaption.c_str());
        }
        else if (subitem->GetGroup() > 0 || subitem->GetRadio() || subitem->GetChecked())
        {
            UINT flags = MF_STRING;
            if (subitem->GetChecked())
                flags |= MF_CHECKED;
            int cmdId = ++idCounter;
            AppendMenuW(hMenu, flags, cmdId, wcaption.c_str());
            g_menuMap.push_back({cmdId, subitem});
        }
        else
        {
            int cmdId = ++idCounter;
            AppendMenuW(hMenu, MF_STRING, cmdId, wcaption.c_str());
            g_menuMap.push_back({cmdId, subitem});
        }
    }
}
static void ProcessMenuCommand(int cmdId)
{
    if (!sdl_current_menu)
        return;

    for (auto& entry : g_menuMap)
    {
        if (entry.cmdId == cmdId)
        {
            entry.item->OnClick();
            break;
        }
    }
}

void TVPInvokeMenu(int x, int y, void* _menu)
{
    if (_menu)
    {
        sdl_current_menu = static_cast<tTJSNI_MenuItem*>(_menu);
    }
    else
    {
        iTJSDispatch2* menuobj = TVPGetMenuDispatch(TVPGetActiveWindow());
        if (!menuobj)
            return;
        menuobj->NativeInstanceSupport(TJS_NIS_GETINSTANCE, tTJSNC_MenuItem::ClassID,
                                        (iTJSNativeInstance**)&sdl_current_menu);
        if (sdl_current_menu->GetChildren().empty())
            return;
    }
    if (!sdl_hwnd)
    {
        sdl_hwnd = GetActiveWindow();
        if (!sdl_hwnd)
            return;
    }
    HMENU hMenu = CreatePopupMenu();
    int idCounter = 0;
    g_menuMap.clear();
    BuildMenu(hMenu, sdl_current_menu, idCounter);
    int cmdId = TrackPopupMenu(hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD, x, y, 0,
                                sdl_hwnd,
                    NULL);
    DestroyMenu(hMenu);
    if (cmdId > 0)
    {
        ProcessMenuCommand(cmdId);
    }
}

