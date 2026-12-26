#!/bin/bash
# Put dew's camera headers where kernel/build.sh picks them up (build/kernel/, never in git).
# Run tools/camtable_dew.py and tools/camrx.py first: the tables come from your own phone.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/kernel
sed 's/cam_jns_table/cam_jn1_table/g; s/CAM_JNS_OPS/CAM_JN1_OPS/g' build/loader/camjns.h > build/kernel/mtk_camera_jn1.h
cp build/loader/camrx.h build/kernel/mtk_camera_rx.h
cat > build/kernel/mtk_camera_dew.h <<'H'
/* dew: main camera S5KJNS */
#define CAM_DEW 1
#define CAM_SENSOR_ID 0x38ee
#define CAM_EXPOSURE0 0x1a01
#define CAM_FRAME0 0x1a0d
H
echo "wrote build/kernel/: mtk_camera_dew.h mtk_camera_jn1.h mtk_camera_rx.h"
