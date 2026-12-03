/*
 * trace.h - Line based event/command trace.
 *
 * Format (one record per line, key=value pairs):
 *   T=<sim_us> CMD q=IO op=WRITE cid=7 nsid=1 slba=12 nlb=0 status=0x0000 lat_us=405
 *   T=<sim_us> EVT type=GC victim=12 valid=7 ec=31
 */
#ifndef SSD_TRACE_H
#define SSD_TRACE_H

#include <stdint.h>
#include <stdio.h>

#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
void trace_write(FILE *fp, uint64_t t_us, const char *kind,
                 const char *fmt, ...);

#endif
