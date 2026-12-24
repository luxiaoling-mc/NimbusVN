//---------------------------------------------------------------------------
/*
        TJS2 Script Engine
        Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

     See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// "tTJS" script language API class implementation
//---------------------------------------------------------------------------

#pragma once

#include "tjsVariant.h"

#include <atomic>
#include <vector>
#include <deque>
#include <array>
#include <memory>
#include <mutex>

namespace TJS
{
//---------------------------------------------------------------------------
// TJS version
//---------------------------------------------------------------------------
extern const tjs_int TJSVersionMajor;
extern const tjs_int TJSVersionMinor;
extern const tjs_int TJSVersionRelease;
extern const tjs_int TJSVersionHex;

extern tjs_char TJSCompiledDate[];
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Console output callback interface
//---------------------------------------------------------------------------
class iTJSConsoleOutput
{
public:
    virtual void ExceptionPrint(const tjs_char* msg) = 0;
    virtual void Print(const tjs_char* msg) = 0;
};
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Object Hash Size Limit ( must be larger than or equal to 0 )
//---------------------------------------------------------------------------
extern tjs_int TJSObjectHashBitsLimit;

//---------------------------------------------------------------------------
// global options
//---------------------------------------------------------------------------
extern bool TJSEvalOperatorIsOnGlobal;
// Post-! operator (evaluate expression) is to be executed on "this" context
// since TJS2 2.4.1.
// Turn this switch true makes post-! operator running on global context,
// like TJS2 before 2.4.1.
extern bool TJSWarnOnNonGlobalEvalOperator;
// Output warning against non-local post-! operator.
// (For checking where the post-! operators are used)
extern bool TJSEnableDebugMode;
// Enable TJS2 Debugging support. Enabling this may make the
// program somewhat slower and using more memory.
// Do not use this mode unless you want to debug the program.
extern bool TJSWarnOnExecutionOnDeletingObject;
// Output warning against running code on context of
// deleting-in-progress object. This is available only the Debug mode is
// enabled.
extern bool TJSUnaryAsteriskIgnoresPropAccess;
// Unary '*' operator means accessing property object directly without
// normal property access, if this options is set true.
// This is replaced with '&' operator since TJS2 2.4.15. Turn true for
// gaining old compatibility.

//---------------------------------------------------------------------------
// tTJS class - "tTJS" TJS API Class
//---------------------------------------------------------------------------
class tTJSScriptBlock;
class tTJSPPMap;
class tTJSCustomObject;
class tTJSScriptCache;
class tTJS
{
    friend class tTJSScriptBlock;
public:
    tTJS();
    ~tTJS();

private:
    tTJSPPMap* PPValues;

    std::vector<tTJSScriptBlock*> ScriptBlocks;

    iTJSConsoleOutput* ConsoleOutput;

    tTJSCustomObject* Global;

    tTJSScriptCache* Cache;
    class tTJSVariantArrayStack* VariantArrayStack = nullptr;

public:
    iTJSDispatch2* GetGlobal();
    iTJSDispatch2* GetGlobalNoAddRef() const;

    tTJSVariantArrayStack* GetVariantArrayStack() { return VariantArrayStack; }

private:
    void AddScriptBlock(tTJSScriptBlock* block);
    void RemoveScriptBlock(tTJSScriptBlock* block);

public:
    void SetConsoleOutput(iTJSConsoleOutput* console);
    iTJSConsoleOutput* GetConsoleOutput() const { return ConsoleOutput; };
    void OutputToConsole(const tjs_char* msg) const;
    void OutputExceptionToConsole(const tjs_char* msg) const;
    void OutputToConsoleWithCentering(const tjs_char* msg, tjs_uint width) const;
    void OutputToConsoleSeparator(const tjs_char* text, tjs_uint count) const;

    void Dump(tjs_uint width = 80) const; // dumps all existing script block

    void ExecScript(const tjs_char* script,
                    tTJSVariant* result = NULL,
                    iTJSDispatch2* context = NULL,
                    const tjs_char* name = NULL,
                    tjs_int lineofs = 0);

    void ExecScript(const ttstr& script,
                    tTJSVariant* result = NULL,
                    iTJSDispatch2* context = NULL,
                    const ttstr* name = NULL,
                    tjs_int lineofs = 0);

    void EvalExpression(const tjs_char* expression,
                        tTJSVariant* result,
                        iTJSDispatch2* context = NULL,
                        const tjs_char* name = NULL,
                        tjs_int lineofs = 0);

    void EvalExpression(const ttstr& expression,
                        tTJSVariant* result,
                        iTJSDispatch2* context = NULL,
                        const ttstr* name = NULL,
                        tjs_int lineofs = 0);

    void SetPPValue(const tjs_char* name, const tjs_int32 value);
    tjs_int32 GetPPValue(const tjs_char* name);

    void DoGarbageCollection();

    // for Bytecode
    void LoadByteCode(const tjs_uint8* buff,
                      size_t len,
                      tTJSVariant* result = NULL,
                      iTJSDispatch2* context = NULL,
                      const tjs_char* name = NULL);

    bool LoadByteCode(class tTJSBinaryStream* stream,
                      tTJSVariant* result = NULL,
                      iTJSDispatch2* context = NULL,
                      const tjs_char* name = NULL);

    // for Binary Dictionay Array
    static bool LoadBinaryDictionayArray(class tTJSBinaryStream* stream, tTJSVariant* result);

    void CompileScript(const tjs_char* script,
                       class tTJSBinaryStream* output,
                       bool isresultneeded = false,
                       bool outputdebug = false,
                       bool isexpression = false,
                       const tjs_char* name = NULL,
                       tjs_int lineofs = 0);
};
//---------------------------------------------------------------------------

/*[*/
//---------------------------------------------------------------------------
// iTJSTextStream - used by Array.save/load Dictionaty.save/load
//---------------------------------------------------------------------------
class tTJSString;
class iTJSTextReadStream
{
public:
    virtual tjs_uint Read(tTJSString& targ, tjs_uint size) = 0;
    virtual void Destruct() = 0; // must delete itself
    virtual ~iTJSTextReadStream() {}
};
//---------------------------------------------------------------------------
class iTJSTextWriteStream
{
public:
    virtual void Write(const tTJSString& targ) = 0;
    virtual void Destruct() = 0; // must delete itself
    virtual ~iTJSTextWriteStream() {}
};
//---------------------------------------------------------------------------
extern iTJSTextReadStream* (*TJSCreateTextStreamForRead)(const tTJSString& name,
                                                         const tTJSString& modestr);
extern iTJSTextWriteStream* (*TJSCreateTextStreamForWrite)(const tTJSString& name,
                                                           const tTJSString& modestr);
extern class tTJSBinaryStream* (*TJSCreateBinaryStreamForRead)(const tTJSString& name,
                                                               const tTJSString& modestr);
extern class tTJSBinaryStream* (*TJSCreateBinaryStreamForWrite)(const tTJSString& name,
                                                                const tTJSString& modestr);
//---------------------------------------------------------------------------

/*]*/
/*[*/
//---------------------------------------------------------------------------
// tTJSBinaryStream constants
//---------------------------------------------------------------------------
#define TJS_BS_READ 0
#define TJS_BS_WRITE 1
#define TJS_BS_APPEND 2
#define TJS_BS_UPDATE 3

#define TJS_BS_DELETE_ON_CLOSE 0x10

#define TJS_BS_ACCESS_MASK 0x0f
#define TJS_BS_OPTION_MASK 0xf0

#define TJS_BS_SEEK_SET 0
#define TJS_BS_SEEK_CUR 1
#define TJS_BS_SEEK_END 2
//---------------------------------------------------------------------------

/*]*/

//---------------------------------------------------------------------------
// tTJSBinaryStream base stream class
//---------------------------------------------------------------------------
class tTJSBinaryStream
{
private:
public:
    //-- must implement
    virtual tjs_uint64 Seek(tjs_int64 offset, tjs_int whence) = 0;
    /* if error, position is not changed */

    //-- optionally to implement
    virtual tjs_uint Read(void* buffer, tjs_uint read_size) = 0;
    /* returns actually read size */

    virtual tjs_uint Write(const void* buffer, tjs_uint write_size) = 0;
    /* returns actually written size */

    virtual bool Flush() = 0;
    /* returns flush status */

    virtual void SetEndOfStorage();
    // the default behavior is raising a exception
    /* if error, raises exception */

    //-- should re-implement for higher performance
    virtual tjs_uint64 GetSize() = 0;

    virtual ~tTJSBinaryStream() { ; }

    tjs_uint64 GetPosition();

    void SetPosition(tjs_uint64 pos);

    void ReadBuffer(void* buffer, tjs_uint read_size);
    void WriteBuffer(const void* buffer, tjs_uint write_size);

    tjs_uint64 ReadI64LE(); // reads little-endian integers
    tjs_uint32 ReadI32LE();
    tjs_uint16 ReadI16LE();
    tjs_uint8 ReadI8LE();
};
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// tTJSObjectPool
//---------------------------------------------------------------------------
template<typename T>
class tTJSObjectPool
{
    static constexpr uint32_t NO_SLOT = 0xFFFFFFFFu;
    static constexpr uint32_t CHUNK_SHIFT = 12;
    static constexpr uint32_t CHUNK_SIZE = 1u << CHUNK_SHIFT; // 4096 槽位/块
    static constexpr uint32_t MAX_CHUNKS = 1024;              // 最多约 4M 个存活对象

    struct Slot
    {
        std::atomic<T*> obj{nullptr};
    };

    struct Chunk
    {
        std::unique_ptr<Slot[]> slots;
        std::unique_ptr<uint32_t[]> next;

        explicit Chunk(uint32_t count)
          : slots(new Slot[count]),
            next(new uint32_t[count])
        {
        }
    };

    // 分块存储地址稳定；空闲槽位用带 tag 的 Treiber 栈复用避免 ABA。
    // 热路径 register/unregister 各一次 CAS + 一次原子 store，无锁且不分配内存；
    // 仅 exit 时 clear/forEach 做整体清理。
    std::array<std::atomic<Chunk*>, MAX_CHUNKS> chunks{};
    std::atomic<uint32_t> slotCount{0};
    std::atomic<uint64_t> freeHead{static_cast<uint64_t>(NO_SLOT)};
    std::mutex growMutex;

    static uint64_t packHead(uint32_t tag, uint32_t idx)
    {
        return (static_cast<uint64_t>(tag) << 32) | idx;
    }

    Slot& slotAt(uint32_t idx)
    {
        return chunks[idx >> CHUNK_SHIFT].load(std::memory_order_acquire)
            ->slots[idx & (CHUNK_SIZE - 1)];
    }

    uint32_t nextOf(uint32_t idx) const
    {
        return chunks[idx >> CHUNK_SHIFT].load(std::memory_order_acquire)
            ->next[idx & (CHUNK_SIZE - 1)];
    }

    void setNext(uint32_t idx, uint32_t next)
    {
        chunks[idx >> CHUNK_SHIFT].load(std::memory_order_acquire)
            ->next[idx & (CHUNK_SIZE - 1)] = next;
    }

    uint32_t popFreeSlot()
    {
        uint64_t oldHead = freeHead.load(std::memory_order_acquire);
        while (true)
        {
            uint32_t idx = static_cast<uint32_t>(oldHead);
            if (idx == NO_SLOT)
                return NO_SLOT;
            uint32_t tag = static_cast<uint32_t>(oldHead >> 32);
            uint32_t next = nextOf(idx);
            uint64_t newHead = packHead(tag + 1, next);
            if (freeHead.compare_exchange_weak(oldHead, newHead, std::memory_order_acq_rel,
                                               std::memory_order_acquire))
                return idx;
        }
    }

    void pushFreeSlot(uint32_t idx)
    {
        uint64_t oldHead = freeHead.load(std::memory_order_acquire);
        while (true)
        {
            uint32_t tag = static_cast<uint32_t>(oldHead >> 32);
            setNext(idx, static_cast<uint32_t>(oldHead));
            uint64_t newHead = packHead(tag + 1, idx);
            if (freeHead.compare_exchange_weak(oldHead, newHead, std::memory_order_acq_rel,
                                               std::memory_order_acquire))
                return;
        }
    }

    uint32_t allocateSlot()
    {
        std::lock_guard<std::mutex> lock(growMutex);
        // 等待扩容期间可能已有其它线程归还槽位
        uint32_t idx = popFreeSlot();
        if (idx != NO_SLOT)
            return idx;

        uint32_t oldCount = slotCount.load(std::memory_order_acquire);
        uint32_t chunkIndex = oldCount >> CHUNK_SHIFT;
        if (chunkIndex >= MAX_CHUNKS)
            return NO_SLOT;
        Chunk* chunk = new Chunk(CHUNK_SIZE);
        chunks[chunkIndex].store(chunk, std::memory_order_release);
        uint32_t newCount = oldCount + CHUNK_SIZE;
        slotCount.store(newCount, std::memory_order_release);
        for (uint32_t i = oldCount; i < newCount; ++i)
        {
            pushFreeSlot(i);
        }
        return popFreeSlot();
    }

public:
    explicit tTJSObjectPool(size_t initialCapacity = 1024)
    {
        (void)initialCapacity;
        for (auto& chunk : chunks)
        {
            chunk.store(nullptr, std::memory_order_relaxed);
        }
    }

    ~tTJSObjectPool() { clear(); }

    size_t registerObject(T* obj)
    {
        if (!obj)
            return static_cast<size_t>(-1);

        uint32_t idx = popFreeSlot();
        if (idx == NO_SLOT)
            idx = allocateSlot();
        if (idx == NO_SLOT)
            return static_cast<size_t>(-1);
        slotAt(idx).obj.store(obj, std::memory_order_release);
        return idx;
    }

    void unregisterObject(size_t idx)
    {
        if (idx >= slotCount.load(std::memory_order_acquire))
            return;
        uint32_t uidx = static_cast<uint32_t>(idx);
        slotAt(uidx).obj.store(nullptr, std::memory_order_release);
        pushFreeSlot(uidx);
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(growMutex);
        uint32_t count = slotCount.load(std::memory_order_acquire);
        uint32_t usedChunks = (count + CHUNK_SIZE - 1) >> CHUNK_SHIFT;
        for (uint32_t i = 0; i < usedChunks; ++i)
        {
            delete chunks[i].load(std::memory_order_relaxed);
            chunks[i].store(nullptr, std::memory_order_relaxed);
        }
        slotCount.store(0, std::memory_order_release);
        freeHead.store(static_cast<uint64_t>(NO_SLOT), std::memory_order_release);
    }

    template<typename Func>
    void forEach(Func func)
    {
        uint32_t count = slotCount.load(std::memory_order_acquire);
        for (uint32_t i = 0; i < count; ++i)
        {
            T* obj = slotAt(i).obj.load(std::memory_order_acquire);
            if (obj)
                func(obj);
        }
    }
};
}; // namespace TJS
