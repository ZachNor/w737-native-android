# Wacom W9013 EMR S Pen Digitizer (2D1F:005D) on Samsung Galaxy Book2 (SM-W737PZ)
#
# Native Android 16 Stylus & Palm Rejection contract:
#   - device.internal = 1 + touch.deviceType = touchScreen + touch.orientationAware = 1
#     synchronizes with Vendor_06cb_Product_5810.idc so Android 16 UnwantedInteractionBlocker
#     performs native Palm Rejection during hover and palm contact without any user-space bridge.
#   - Preserves standard BTN_STYLUS -> BUTTON_STYLUS_PRIMARY (no forced eraser remap).
#   - Passes full 4096-level ABS_PRESSURE, ABS_DISTANCE (hover), ABS_TILT_X, and ABS_TILT_Y.

device.internal = 1
touch.deviceType = touchScreen
touch.orientationAware = 1
touch.pressure.calibration = physical
touch.distance.calibration = scaled
touch.distance.scale = 1
touch.tilt.calibration = physical
