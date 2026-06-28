#ifndef FATSO_TRACE_H
#define FATSO_TRACE_H

#ifdef FATSO_TRACE
#include <proto/debug.h>
#define TRACE0(msg) KPrintF("fatso: " msg "\n")
#define TRACE1(fmt,a) KPrintF("fatso: " fmt "\n", (a))
#define TRACE2(fmt,a,b) KPrintF("fatso: " fmt "\n", (a), (b))
#define TRACE3(fmt,a,b,c) KPrintF("fatso: " fmt "\n", (a), (b), (c))
#else
#define TRACE0(msg) do { } while (0)
#define TRACE1(fmt,a) do { } while (0)
#define TRACE2(fmt,a,b) do { } while (0)
#define TRACE3(fmt,a,b,c) do { } while (0)
#endif

#endif
