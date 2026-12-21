# recomparch_camera_test

Checks webcam body tracking (`runtime/motion`, batch 14) without a webcam; `main.cpp` lists what
it checks. It never opens a camera.

`person_arms_out_cc0.ppm`: a person standing with both arms out (seen from behind), 384x216, made
from the WordPress Photo Directory's photo 840696bde8
(https://wordpress.org/photos/photo/840696bde8/), released there under **CC0** (no rights
reserved). Scaled down and saved as a binary PPM so the test needs no image decoder.
