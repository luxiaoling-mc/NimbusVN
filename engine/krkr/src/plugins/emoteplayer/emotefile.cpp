// krkr emoteplayer file adapter.
//
// PSB reading, the unified E-mote model, icon image decoding and physics live
// in the shared core (engine/common/emote). This file implements only the
// TJS-facing file handle: stream loading (MDF / seed / decrypt callback), the
// TJS root() tree, per-file runtime state (variable values, motion parameter
// caches, icon textures) and lazy texture upload for the render backend.
#include "emotefile.h"

#include "TVPStorage.h"
#include "UtilStreams.h"
#include "Platform.h"
#include "tjsArray.h"
#include "tjsDictionary.h"
#include "TVPCompositor.h"

#include "xp3filter.h"

#include <zlib.h>

#include <vector>

namespace emoteplayer
{

namespace
{
uint16_t read16(const std::vector<uint8_t>& b, size_t off)
{
    return uint16_t(b[off]) | uint16_t(uint16_t(b[off + 1]) << 8);
}
uint32_t read32(const std::vector<uint8_t>& b, size_t off)
{
    return uint32_t(b[off]) | (uint32_t(b[off + 1]) << 8) | (uint32_t(b[off + 2]) << 16) |
           (uint32_t(b[off + 3]) << 24);
}
void write32(std::vector<uint8_t>& b, size_t off, uint32_t v)
{
    if (off + 4 > b.size()) return;
    b[off] = uint8_t(v);
    b[off + 1] = uint8_t(v >> 8);
    b[off + 2] = uint8_t(v >> 16);
    b[off + 3] = uint8_t(v >> 24);
}

/// Mirror of PSB::PSBHeader field layout/heuristics used by the seed and
/// callback decryption steps before the shared parser takes over.
struct RawHeader
{
    uint16_t version = 0;
    uint16_t encrypt = 0;
    uint32_t offsetEncrypt = 0;
    uint32_t offsetNames = 0;
    uint32_t offsetStrings = 0;
    uint32_t offsetStringsData = 0;
    uint32_t offsetChunkOffsets = 0;
    uint32_t offsetChunkLengths = 0;
    uint32_t offsetChunkData = 0;
    uint32_t offsetEntries = 0;
    uint32_t checksum = 0;
    uint32_t offsetExtraChunkOffsets = 0;
    uint32_t offsetExtraChunkLengths = 0;
    uint32_t offsetExtraChunkData = 0;

    bool isEncrypted() const
    {
        return offsetEncrypt > 56 + 16 || offsetNames == 0 ||
               (version > 1 && offsetEncrypt != offsetNames && offsetEncrypt != 0);
    }
    uint32_t getHeaderLength() const
    {
        if (version < 3) return 40u;
        if (version > 3) return 56u;
        return 44u;
    }
};

bool parseRawHeader(const std::vector<uint8_t>& b, RawHeader& h)
{
    h = RawHeader{};
    if (b.size() < 16) return false;
    h.version = read16(b, 4);
    h.encrypt = read16(b, 6);
    h.offsetEncrypt = read32(b, 8);
    h.offsetNames = read32(b, 12);
    if (h.offsetNames < b.size())
    {
        if (b.size() < 40) return false;
        h.offsetStrings = read32(b, 16);
        h.offsetStringsData = read32(b, 20);
        h.offsetChunkOffsets = read32(b, 24);
        h.offsetChunkLengths = read32(b, 28);
        h.offsetChunkData = read32(b, 32);
        h.offsetEntries = read32(b, 36);
        if (h.version > 2)
        {
            if (b.size() < 44) return false;
            h.checksum = read32(b, 40);
        }
        if (h.version > 3)
        {
            if (b.size() < 56) return false;
            h.offsetExtraChunkOffsets = read32(b, 44);
            h.offsetExtraChunkLengths = read32(b, 48);
            h.offsetExtraChunkData = read32(b, 52);
        }
    }
    return true;
}

/// Convert the shared PSB tree into the TJS structure returned by root().
tTJSVariant psbValueToVariant(const nimbus::emote::PsbReader& r, uint32_t off)
{
    using nimbus::emote::Kind;
    const Kind kind = r.kind_at(off);
    switch (kind)
    {
        case Kind::Null:
        case Kind::None:
            return tTJSVariant();
        case Kind::False:
            return tTJSVariant(false);
        case Kind::True:
            return tTJSVariant(true);
        default:
            break;
    }
    if (kind >= Kind::NumberN0 && kind <= Kind::NumberN8)
    {
        int64_t v = 0;
        r.read_int(off, &v);
        const int width = int(kind) - int(Kind::NumberN0);
        if (width <= 4) return tTJSVariant(static_cast<tjs_int32>(v));
        return tTJSVariant(static_cast<tjs_int64>(v));
    }
    if (kind == Kind::Float0) return tTJSVariant(0.0f);
    if (kind == Kind::Float || kind == Kind::Double)
    {
        double d = 0;
        r.read_double(off, &d);
        return tTJSVariant(static_cast<tjs_real>(d));
    }
    if (kind >= Kind::ArrayN1 && kind <= Kind::ArrayN8)
    {
        std::vector<uint32_t> values;
        iTJSDispatch2* array = TJSCreateArrayObject();
        if (r.array_values(off, &values))
            for (uint32_t v : values)
            {
                tTJSVariant tmp(static_cast<tjs_int32>(v));
                tTJSVariant* args[] = {&tmp};
                static tjs_uint addHint = 0;
                array->FuncCall(0, TJS_N("add"), &addHint, nullptr, 1, args, array);
            }
        tTJSVariant result(array, array);
        array->Release();
        return result;
    }
    if (kind >= Kind::StringN1 && kind <= Kind::StringN4)
    {
        auto s = r.read_string(off);
        return s ? tTJSVariant(ttstr(s->c_str())) : tTJSVariant("");
    }
    if ((kind >= Kind::ResourceN1 && kind <= Kind::ResourceN4) ||
        (kind >= Kind::ExtraChunkN1 && kind <= Kind::ExtraChunkN4))
        return tTJSVariant();
    if (kind == Kind::List)
    {
        std::vector<uint32_t> items;
        iTJSDispatch2* array = TJSCreateArrayObject();
        if (r.list_items(off, &items))
            for (uint32_t item : items)
            {
                tTJSVariant obj = psbValueToVariant(r, item);
                tTJSVariant* args[] = {&obj};
                static tjs_uint addHint = 0;
                array->FuncCall(0, TJS_N("add"), &addHint, nullptr, 1, args, array);
            }
        tTJSVariant result(array, array);
        array->Release();
        return result;
    }
    if (kind == Kind::Objects)
    {
        std::vector<std::string> keys;
        std::vector<uint32_t> values;
        iTJSDispatch2* dsp = TJSCreateDictionaryObject();
        if (r.object_entries(off, &keys, &values))
            for (size_t i = 0; i < keys.size(); ++i)
            {
                ttstr keyName(keys[i].c_str());
                tTJSVariant obj = psbValueToVariant(r, values[i]);
                dsp->PropSet(TJS_MEMBERENSURE, keyName.c_str(), nullptr, &obj, dsp);
            }
        tTJSVariant result(dsp, dsp);
        dsp->Release();
        return result;
    }
    return tTJSVariant();
}

bool isMdfSignature(const std::vector<uint8_t>& b)
{
    if (b.size() < 4) return false;
    auto lower = [](uint8_t c) { return (c >= 'a' && c <= 'z') ? uint8_t(c - 32) : c; };
    return lower(b[0]) == 'M' && lower(b[1]) == 'D' && lower(b[2]) == 'F';
}
} // namespace

#pragma region Runtime icon textures

void emotefile::clearIconCache()
{
    if (!_iconCache.empty())
    {
        krkr::iTVPRenderBackend* renderer = krkr::TVPGetRenderBackend();
        if (renderer)
            for (auto& entry : _iconCache)
                if (entry.second.texture != nullptr)
                    renderer->DestroyTexture(entry.second.texture);
        _iconCache.clear();
    }
}

#pragma endregion

namespace
{
std::map<const EmoteFile*, emotefile*>& fileHandles()
{
    static std::map<const EmoteFile*, emotefile*> handles;
    return handles;
}
} // namespace

emotefile::emotefile()
{
    fileHandles()[&_model] = this;
}

emotefile::~emotefile()
{
    clearIconCache();
    fileHandles().erase(&_model);
}

emotefile* findEmoteFileHandle(const EmoteFile* model)
{
    const auto it = fileHandles().find(model);
    return it == fileHandles().end() ? nullptr : it->second;
}

void emotefile::setSeed(tjs_int seed)
{
    _seed = seed;
}

void emotefile::setFun(tTJSVariantClosure decryptClo)
{
    _decryptClo = decryptClo;
}

bool emotefile::load(const ttstr& filePath)
{
    clearIconCache();
    _modelLoaded = false;

    tTJSBinaryStream* stream = TVPCreateStream(filePath);
    if (!stream)
        return false;
    const size_t readSize = stream->GetSize();
    if (readSize < 9)
    {
        delete stream;
        return false;
    }
    std::vector<uint8_t> raw(readSize);
    stream->SetPosition(0);
    stream->ReadBuffer(raw.data(), readSize);
    delete stream;

    // Decompress MDF (lzfs:// storages are resolved inside TVPCreateStream).
    if (isMdfSignature(raw) && raw.size() >= 8)
    {
        const uint32_t uncompressedSize = read32(raw, 4);
        std::vector<uint8_t> out(uncompressedSize);
        uLongf destLen = uncompressedSize;
        if (uncompress(out.data(), &destLen, raw.data() + 8, uLong(raw.size() - 8)) != Z_OK)
            return false;
        out.resize(destLen);
        raw.swap(out);
    }

    RawHeader hdr;
    if (!parseRawHeader(raw, hdr))
        return false;

    if (_seed > 0)
    {
        nimbus::emote::PsbCipher cipher;
        cipher.init(static_cast<uint32_t>(_seed));

        // Same condition as the original loader.
        if (hdr.isEncrypted() && hdr.getHeaderLength() > raw.size())
        {
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetEncrypt), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetNames), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetStrings), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetStringsData), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetChunkOffsets), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetChunkLengths), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetChunkData), 4);
            cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetEntries), 4);
            if (hdr.version > 2)
                cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.checksum), 4);
            if (hdr.version > 3)
            {
                cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetExtraChunkOffsets), 4);
                cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetExtraChunkLengths), 4);
                cipher.xor_bytes(reinterpret_cast<uint8_t*>(&hdr.offsetExtraChunkData), 4);
            }
            write32(raw, 8, hdr.offsetEncrypt);
            write32(raw, 12, hdr.offsetNames);
            write32(raw, 16, hdr.offsetStrings);
            write32(raw, 20, hdr.offsetStringsData);
            write32(raw, 24, hdr.offsetChunkOffsets);
            write32(raw, 28, hdr.offsetChunkLengths);
            write32(raw, 32, hdr.offsetChunkData);
            write32(raw, 36, hdr.offsetEntries);
            if (hdr.version > 2) write32(raw, 40, hdr.checksum);
            if (hdr.version > 3)
            {
                write32(raw, 44, hdr.offsetExtraChunkOffsets);
                write32(raw, 48, hdr.offsetExtraChunkLengths);
                write32(raw, 52, hdr.offsetExtraChunkData);
            }
        }

        if (hdr.version == 2)
        {
            const uint32_t begin = hdr.offsetEncrypt;
            const uint32_t end = hdr.offsetChunkOffsets;
            if (begin <= end && end <= raw.size())
                cipher.xor_bytes(raw.data() + begin, end - begin);
        }
    }

    if (_decryptClo.Object != NULL)
    {
        CBinaryAccessor* cba = new CBinaryAccessor(raw.data(), static_cast<unsigned int>(raw.size()));
        tTJSVariant buff(cba);
        cba->Release();
        tTJSVariant bufferLen(static_cast<tjs_int>(raw.size()));
        tTJSVariant* vars[] = {&buff, &bufferLen};
        _decryptClo.FuncCall(0, NULL, NULL, NULL, 2, vars, NULL);
        if (!parseRawHeader(raw, hdr))
            return false;
    }

    if (hdr.isEncrypted() && hdr.getHeaderLength() > raw.size())
    {
        TVPConsoleLog("psb file is encrypted");
        return false;
    }

    // The adapter already applied its own decryption steps; the shared reader
    // must treat the buffer as plain data.
    if (raw.size() >= 8)
        raw[6] &= uint8_t(~1u);

    // krkr never validated the header checksum, and encrypted v4 retail files
    // leave the extra-chunk header words undecrypted; keep that behaviour.
    std::string err;
    if (!_model.load(raw.data(), raw.size(), &err, /*verify_header_checksum=*/false))
    {
        TVPConsoleLog("emote load failed: %s", err.c_str());
        return false;
    }
    _modelLoaded = true;
    return true;
}

tTJSVariant emotefile::root()
{
    if (!_modelLoaded)
        return tTJSVariant();
    return psbValueToVariant(_model.psb(), _model.psb().root_offset());
}

void* emotefile::ensureIconTexture(const EmoteSource& source, const EmoteIcon& icon)
{
    IconCacheEntry& entry = _iconCache[&icon];
    if (entry.source == nullptr)
        entry.source = &source;
    if (entry.attempted)
        return entry.texture;
    entry.attempted = true;

    std::vector<uint8_t> rgba;
    if (!_model.decode_icon_rgba(source, icon, &rgba))
        return nullptr;
    krkr::iTVPRenderBackend* renderer = krkr::TVPGetRenderBackend();
    if (renderer == nullptr)
        return nullptr;
    const int w = static_cast<int>(icon.width);
    const int h = static_cast<int>(icon.height);
    void* texture = renderer->CreateTexture(w, h);
    if (texture != nullptr)
        renderer->UpdateTexture(texture, rgba.data(), w, h, w * 4);
    entry.texture = texture;
    return entry.texture;
}

} // namespace emoteplayer
