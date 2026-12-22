#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# On 32-bit x86 the library must be compiled with -msse2 -mfpmath=sse, or the
# x87 stack rounds twice and results differ from every other target. This checks
# that the Makefile takes that from the compiler's target:
#
#   control   the compiler as it is: the flags are there exactly if it builds
#             32-bit x86
#   32-bit    the same compiler with -m32, in CC and in EXTRA_CFLAGS: they are there
#   planted   Makefiles that ask `uname -m`, or the compiler's -dumpmachine (which
#             does not report -m32), must print no flags for that compiler
#
# Nothing is compiled, so a compiler without the 32-bit libraries will do.
# Environment: CC, EXTRA_CFLAGS, MAKE (`make check-arch-flags` sets them).

set -u
cd "$(dirname "$0")/.." || exit 1
CC="${CC:-cc}"
EXTRA_CFLAGS="${EXTRA_CFLAGS:-}"
MAKE="${MAKE:-make}"
want='-msse2 -mfpmath=sse'
planted="$(mktemp)" || exit 1
trap 'rm -f "$planted"' EXIT INT TERM

fail() { printf 'check-arch-flags: FAIL: %s\n' "$*" >&2; exit 1; }
flags() { # makefile, then variables
  makefile="$1"; shift
  $MAKE -s --no-print-directory -f "$makefile" "$@" print-arch-fp-flags 2>/dev/null
}
is_i386() { "$@" -dM -E -x c /dev/null 2>/dev/null | grep -w __i386__ >/dev/null; }
expect() { # what, wanted flags, makefile, then variables
  what="$1"; wanted="$2"; shift 2
  got="$(flags "$@")" || fail "$what: the Makefile does not print its flags"
  [ "$got" = "$wanted" ] || fail "$what: the flags are '$got', expected '$wanted'"
}
plant() { # the assignment that replaces the Makefile's
  awk -v line="$1" '/^ARCH_FP_FLAGS := /{print line; next} {print}' Makefile > "$planted"
  cmp -s Makefile "$planted" && fail "the plant changed nothing"
}

# $CC and $EXTRA_CFLAGS may hold several words.
# shellcheck disable=SC2086
if is_i386 $CC $EXTRA_CFLAGS; then expected="$want"; else expected=; fi
expect "CC='$CC' EXTRA_CFLAGS='$EXTRA_CFLAGS'" "$expected" Makefile CC="$CC" EXTRA_CFLAGS="$EXTRA_CFLAGS"

# shellcheck disable=SC2086
if ! is_i386 $CC -m32; then
  printf 'check-arch-flags: ok; the 32-bit checks were NOT RUN: %s has no -m32 for x86\n' "$CC"
  exit 0
fi
expect "CC='$CC -m32'" "$want" Makefile CC="$CC -m32" EXTRA_CFLAGS=
expect "EXTRA_CFLAGS=-m32" "$want" Makefile CC="$CC" EXTRA_CFLAGS=-m32

not_run=
case "$(uname -m)" in
  i?86) not_run="$not_run uname" ;;
  *)
    plant 'ARCH_FP_FLAGS := $(if $(filter i386 i486 i586 i686,$(shell uname -m)),-msse2 -mfpmath=sse)'
    expect "the planted uname test" "" "$planted" CC="$CC -m32" EXTRA_CFLAGS= ;;
esac
# shellcheck disable=SC2086
case "$($CC -m32 -dumpmachine 2>/dev/null)" in
  i?86-*) not_run="$not_run -dumpmachine" ;;
  *)
    plant 'ARCH_FP_FLAGS := $(if $(filter i386-% i486-% i586-% i686-%,$(shell $(CC) -dumpmachine)),-msse2 -mfpmath=sse)'
    expect "the planted -dumpmachine test" "" "$planted" CC="$CC -m32" EXTRA_CFLAGS= ;;
esac
[ -z "$not_run" ] || printf 'check-arch-flags: plants NOT RUN here, where they give the right answer:%s\n' "$not_run"
printf 'check-arch-flags: the SSE flags follow the compiler, with and without -m32\n'
