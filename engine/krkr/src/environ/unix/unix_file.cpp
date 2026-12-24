#include "tjsCommHead.h"
#include "Platform.h"
#include "PlatformFile.h"
#include "platform/PlatformFile.h"

#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/time.h>
#include <sys/stat.h>

#include "TVPMsg.h"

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
    // do nothing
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

static int _utf8_strcasecmp(const char* a, const char* b)
{
    for (; *a && *b; ++a, ++b)
    {
        int ca = *a, cb = *b;
        if ('A' <= ca && ca <= 'Z')
            ca += 'a' - 'A';
        if ('A' <= cb && cb <= 'Z')
            cb += 'a' - 'A';
        int ret = ca - cb;
        if (ret)
            return ret;
    }
    return *a - *b;
}

//---------------------------------------------------------------------------
void tTVPFileMedia::GetLocallyAccessibleName(ttstr& name)
{
    ttstr newname;

    const tjs_char* ptr = name.c_str();

    if (!TJS_strncmp(ptr, TJS_N("./"), 2))
    {
        ptr += 2; // skip "./"
        newname.Clear();
    }

    while (*ptr)
    {
        const tjs_char* ptr_end = ptr;
        while (*ptr_end && *ptr_end != TJS_N('/'))
            ++ptr_end;
        if (ptr_end == ptr)
            break;
        const tjs_char* ptr_cur = ptr;
        ttstr walker(ptr, ptr_end - ptr);
        while (*ptr_end && *ptr_end == TJS_N('/'))
            ++ptr_end;
        ptr = ptr_end;

        DIR* dirp;
        struct dirent* direntp;
        newname += "/";
        if ((dirp = opendir(newname.c_str())))
        {
            bool found = false;
            while ((direntp = readdir(dirp)) != NULL)
            {
                if (!_utf8_strcasecmp(walker.c_str(), direntp->d_name))
                {
                    newname += direntp->d_name;
                    found = true;
                    break;
                }
            }
            closedir(dirp);
            if (!found)
            {
                newname += ptr_cur;
                break;
            }
        }
        else
        {
            newname += ptr_cur;
            break;
        }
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
void TVPPreNormalizeStorageName(ttstr& name)
{
    // if the name is an OS's native expression, change it according
    // with the TVP storage system naming rule.
    tjs_int namelen = name.GetLen();
    if (namelen == 0)
        return;
    if (namelen >= 1)
    {
        if (name[0] == TJS_N('/'))
        {
            name = ttstr(TJS_N("file://.")) + name;
            return;
        }
    }
}

