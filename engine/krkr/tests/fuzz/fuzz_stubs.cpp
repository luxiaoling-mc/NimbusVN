// Host hooks needed by tjs2 in the standalone fuzz targets.
#include "tjsCommHead.h"
#include "Platform.h"

#include <cstdio>

void TVPConsoleLog(const tjs_char* format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    printf("\n");
    va_end(args);
}

