#!/bin/sh
# Compiles FSR 3's motion vector shaders to SPIR-V, into
# mkdd/src/fsr3/fsr3_motion_spirv.inc, which is committed: the runtime builds
# no shaders. fsr3_motion.comp fills the motion image (no motion where no draw
# of the scene is), fsr3_object_motion.vert and .frag draw the scene again
# with this frame's and last frame's matrices. Needs glslangValidator
# (GLSLANG_VALIDATOR names another), Python 3, and spirv-val where it's on the PATH.
# Run after changing a shader.
set -eu
unset CDPATH
here=$(cd "$(dirname "$0")" && pwd)
exec python3 -B "$here/fsr3_motion_spirv.py" "$@"
