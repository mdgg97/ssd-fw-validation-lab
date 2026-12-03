#include "trace.h"

#include <inttypes.h>
#include <stdarg.h>

void trace_write(FILE *fp, uint64_t t_us, const char *kind,
                 const char *fmt, ...)
{
    if (!fp)
        return;
    va_list ap;
    fprintf(fp, "T=%" PRIu64 " %s ", t_us, kind);
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fputc('\n', fp);
}
