#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# Whether `make test-run` may run what a build left behind, and if not, why.
#
#   tools/test-run-check.sh STAMP EXPECT_CC EXPECT_CXX WANT ARTIFACT...
#
# STAMP is the build's flag stamp. Besides the flags, its lines "cc: ..." and
# "c++: ..." name the compilers that built the tree, each as
# "NAME = <first line of --version> [<-dumpmachine>]".
#
# With WANT empty, the recorded identities must equal EXPECT_CC and EXPECT_CXX,
# which the Makefile passes as the compilers it would use itself. With WANT
# set (TEST_COMPILER=), both recorded identities must contain it instead: that
# is for running on a machine whose compiler is deliberately not the one that
# built the tree.
#
# Exit 0, after one line naming the compilers, when the stamp exists, every
# ARTIFACT exists and none is older than the stamp (an older one was built
# under other flags or another compiler and not rebuilt since), and the
# compilers are the expected ones. Otherwise say which of those failed, list
# what it concerns, and exit 1. It reads nothing else: it does not compare
# sources with binaries.
#
# RUN_TARGET and BUILD_TARGET (environment; test-run and test-build by
# default) name the pair the messages speak of, for test-asan-run's use.
#
# A script rather than a recipe so that `make check-test-run` can put it in
# front of a scratch stamp directly; a sub-make would inherit -n from a dry
# run and report every refusal as missing.

if [ $# -lt 5 ]; then
  printf 'usage: %s STAMP EXPECT_CC EXPECT_CXX WANT ARTIFACT...\n' "$0" >&2
  exit 2
fi
stamp=$1
expect_cc=$2
expect_cxx=$3
want=$4
shift 4

run=${RUN_TARGET:-test-run}
build=${BUILD_TARGET:-test-build}
red() { printf '\033[0;31m\n### %s: %s ###\033[0m\n' "$run" "$1" >&2; }

if [ ! -f "$stamp" ]; then
  red "nothing has been built in $(dirname "$(dirname "$stamp")")"
  printf 'Run make %s, with the same PREFIX and BUILD, first.\n' "$build" >&2
  exit 1
fi

missing=''
stale=''
n=0
for f in "$@"; do
  n=$((n + 1))
  if [ ! -f "$f" ]; then
    missing="$missing $f"
  elif [ "$stamp" -nt "$f" ]; then
    stale="$stale $f"
  fi
done
if [ -n "$missing" ]; then
  red 'not built'
  printf '  %s\n' $missing >&2
  printf '%s compiles nothing; run make %s first.\n' "$run" "$build" >&2
  exit 1
fi
if [ -n "$stale" ]; then
  red 'older than the last change of flags or compiler'
  printf '  %s\n' $stale >&2
  printf 'These were built under other flags or another compiler than %s\n' "$stamp" >&2
  printf 'records. Run make %s again.\n' "$build" >&2
  exit 1
fi

rcc=$(sed -n 's/^cc: //p' "$stamp")
rcxx=$(sed -n 's/^c++: //p' "$stamp")
if [ -n "$want" ]; then
  case "$rcc" in *"$want"*) ok_cc=1 ;; *) ok_cc=0 ;; esac
  case "$rcxx" in *"$want"*) ok_cxx=1 ;; *) ok_cxx=0 ;; esac
  expected="a compiler whose identity contains '$want'"
else
  if [ -n "$rcc" ] && [ "$rcc" = "$expect_cc" ]; then ok_cc=1; else ok_cc=0; fi
  if [ -n "$rcxx" ] && [ "$rcxx" = "$expect_cxx" ]; then ok_cxx=1; else ok_cxx=0; fi
  expected="this make's compilers, $expect_cc and $expect_cxx"
fi
if [ "$ok_cc" != 1 ] || [ "$ok_cxx" != 1 ]; then
  red 'built by another compiler'
  printf 'The tree was built by\n  cc:  %s\n  c++: %s\n' \
    "${rcc:-(not recorded)}" "${rcxx:-(not recorded)}" >&2
  printf 'and this run expects %s.\n' "$expected" >&2
  printf 'Name the compiler the build used with TEST_COMPILER=, or rebuild with make %s.\n' "$build" >&2
  exit 1
fi
printf '### %s: %s programs, built by %s and %s ###\n' "$run" "$n" "$rcc" "$rcxx"
