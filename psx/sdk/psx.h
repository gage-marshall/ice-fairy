/*
 * The PSX-PIO SDK: everything a program needs, in one include. docs/sdk.md has the tour.
 *
 *   gpu.h  320x240 double-buffered drawing, pipelined lists, ordering tables, primitives, text
 *   gte.h  3D: matrices, lights, batch project and light
 *   spu.h  sound: ADPCM samples, voices, reverb
 *   pad.h  controller and memory card
 *   cd.h   CD-ROM reads, ISO 9660 lookup, XA streaming
 *   sys.h  printf (to the host under the monitor), timing
 *   host.h files on the host computer, while it serves them (a development harness)
 */
#include "gpu.h"
#include "gte.h"
#include "spu.h"
#include "pad.h"
#include "cd.h"
#include "sys.h"
#include "host.h"
