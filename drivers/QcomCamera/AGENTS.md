# QcomCamera

SM8475 camera driver and user-space camera stack (`userland/camera`,
`userland/camera-extension`). Follow the liuqin mainline camera references for register and
clock facts; the SM8550/SM8750 camera drivers have different CAMCC bases, CSID/TFE blocks and
sensor rails and must not be copied blindly.

Keep the whole path gated by boot argument `cam=1` until the owner has verified it on the tablet.
Power the sensor down and restore pins on every path. Update `README.md`,
`scripts/check-liuqin.py` and `porting.toml` when behavior or hardware constants change.

Stages follow the OnePlus Pad 2 Pro camera port: hardware probe and survey first, then
CSIPHY3/CSID0/IFE0 RAW10 capture, then the user-space ISP and the CoreMediaIO camera extension.
The code currently implements the probe, capture/ABI 2 and the user-space stack (rear S5KJN1
only, 180-degree rotation, neutral CCM, no lens shading, no autofocus). Keep each stage off the
tablet until the previous one has been checked there: read `[cam]` in `kern.unixnu_disp_diag`
first, then try `liuqin-camera --probe` and capture.
