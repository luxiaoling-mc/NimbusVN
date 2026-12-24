#pragma once

#include "UtilStreams.h"

//---------------------------------------------------------------------------
// TJS 本地二进制流适配（实现位于 core/archive/TVPLocalFileStream.cpp）
//---------------------------------------------------------------------------
// 创建基于 nimbus::platform::File 的本地二进制流
tTJSBinaryStream* TVPCreateLocalFileStream(const ttstr& origname,
                                           const ttstr& localname,
                                           tjs_uint32 flag);
