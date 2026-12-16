#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# neodrm's host tests: neodrm.c with the mock LDD, built with the host's cc. Usage: neosymbian/neodrm/test/run.sh
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
NEODRM=$(dirname "$HERE")
MESA=$(cd "$NEODRM/../.." && pwd)
OUT=${TMPDIR:-/tmp}/neodrm-test
mkdir -p "$OUT"
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -g -O1 -Wall -Wextra -Wno-unused-parameter -Werror \
	-fsanitize=address,undefined -I"$MESA/neosymbian/libdrm-stub/include" -I"$MESA/include/drm-uapi" \
	-iquote "$MESA/neosymbian/compat" -I"$NEODRM" \
	"$NEODRM/neodrm.c" "$HERE/neodrm_mock.c" "$HERE/neodrm_test.c" -o "$OUT/neodrm_test" -lpthread
"$OUT/neodrm_test"
