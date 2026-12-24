//---------------------------------------------------------------------------
// TJS 本地二进制流适配：nimbus::platform::File -> tTJSBinaryStream。
// 无平台差异，放在 core/archive 与其它 TJS 流实现一起。
//---------------------------------------------------------------------------
#include "tjsCommHead.h"

#include "TVPLocalFileStream.h"

#include "TVPMsg.h"
#include "Random.h"
#include "platform/PlatformFile.h"
#include "platform/PlatformInfo.h"

namespace np = nimbus::platform;

//---------------------------------------------------------------------------
// tTVPLocalFileStream — defined internally, header only exposes factory
//---------------------------------------------------------------------------
class tTVPLocalFileStream : public tTJSBinaryStream
{
private:
    np::File Handle;
    tTVPMemoryStream* MemBuffer = nullptr;
    ttstr FileName;

public:
    tTVPLocalFileStream(const ttstr& origname, const ttstr& localname, tjs_uint32 flag);
    ~tTVPLocalFileStream();

    tjs_uint64 Seek(tjs_int64 offset, tjs_int whence);
    tjs_uint Read(void* buffer, tjs_uint read_size);
    tjs_uint Write(const void* buffer, tjs_uint write_size);
    bool Flush();
    void SetEndOfStorage();
    tjs_uint64 GetSize();
    const std::string GetFileName() { return FileName.AsStdString(); }
};

tTJSBinaryStream* TVPCreateLocalFileStream(const ttstr& origname,
                                           const ttstr& localname,
                                           tjs_uint32 flag)
{
    return new tTVPLocalFileStream(origname, localname, flag);
}

//---------------------------------------------------------------------------
// tTVPLocalFileStream implementation
//---------------------------------------------------------------------------
tTVPLocalFileStream::tTVPLocalFileStream(const ttstr& origname,
                                         const ttstr& localname,
                                         tjs_uint32 flag)
  : FileName(localname)
{
    const std::string path = localname.AsStdString();
    tjs_uint32 access = flag & TJS_BS_ACCESS_MASK;
    if (access == TJS_BS_WRITE)
    {
        if (!np::is_file(path))
        {
            const std::string dirpath = np::parent_path(path);
            if (!dirpath.empty() && dirpath != "/" && !np::is_dir(dirpath) &&
                !np::create_directories(dirpath))
            {
                TVPThrowExceptionMessage(TVPCannotOpenStorage, origname);
            }
        }
    }

    const char* mode = nullptr;
    switch (access)
    {
        case TJS_BS_READ:
            mode = "rb";
            break;
        case TJS_BS_WRITE:
            mode = "wb+";
            break;
        case TJS_BS_APPEND:
            mode = "ab+";
            break;
        case TJS_BS_UPDATE:
            mode = "rb+";
            break;
    }

    Handle = np::File::open(path, mode);

    if (!Handle)
    {
        if (access == TJS_BS_APPEND || access == TJS_BS_UPDATE)
        {
            np::File existing = np::File::open_read(path);
            if (existing)
            {
                const int64_t size = existing.size();
                if (size > 0 && size < 4 * 1024 * 1024)
                {
                    MemBuffer = new tTVPMemoryStream();
                    MemBuffer->SetSize(static_cast<tjs_uint64>(size));
                    if (!existing.read_exact(MemBuffer->GetInternalBuffer(),
                                             static_cast<size_t>(size)))
                    {
                        delete MemBuffer;
                        MemBuffer = nullptr;
                    }
                }
            }
            if (!MemBuffer)
                TVPThrowExceptionMessage(TVPCannotOpenStorage, origname);
        }
    }

    // push current tick as an environment noise
    uint64_t tick = nimbus::platform::rough_tick_count_ms();
    TVPPushEnvironNoise(&tick, sizeof(tick));
}
//---------------------------------------------------------------------------
tTVPLocalFileStream::~tTVPLocalFileStream()
{
    if (MemBuffer)
    {
        if (!np::write_file(FileName.AsStdString(), MemBuffer->GetInternalBuffer(),
                            MemBuffer->GetSize()))
        {
            delete MemBuffer;
            MemBuffer = nullptr;
            Handle.close();
            ttstr filename(FileName);
            TVPThrowExceptionMessage(TJS_N("File Writing Error: %1"), filename);
        }
        delete MemBuffer;
        MemBuffer = nullptr;
    }
    Handle.close();

    // push current tick as an environment noise
    // (timing information from file accesses may be good noises)
    uint64_t tick = nimbus::platform::rough_tick_count_ms();
    TVPPushEnvironNoise(&tick, sizeof(tick));
}
//---------------------------------------------------------------------------
tjs_uint64 tTVPLocalFileStream::Seek(tjs_int64 offset, tjs_int whence)
{
    if (MemBuffer)
    {
        return MemBuffer->Seek(offset, whence);
    }
    np::File::Whence seek_whence;
    switch (whence)
    {
        case SEEK_SET:
            seek_whence = np::File::Whence::Set;
            break;
        case SEEK_CUR:
            seek_whence = np::File::Whence::Cur;
            break;
        case SEEK_END:
            seek_whence = np::File::Whence::End;
            break;
        default:
            seek_whence = np::File::Whence::Set;
            break;
    }
    const int64_t pos = Handle.seek(offset, seek_whence);
    return pos < 0 ? 0 : static_cast<tjs_uint64>(pos);
}
//---------------------------------------------------------------------------
tjs_uint tTVPLocalFileStream::Read(void* buffer, tjs_uint read_size)
{
    if (MemBuffer)
    {
        return MemBuffer->Read(buffer, read_size);
    }
    return static_cast<tjs_uint>(Handle.read(buffer, read_size));
}
//---------------------------------------------------------------------------
tjs_uint tTVPLocalFileStream::Write(const void* buffer, tjs_uint write_size)
{
    if (MemBuffer)
    {
        return MemBuffer->Write(buffer, write_size);
    }
    return Handle.write(buffer, write_size) ? write_size : 0;
}
//---------------------------------------------------------------------------
bool tTVPLocalFileStream::Flush()
{
    if (MemBuffer)
    {
        return MemBuffer->Flush();
    }
    return Handle.flush();
}
//---------------------------------------------------------------------------
void tTVPLocalFileStream::SetEndOfStorage()
{
    if (MemBuffer)
    {
        return MemBuffer->SetEndOfStorage();
    }
    Handle.seek(0, np::File::Whence::End);
}
//---------------------------------------------------------------------------
tjs_uint64 tTVPLocalFileStream::GetSize()
{
    if (MemBuffer)
    {
        return MemBuffer->GetSize();
    }
    const int64_t size = Handle.size();
    return size > 0 ? static_cast<tjs_uint64>(size) : 0;
}
//---------------------------------------------------------------------------
