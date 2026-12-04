#!/bin/sh
# SPDX-License-Identifier: MIT
# Build the optional native DSP kernels used by tdaw-random.
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CC="${CC:-cc}"
"$CC" -O3 -fPIC -shared -o "$DIR/dsp_kernel.so" "$DIR/dsp_kernel.c" -lm
echo "built $DIR/dsp_kernel.so"
