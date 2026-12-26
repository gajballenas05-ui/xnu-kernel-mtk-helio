/*
 * dew: the first phone's receiver stage (mtkcam.h, cam_sys_probe) and nothing else of its probe: the CAM
 * domain on, SENINF and CAMSV read, everything off again. No sensor, supply or pin is touched.
 */
#ifndef MTKCAM_DEWSYS_H
#define MTKCAM_DEWSYS_H

#undef CAM_SYS
#define CAM_SYS 1
#define cam_probe cam_probe_first_phone
#include "mtkcam.h"
#undef cam_probe

static void cam_probe(void)
{
	cam_sys_probe();
	out("CAM probe done\n");
}

#endif
