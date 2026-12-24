SUITE := ghoti.io
PROJECT := image

BUILD ?= release
# The version of this library. MINOR_VERSION carries the minor and the patch as
# one dotted string; the two are split out below for the places that need three
# separate integers.
MAJOR_VERSION := 0
MINOR_VERSION := 0.0
VERSION_MINOR_ONLY := $(word 1,$(subst ., ,$(MINOR_VERSION)))
VERSION_PATCH_ONLY := $(or $(word 2,$(subst ., ,$(MINOR_VERSION))),0)
# Substituted into the .pc file; an empty Version: field makes every
# pkg-config version constraint fail.
VERSION := $(MAJOR_VERSION).$(MINOR_VERSION)

# Names this build everywhere: the .pc file, the install directory, the soname
# and the symbol token. It defaults to the major version, so an ordinary build
# of 1.x is "-1" and two majors cannot be loaded into one process by mistake.
# Override it for a build that wants its own identity:  make BRANCH=-dev
BRANCH ?= -$(MAJOR_VERSION)

# What the library reports as its version. The branch is appended only when it
# is not the default, so an ordinary build says "1.2.3" and an overridden one
# says "1.2.3-dev". Computed before BUILD=debug rewrites BRANCH below.
ifeq ($(BRANCH),-$(MAJOR_VERSION))
VERSION_STRING := $(VERSION)
else
VERSION_STRING := $(VERSION)$(BRANCH)
endif

# If BUILD is debug, append -debug.
#
# "override" because BRANCH may have come from the command line, and a
# command-line variable otherwise wins over a plain assignment here: without it
# `make BRANCH=-dev BUILD=debug` produced a debug build carrying the release
# token, whose symbols collide with the release build's.
ifeq ($(BUILD),debug)
    override BRANCH := $(BRANCH)-debug
    override VERSION_STRING := $(VERSION_STRING)-debug
endif

BASE_NAME := lib$(SUITE)-$(PROJECT)$(BRANCH).so
# The symbol namespace token, from BRANCH, so that the token inside every
# exported symbol is the same one that names the .pc file, the install directory
# and the shared library.
LIBVER_SYMBOL := $(shell echo "ghotiio_$(PROJECT)$(BRANCH)" | sed 's/[.-]/_/g')

BASE_NAME_PREFIX := lib$(SUITE)-$(PROJECT)$(BRANCH)
SO_NAME := $(BASE_NAME).$(MAJOR_VERSION)
STATIC_TARGET := $(BASE_NAME_PREFIX).a
ENV_VARS :=

# PC_INSTALL_PATH names where this project's own .pc file is installed.
# PKG_CONFIG_PATH is the environment's and is never assigned here: make exports
# an inherited variable with whatever value the makefile last gave it, so
# overwriting it handed every sub-make a different PKG_CONFIG_PATH from the
# parent's. The sub-make then derived different flags, found the flag stamp
# changed, and rebuilt everything - which check-rebuild reports as a settled
# tree that will not settle. It showed first under MSYS2, whose login shell
# exports PKG_CONFIG_PATH, and happens on Linux whenever the exported value is
# not exactly the install location. cutil made the same change.
PKG_CONFIG_PATH_ENV := $(PKG_CONFIG_PATH)

# `override` on each of those: BUILD may arrive on the command line, and a
# command-line variable beats a plain makefile assignment, so without it
# `make BUILD=debug` skips the rewrite and builds into ./build/debug --
# outside the platform tree, and a different tree from the one plain `make`
# uses. The platform segment exists to keep linux/mac/win builds apart.

# Detect OS
UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S), Linux)
	OS_NAME := Linux
	LIB_EXTENSION := so
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-soname,$(SO_NAME)
	TARGET := $(SO_NAME).$(MINOR_VERSION)
	EXE_EXTENSION :=
	# Additional Linux-specific variables
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := linux/$(BUILD)

else ifeq ($(UNAME_S), Darwin)
	OS_NAME := Mac
	LIB_EXTENSION := dylib
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-install_name,$(BASE_NAME_PREFIX).dylib
	TARGET := $(BASE_NAME_PREFIX).dylib
	EXE_EXTENSION :=
	# Additional macOS-specific variables
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := mac/$(BUILD)

else ifeq ($(findstring MINGW32_NT,$(UNAME_S)),MINGW32_NT)  # 32-bit Windows
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	# Additional Windows-specific variables
	# This is the path to the pkg-config files on MSYS2
	PC_INSTALL_PATH := /mingw32/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw32/include
	LIB_INSTALL_PATH := /mingw32/lib
	BIN_INSTALL_PATH := /mingw32/bin
	# Windows paths for .pc so gcc invoked by mingw can resolve -I/-L (cygpath for MSYS2)
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win32/$(BUILD)

else ifeq ($(findstring MINGW64_NT,$(UNAME_S)),MINGW64_NT)  # 64-bit Windows
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	# Additional Windows-specific variables
	# This is the path to the pkg-config files on MSYS2
	PC_INSTALL_PATH := /mingw64/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw64/include
	LIB_INSTALL_PATH := /mingw64/lib
	BIN_INSTALL_PATH := /mingw64/bin
	# Windows paths for .pc so gcc invoked by mingw can resolve -I/-L (cygpath for MSYS2)
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win64/$(BUILD)

else
    $(error Unsupported OS: $(UNAME_S))

endif

# ---------------------------------------------------------------------------
# Installation prefix
#
# Defaults to the system location chosen above. Override it to install
# somewhere else - the suite's installer puts every library into a local
# prefix so that each build resolves its dependencies through pkg-config,
# exactly as a consumer would, rather than through a second code path that
# only in-tree builds exercise.
#
#     make install PREFIX=/path/to/prefix
# ---------------------------------------------------------------------------
ifdef PREFIX
INCLUDE_INSTALL_PATH := $(PREFIX)/include
LIB_INSTALL_PATH := $(PREFIX)/lib
BIN_INSTALL_PATH := $(PREFIX)/bin
PC_INSTALL_PATH := $(PREFIX)/share/pkgconfig
ifeq ($(OS_NAME), Windows)
PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
else
PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
endif
# A non-system prefix has no /etc/ld.so.conf.d, and writing to it would need
# root anyway. Everything built here carries an rpath to the prefix instead.
LDCONF_INSTALL_PATH :=
endif


# The optimization level is the one thing that distinguishes the two builds'
# compile flags. `release` is what gets installed and what anything linking
# against this library actually runs, so it is compiled for speed; `debug` is
# compiled for stepping through. -g stays in both, because a release build
# that cannot be read in a debugger is a release build nobody can diagnose,
# and the symbols cost only file size.
#
# This library keeps -O3 rather than the suite's -O2 floor, and the figure the
# policy asks for is below.  Measured with tools/image-opt-bench.cpp in the
# workspace: a 1024x768 photographic raster, each codec path timed separately,
# best of three rounds of three repetitions, the four builds run interleaved
# so drift cannot land on one of them.  Milliseconds per operation:
#
#                   -O0     -Os     -O2     -O3    O3 vs O2
#   jpeg_encode   35.39   17.70   14.31   13.59     -5.0%  (overlapping)
#   jpeg_decode   56.93   29.98   22.46   20.97     -6.6%  separated
#   gif_encode    24.13   14.66   11.73   10.92     -6.9%  separated
#   gif_decode     8.50    6.57    6.46    6.54     +1.3%  (noise)
#   bmp_encode     3.72    5.42    1.23    1.23     +0.1%  (noise)
#   bmp_decode     2.38    0.68    0.63    0.63      0.0%  (noise)
#   resample     113.59   28.66   23.39   19.28    -17.6%  separated
#   ---------------------------------------------------------------
#   sum          244.63  103.67   80.22   73.16     -8.8%
#
# "separated" means every -O3 run beat every -O2 run; "(overlapping)" means
# the distributions touch, so the sign is right but the size is not settled.
# So -O3 is worth 8.8% over -O2 here, carried by the resampler and the two
# entropy coders, and nothing measured is slower at -O3.  -Os costs 29% and
# -O0 costs 3.05x, which is the number worth quoting at anyone who thinks the
# suite's -O0 libraries are only giving up a little.
#
# PNG encode is excluded from that sum on purpose: at 356-420ms it dwarfs
# everything else and almost all of it is deflate inside ghoti.io-compress, so
# it measures that library's optimization level rather than this one's.  It
# moved -2.6%, which is consistent with the filtering step being this
# library's only real share of it.
#
# Caveats worth keeping with the number: one machine, one afternoon, one
# synthetic image, and -O3's archive is 4.2MB against -O2's 3.6MB.  Re-measure
# before treating any of this as still true.
#
# Until now the BUILD=debug block below renamed the artifact and nothing else,
# so `make BUILD=debug` compiled at -O3 under a -debug filename: a debug build
# that could not be stepped through.
#
# CXXFLAGS deliberately keeps its own literal -O1 and does not follow this.
# Only the library is C; CXXFLAGS compiles the gtest harness, and what a debug
# build exists to step through is the library.
#
# `make coverage` appends --coverage -O0 through EXTRA_CFLAGS, which lands
# after this one, and the last -O wins. `make tsan` does not use CFLAGS at all
# and carries its own -O1. `make fuzz` builds its own compile line and does not
# see this variable either.
#
# `make asan` DOES use CFLAGS, and ASAN_UBSAN_FLAGS adds no -O of its own, so
# the sanitizer build takes whichever level is set here:
#
#     59 C translation units at -O3   (this variable, via CFLAGS)
#     35 C++ test units      at -O1   (CXXFLAGS, which does not follow it)
#     -- 94, which is the whole compile-line count.
#
# To re-measure, take the LAST -O on each compile line, because that is the
# one the compiler obeys; counting occurrences double-counts any file whose
# own -O is appended after CFLAGS:
#
#   make -n -B test-asan PREFIX=... 2>&1 | grep -- ' -c ' \
#     | awk '{last=""; n=split($0,f," "); \
#             for(i=1;i<=n;i++) if(f[i]~/^-O[0-3s]$/) last=f[i]; \
#             print ($1=="cc"?"C":"C++"), (last==""?"(none)":last)}' \
#     | sort | uniq -c
#
# Check the counts sum to `... | grep -c -- ' -c '`.  Over that total means
# occurrences were counted rather than decisions; zero means the pattern
# matched nothing and the measurement did not happen, which reads exactly
# like a clean result.
#
# The ` -c ` filter is not cosmetic: without it this reports 69 -O1 rather
# than 35, because g++ is also the linker driver and carries CXXFLAGS onto 34
# link lines, where the -O does nothing without LTO.
#
# So this library's ASan gate runs at what ships, not at the -O1 that is the
# usual recommendation for it.  That is recorded rather than changed: whether
# a sanitizer gate should be pinned at -O1 for legible traces, or should run
# at the level that actually ships, is a real question with honest arguments
# both ways, and it is a suite-wide decision rather than this Makefile's.
# Under BUILD=debug the gate follows to -O0.
#
# BUILD is compared by its last segment: by this point the platform block above
# has rewritten it to linux/debug (or mac/, win64/...), so the plain
# `ifeq ($(BUILD),debug)` this used to be never matched, and BUILD=debug
# compiled the library at -O3 under the -debug name after all.
ifeq ($(notdir $(BUILD)),debug)
OPT_CFLAGS := -O0
else
OPT_CFLAGS := -O3
endif

CXX := g++
CC := cc

# Hardening, in everything this builds: the library, its tests and its tools,
# so that the suite runs the code the way it ships.
#
#   -fstack-protector-strong   a canary in every function with a local array
#                              or an address-taken local; a smashed one aborts
#                              in __stack_chk_fail
#   -fstack-clash-protection   probes each page of a large or variable stack
#                              allocation, so one cannot step over the guard
#                              page into another mapping
#   -D_FORTIFY_SOURCE=3        glibc's checked memcpy, snprintf and the rest,
#                              where the compiler can size the destination
#                              (3: also sizes it is told at run time). It needs
#                              optimization: at -O0 glibc does nothing and
#                              says so in a #warning, which -Werror makes an
#                              error. So BUILD=debug (-O0) builds without it;
#                              the tests (CXXFLAGS, -O1) keep it in both
#                              builds. It is undefined first because some
#                              compilers define it already, and a second
#                              definition is a warning too.
#   -fcf-protection            on x86-64 only: endbr64 at every indirect-branch
#                              target and the shadow-stack marking. Other
#                              targets do not have it (GCC refuses it there).
#   -Wl,-z,relro,-z,now        on ELF: every relocation is resolved at load and
#                              the GOT made read-only before main runs.
#   -Wl,--as-needed            on Linux: a shared library is recorded as NEEDED
#                              only when something linked before it uses it, so
#                              a library named before the objects that need it
#                              fails the link. Not a hardening flag; it is here
#                              so that every link and check-hardening see it.
#                              Debian's and Ubuntu's GCC pass it by default and
#                              the deciding GCC 16 does not, so a link whose
#                              order was wrong passed the deciding build and
#                              failed on those hosts (libm named ahead of the
#                              archive broke the examples that way). It also
#                              keeps out a NEEDED entry nothing calls.
#
# Windows and macOS take only the first two (and Windows --as-needed, which
# MinGW's linker reads too): the other linker options are ELF's, and
# glibc's fortification is glibc's. check-hardening reads the built library to
# show that the linker flags, the canary and the checked calls are there.
# A sanitizer build undefines _FORTIFY_SOURCE again (ASAN_CFLAGS below): a
# checked call goes around the interceptor that would have reported the
# overflow precisely.
CC_MACHINE := $(shell $(CC) -dumpmachine 2>/dev/null)
CXX_MACHINE := $(shell $(CXX) -dumpmachine 2>/dev/null)
HARDEN_FLAGS := -fstack-protector-strong
ifeq ($(OS_NAME), Linux)
HARDEN_FLAGS += -fstack-clash-protection
HARDEN_LDFLAGS := -Wl,-z,relro,-z,now -Wl,--as-needed
FORTIFY_FLAGS := -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3
endif
ifeq ($(OS_NAME), Windows)
HARDEN_LDFLAGS := -Wl,--as-needed
endif
ifneq ($(filter x86_64-%,$(CC_MACHINE)),)
HARDEN_CFLAGS_ARCH := -fcf-protection
endif
ifneq ($(filter x86_64-%,$(CXX_MACHINE)),)
HARDEN_CXXFLAGS_ARCH := -fcf-protection
endif
ifeq ($(OPT_CFLAGS),-O0)
FORTIFY_CFLAGS :=
else
FORTIFY_CFLAGS := $(FORTIFY_FLAGS)
endif

# 64-bit file offsets on Linux. With a 32-bit off_t, glibc's readdir() and
# stat() fail with EOVERFLOW on a file system whose inode numbers pass 2^32, so
# on a 32-bit build every sweep that lists a fixture directory saw no files
# and failed as looking in the wrong place. A 64-bit build is unchanged. No
# public header of this library names off_t, so its interface is the same
# either way.
ifeq ($(OS_NAME), Linux)
LFS_FLAGS := -D_FILE_OFFSET_BITS=64
endif

# The same floating point on every target. A 32-bit x86 build defaults to the
# x87 stack, whose 80-bit registers keep a product unrounded where SSE rounds
# it to a double: the nearest-neighbour resize computes (x + 0.5) * (2 / 7.0)
# for 2 -> 7, which is exactly 1.0 as a double and a hair below it in x87, so
# that build took the source pixel to the left of the one every other build
# takes. -ffp-contract=off is named rather than left to the compiler's default
# (GCC's ISO modes have it, clang's default does not): a fused multiply-add
# rounds once where the source says twice.
# The compiler is asked what it builds for, not the machine it runs on: a cross
# compiler and `CC="gcc -m32"` on a 64-bit host need the flags too
# (tools/check-arch-flags.sh).
ARCH_FP_FLAGS := $(if $(shell $(CC) $(EXTRA_CFLAGS) -dM -E -x c /dev/null 2>/dev/null | grep -w __i386__),-msse2 -mfpmath=sse)
FP_FLAGS := -ffp-contract=off

CXXFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wno-error=unused-function -Wfatal-errors -std=c++20 -O1 -g $(FP_FLAGS) $(ARCH_FP_FLAGS) $(LFS_FLAGS) $(HARDEN_FLAGS) $(HARDEN_CXXFLAGS_ARCH) $(FORTIFY_FLAGS) $(EXTRA_CXXFLAGS)
CFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wno-error=unused-function -Wfatal-errors -std=c17 $(OPT_CFLAGS) -g $(FP_FLAGS) $(ARCH_FP_FLAGS) $(LFS_FLAGS) $(HARDEN_FLAGS) $(HARDEN_CFLAGS_ARCH) $(FORTIFY_CFLAGS) $(EXTRA_CFLAGS)

# What compiles this tree: the first line of each compiler's --version and the
# target it builds for. Both go into the flag stamp below, so changing the
# compiler (make CC=clang CXX=clang++, or the same names on another machine)
# rebuilds every object, as changing a flag does - before this the stamp held
# only the flags, and a tree built by one compiler was relinked, not rebuilt,
# by another. `make test-run` reads them back to refuse binaries some other
# compiler built. Single quotes are dropped because the stamp rule prints these
# inside them.
CC_IDENTITY := $(subst ',,$(shell $(CC) --version 2>/dev/null | head -n 1) [$(CC_MACHINE)])
CXX_IDENTITY := $(subst ',,$(shell $(CXX) --version 2>/dev/null | head -n 1) [$(CXX_MACHINE)])
# Library-specific compile flags (export symbols on Windows, PIC on Linux)
# GIMG_BUILD enables DLL export on Windows (checked by GIMG_API macro)
# GIMG_TEST_BUILD enables export of internal functions for testing (checked by GIMG_INTERNAL_API macro)
# No -DGIMG_TEST_BUILD: the shipped library exports its public API and nothing
# else. Tests reach the internals by linking the static archive, which a static
# link can do even for hidden symbols.
ifeq ($(OS_NAME), Windows)
# Everything built here but the library itself links the static archive, so
# the headers must not say dllimport to it: an archive has no __imp_ thunks.
# The library's own objects also get GIMG_BUILD, which the header tests first.
# See GIMG_API in macros.h.
CFLAGS += -DGIMG_STATIC
CXXFLAGS += -DGIMG_STATIC
endif
LIB_CFLAGS := $(CFLAGS) -fvisibility=hidden -DGIMG_BUILD $(EXTRA_CFLAGS)
# LDFLAGS are options and LDLIBS the libraries everything links against, which
# every link rule names last. The linker resolves left to right, so a library
# named before the objects and archives that need it supplies nothing to them:
# libm sat in LDFLAGS, ahead of the archive, and the examples - the one link
# made with $(CC), whose driver appends no -lm of its own as $(CXX)'s does -
# failed to link ("DSO missing from command line"). The C++ links only worked
# because their driver adds -lm after everything.
#
# It is empty now: the library calls no libm function (its floating point is
# libs/math's, MATH_LIBS, and check-symbols refuses an import of one), and the
# examples call none either. check-link reads both back for a NEEDED libm.
#
# No -lstdc++: the library and the examples are C, linked by $(CC), and use
# nothing from it; the C++ programs get it from $(CXX), which names it itself.
# It sat in the old LDFLAGS and was carried here with the order fix, and it put
# a NEEDED libstdc++ into the shipped library that nothing in it called.
# check-link reads the library and the examples back for it.
LDFLAGS := -L /usr/lib $(HARDEN_LDFLAGS) $(EXTRA_LDFLAGS)
LDLIBS :=
ifdef PREFIX
# So that a library, a test or an example finds its Ghoti.io dependencies in the
# prefix at run time without LD_LIBRARY_PATH.
LDFLAGS += -Wl,-rpath,$(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Windows)
# Windows has no rpath: a program finds its DLLs through PATH. Putting the
# prefix's bin/ on it for everything make runs is the equivalent, so that a
# test or an example finds its dependencies without the caller arranging it.
# Without this they die before main() with 0xC0000135 and make reports 127.
export PATH := $(BIN_INSTALL_PATH):$(PATH)
endif
endif

BUILD_DIR := ./build/$(BUILD)
OBJ_DIR := $(BUILD_DIR)/objects
FLAGS_STAMP := $(OBJ_DIR)/.flags
GEN_DIR := $(BUILD_DIR)/generated
APP_DIR := $(BUILD_DIR)/apps


# Add OS-specific flags
ifeq ($(UNAME_S), Linux)
	LIB_CFLAGS += -fPIC

else ifeq ($(UNAME_S), Darwin)

else ifeq ($(findstring MINGW32_NT,$(UNAME_S)),MINGW32_NT)  # 32-bit Windows

else ifeq ($(findstring MINGW64_NT,$(UNAME_S)),MINGW64_NT)  # 64-bit Windows

else
	$(error Unsupported OS: $(UNAME_S))

endif

# The standard include directories for the project.
INCLUDE := -I include/ -I $(GEN_DIR)/
# Goals that compile and link nothing.  A missing sibling library must not stop
# them: `make docs` needs doxygen and the tracked sources, not compress or
# cutil, and it was failing at parse time - before doxygen was ever reached -
# on any machine where the suite is not installed.  Every other goal still
# gets the hard error below, which is the point of having no fallback.
DEPLESS_GOALS := docs docs-pdf clean clean-test-out cloc help
ifeq ($(filter-out $(DEPLESS_GOALS),$(or $(MAKECMDGOALS),all)),)
SKIP_DEP_CHECK := 1
endif

# Dependencies are looked up along the inherited PKG_CONFIG_PATH as well as the
# install location chosen above, so that exporting PKG_CONFIG_PATH works as the
# errors below say it does. The inherited value comes first: it is an explicit
# request for this build, where the install location may be only a default.
PKG_CONFIG_LOOKUP_PATH := $(if $(PKG_CONFIG_PATH_ENV),$(PKG_CONFIG_PATH_ENV):)$(PC_INSTALL_PATH)

# ghoti.io-compress (required for PNG codec), found by pkg-config and by
# nothing else.
#
# The name must carry $(BRANCH): compress installs its .pc as
# ghoti.io-compress-dev.pc on a dev branch, so asking for "ghoti.io-compress"
# matches nothing there.  A wrong name is indistinguishable from a missing
# dependency - both produce the error below - so it is worth getting right
# even though the message names a different fix.
COMPRESS_PC ?= ghoti.io-compress$(BRANCH)
COMPRESS_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(COMPRESS_PC) 2>/dev/null)
COMPRESS_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(COMPRESS_PC) 2>/dev/null)
# Empty means pkg-config found nothing.  There is nowhere else to look, so
# this is the end of the search rather than the start of a second one.
ifeq ($(strip $(COMPRESS_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-compress was not found by pkg-config. Install it into a prefix (the suite repository's install.sh builds and installs every library), then pass that PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback: a second resolution path that only in-tree builds exercise is one that silently rots.)
endif
endif
INCLUDE += $(COMPRESS_CFLAGS)

# ghoti.io-cutil, for the allocator vtable and the overflow-checked size math
# that image's public headers now use.
#
# Compress's .pc already pulls it in, so the include flags below duplicate an
# -I that is there anyway.  It is asked for by name regardless, for two
# reasons: $(CUTIL_LIBS) $(COLOR_LIBS) is needed on every link line - image's .so has a
# NEEDED entry for cutil and the linker has to resolve it - and image uses
# cutil's headers directly, so it should name its own dependency rather than
# rely on compress's .pc continuing to list it.
CUTIL_PC ?= ghoti.io-cutil$(BRANCH)
CUTIL_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(CUTIL_PC) 2>/dev/null)
CUTIL_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(CUTIL_PC) 2>/dev/null)
ifeq ($(strip $(CUTIL_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-cutil was not found by pkg-config. Install it into a prefix (the suite repository's install.sh builds and installs every library), then pass that PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback: a second resolution path that only in-tree builds exercise is one that silently rots.)
endif
endif
INCLUDE += $(CUTIL_CFLAGS)

# ghoti.io-color: colour description types and ICC synthesis. Image fills
# GCOL_Color_Info from file bytes and never transforms; the engine is color.
COLOR_PC ?= ghoti.io-color$(BRANCH)
COLOR_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(COLOR_PC) 2>/dev/null)
COLOR_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(COLOR_PC) 2>/dev/null)
ifeq ($(strip $(COLOR_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-color was not found by pkg-config. Install it into a prefix (the suite repository's install.sh builds and installs every library), then pass that PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback: a second resolution path that only in-tree builds exercise is one that silently rots.)
endif
endif
INCLUDE += $(COLOR_CFLAGS)

# ghoti.io-math: the library's floating-point functions (gmath_pow, gmath_cos,
# gmath_floor and the rest). The library calls no libm function, so a gamma
# table, the reference DCT's cosines or a resampling kernel come from one
# implementation on every target rather than from each platform's libm.
MATH_PC ?= ghoti.io-math$(BRANCH)
MATH_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(MATH_PC) 2>/dev/null)
MATH_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(MATH_PC) 2>/dev/null)
ifeq ($(strip $(MATH_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error ghoti.io-math was not found by pkg-config. Install it into a prefix (the suite repository's install.sh builds and installs every library), then pass that PREFIX here - or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback: a second resolution path that only in-tree builds exercise is one that silently rots.)
endif
endif
INCLUDE += $(MATH_CFLAGS)
# Every function C17's <math.h> declares (7.12), with its f and l forms, and the
# two GCC can emit without being asked (sincos for a sin and cos of one
# argument; exp10). check-symbols refuses a library that imports any of them.
LIBM_FUNCTIONS := acos asin atan atan2 cos sin tan acosh asinh atanh cosh sinh \
	tanh exp exp2 expm1 frexp ilogb ldexp log log10 log1p log2 logb modf scalbn \
	scalbln cbrt fabs hypot pow sqrt erf erfc lgamma tgamma ceil floor nearbyint \
	rint lrint llrint round lround llround trunc fmod remainder remquo copysign \
	nan nextafter nexttoward fdim fmax fmin fma sincos exp10
LIBM_FUNCTIONS_EMPTY :=
LIBM_FUNCTIONS_SPACE := $(LIBM_FUNCTIONS_EMPTY) $(LIBM_FUNCTIONS_EMPTY)
LIBM_FUNCTIONS_RE := ($(subst $(LIBM_FUNCTIONS_SPACE),|,$(strip $(LIBM_FUNCTIONS))))[fl]?

# Automatically collect all .c source files under the src directory.
SOURCES := $(shell find src -type f -name '*.c')

# Convert each source file path to an object file path.
LIBOBJECTS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SOURCES))


# -pthread is ours, not gtest's: the GIF decode tests start threads to check
# that two of them decoding one document do not race on its canvas cache.
# glibc 2.34 and later put the pthread entry points in libc, so this links
# without it here - which is exactly why it is written down rather than left
# to luck on a machine with an older one.
TESTFLAGS := `PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs --cflags gtest` -pthread

# gtest's compile flags, on every compile of a test. TESTFLAGS above reaches
# only the link lines, so the test objects were compiled without them and
# found gtest/gtest.h only where it sits in the compiler's default include
# path; with gtest anywhere else (a cross toolchain's, a prefix of its own)
# every test object failed at its first #include. As -isystem rather than -I,
# which is how the default path treats it, so -Werror does not judge gtest's
# own headers by this library's warning set.
GTEST_CFLAGS := $(patsubst -I%,-isystem %,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags gtest 2>/dev/null))
CXXFLAGS += $(GTEST_CFLAGS)

# The checks the test targets run besides the tests themselves. Named in a
# variable so that a build which cannot satisfy them can clear it: the
# coverage target does, because --coverage links the gcov runtime, whose
# mangle_path check-symbols is right to reject in a shipping library and
# wrong to reject in an instrumented one. Spelled as text's TEST_GATES is.
#
# Every target that builds $(APP_DIR)/$(TARGET) and runs the tests against it
# depends on this: test, test-quiet, test-valgrind and test-valgrind-quiet.
# For a while only `test` did, and the gate sat failing for as long as it took
# somebody to run the one target that is not the readable one - which is the
# same as not having a gate. A check that only runs where nobody looks reports
# nothing either way.
#
# test-asan is the exception, and deliberately. check-symbols inspects
# $(APP_DIR)/$(TARGET), which the ASan targets do not build; making it a
# dependency there would link a release library as a side effect of asking for
# an instrumented run, to re-check exactly what `make test` already checked.
TEST_GATES ?= check-symbols check-aliasing check-arch-flags check-vp8-tables check-spec-fixtures check-test-run check-hardening check-link check-tool-answers check-sanitizer-build


# Valgrind flags (exclude "still reachable" as it's not a leak)
VALGRIND_FLAGS := --leak-check=full --show-leak-kinds=definite,indirect,possible --track-origins=yes --error-exitcode=1 --suppressions=tests/valgrind.supp

####################################################################
# Test discovery
####################################################################

# Optional shared test helper (if present). If you don't use it, you can omit it.
TEST_HELPER_SRC := $(wildcard tests/test_helpers.cpp)
TEST_HELPER_OBJ := $(patsubst tests/%.cpp,$(OBJ_DIR)/tests/%.o,$(TEST_HELPER_SRC))


# The static archive, not -l: a static link resolves hidden symbols, so the
# tests can exercise internals the shared library does not export.
# --whole-archive because anything registering itself from a constructor is
# otherwise dropped - a plain archive link only pulls in object files that
# something references by name.
IMAGELIBRARY := -Wl,--whole-archive $(APP_DIR)/$(STATIC_TARGET) -Wl,--no-whole-archive $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS)

# Single shell: discover test sources and compute executable name for each (path|name per line).
# test.cpp -> testImage; test_foo.cpp -> testFoo. Avoids hundreds of $(call test-name) / CreateProcess on Windows.
TEST_PAIRS := $(shell find tests -type f -name 'test*.cpp' 2>/dev/null | sort | grep -v test_helpers | while read f; do \
	if [ "$$f" = "tests/test.cpp" ]; then echo "$$f|testImage"; \
	else echo "$$f|$$(basename "$$f" .cpp | sed 's/test_/test/; s/^test\([a-z]\)/test\U\1/')"; fi; done)
TEST_SOURCES := $(foreach pair,$(TEST_PAIRS),$(word 1,$(subst |, ,$(pair))))
TEST_NAMES := $(foreach pair,$(TEST_PAIRS),$(word 2,$(subst |, ,$(pair))))

# Generate list of test executables (no $(call test-name) - use precomputed TEST_NAMES)
TEST_EXECUTABLES := $(addprefix $(APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))

# Automatically collect all example .c files under examples directories.
EXAMPLE_SOURCES := $(shell find examples -type f -name '*.c' 2>/dev/null)

# Convert each example source file path to an executable path.
EXAMPLES := $(patsubst examples/%.c,$(APP_DIR)/examples/%$(EXE_EXTENSION),$(EXAMPLE_SOURCES))


all: $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET) ## Build shared + static libraries

####################################################################
# Dependency Inclusion
####################################################################

# PNG test helper (shared by test_png_decode and test_png_encode).
PNG_TEST_UTILS_OBJ := $(OBJ_DIR)/tests/png_test_utils.o
# JPEG test helper (shared by test_jpeg_load, optional for test_jpeg_encode).
JPEG_TEST_UTILS_OBJ := $(OBJ_DIR)/tests/jpeg_test_utils.o

# Explicit list of dependency files (no wildcard: same set on all platforms, faster make startup).
TEST_DEPFILES := $(foreach pair,$(TEST_PAIRS),$(OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
# The dump and oracle tools under tests/ are built by rules of their own rather
# than through TEST_PAIRS, so their .d files were generated and never included.
# A header change then left them stale indefinitely: dump_bmp_raster was
# twenty-one hours behind codec.h, which had grown a field in GIMG_Load_Options
# since - so the tool zeroed the struct it was compiled against, the library
# read a field past the end of that, and the bmpsuite sweep died in a function
# pointer made of stack garbage. A wildcard over the whole directory covers
# every such rule, including ones added later.
DEPFILES := $(LIBOBJECTS:.o=.d) $(TEST_HELPER_OBJ:.o=.d) $(TEST_DEPFILES) $(PNG_TEST_UTILS_OBJ:.o=.d) $(JPEG_TEST_UTILS_OBJ:.o=.d) $(wildcard $(OBJ_DIR)/tests/*.d)
-include $(DEPFILES)
# The sanitizer build needs the same header dependencies.  Without them a
# header change never rebuilt its objects, so `make test-asan` could run against
# code several edits old and disagree with `make test` for no visible reason.
ASAN_DEPFILES := $(wildcard ./build/*-asan/objects/*.d ./build/*/*-asan/objects/*.d \
	./build/*-asan/objects/*/*.d ./build/*/*-asan/objects/*/*.d \
	./build/*-asan/objects/*/*/*.d ./build/*/*-asan/objects/*/*/*.d)
-include $(ASAN_DEPFILES)


####################################################################
# Object Files
####################################################################

# Pattern rule for C source files: compile .c files to .o files, generating dependency files.
####################################################################
# Generated version header
####################################################################

LIBVER_GEN := $(GEN_DIR)/ghoti.io/$(PROJECT)/libver_gen.h
# EVERY rule that compiles a translation unit carries `| $(LIBVER_GEN)`, not
# just the release library's. Each one reaches this generated header -
# macros.h includes namespace.h includes libver.h includes libver_gen.h - so
# a rule without it works only on a tree where something else already
# generated the file. That is the worst shape a build defect takes: it passes
# for everyone who has built before and fails for everyone who has not, and
# under -j it is a race rather than a clean failure.
#
# Copying a Makefile copies its defects, and this was one: the rules that build the
# library had it and the thirty-five that compile the tests, release and
# ASan alike, did not. From a clean tree, asking for a single ASan test
# object failed outright:
#
#     include/ghoti.io/image/libver.h:42:10: fatal error:
#     ghoti.io/image/libver_gen.h: No such file or directory
#
# The direct compile-to-binary rules for the examples and dump tools need
# nothing: each already depends on $(APP_DIR)/$(STATIC_TARGET), which builds
# the header first.

# libver_gen.h is regenerated on every build and rewritten only when its content
# changes, so a variable given on the command line - make MAJOR_VERSION=2, or
# make BRANCH=-dev - takes effect. Keying the rule on the Makefile's timestamp
# alone left the previous token and version baked into the build, and nothing
# said so.
.PHONY: force-libver
force-libver:

$(LIBVER_GEN): force-libver
	@if [ -z "$(LIBVER_SYMBOL)" ]; then \
		printf "### LIBVER_SYMBOL is empty ###\n" >&2; \
		printf "Every exported symbol would lose its version namespace.\n" >&2; \
		exit 1; \
	fi
	@mkdir -p $(@D)
	@printf '%s\n' \
		'// Generated by the Makefile. Do not edit.' \
		'#ifndef GHOTI_IO_GIMG_LIBVER_GEN_H' \
		'#define GHOTI_IO_GIMG_LIBVER_GEN_H' \
		'' \
		'/** The symbol namespace for this build, from the Makefile'"'"'s BRANCH. */' \
		'#define GHOTIIO_IMAGE_NAME $(LIBVER_SYMBOL)' \
		'' \
		'/** Human-readable version of this build. */' \
		'#define GHOTIIO_IMAGE_VERSION "$(VERSION_STRING)"' \
		'' \
		'/** The same version as three integers. */' \
		'#define GHOTIIO_IMAGE_VERSION_MAJOR $(MAJOR_VERSION)' \
		'#define GHOTIIO_IMAGE_VERSION_MINOR $(VERSION_MINOR_ONLY)' \
		'#define GHOTIIO_IMAGE_VERSION_PATCH $(VERSION_PATCH_ONLY)' \
		'' \
		'#endif // GHOTI_IO_GIMG_LIBVER_GEN_H' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

$(OBJ_DIR)/%.o: src/%.c $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling $@ ###\n"
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Pattern rule for C++ source files (if any):
$(OBJ_DIR)/%.o: src/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling $@ ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@


####################################################################
# Shared Library
####################################################################

$(APP_DIR)/$(TARGET): \
		$(LIBOBJECTS)
	@printf "\n### Compiling Image Library ###\n"
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -shared -o $@ $^ $(LDFLAGS) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(OS_SPECIFIC_LIBRARY_NAME_FLAG) $(LDLIBS)

ifeq ($(OS_NAME), Linux)
	@ln -f -s $(TARGET) $(APP_DIR)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(APP_DIR)/$(BASE_NAME)
endif

####################################################################
# Static Library
####################################################################

$(APP_DIR)/$(STATIC_TARGET): \
		$(LIBOBJECTS)
	@printf "\n### Archiving Image Static Library ###\n"
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

####################################################################
# Unit Tests
####################################################################

# Test helper object (compiled once, linked into all tests) (only if present)
$(TEST_HELPER_OBJ): $(TEST_HELPER_SRC) $(FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Pattern rule for compiling test source files to object files
# This allows tests to be compiled separately from linking
$(OBJ_DIR)/tests/%.o: tests/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
# Tests in tests/unit/ (object still under tests/ so executable name matches)
$(OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -DGIMG_TEST_DATA_ROOT=\"$(TEST_DATA_ROOT)\" -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/ itself: cross-codec, so every data directory.
$(OBJ_DIR)/tests/%.o: tests/codec/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -DGIMG_TEST_DATA_ROOT=\"$(TEST_DATA_ROOT)\" -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -DGIMG_TEST_DATA_BMP=\"$(TEST_DATA_BMP)\" -DGIMG_TEST_DATA_GIF=\"$(TEST_DATA_GIF)\" -DGIMG_TEST_OUT_PNG=\"$(TEST_OUT_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/bmp/ (object name from basename for link).
$(OBJ_DIR)/tests/%.o: tests/codec/bmp/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Isrc/codec/bmp -Itests/codec/bmp -DGIMG_TEST_DATA_BMP=\"$(TEST_DATA_BMP)\" -DGIMG_TEST_OUT_BMP=\"$(TEST_OUT_BMP)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/gif/ (object name from basename for link).
$(OBJ_DIR)/tests/%.o: tests/codec/gif/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Isrc/codec/gif -Itests/codec/gif -DGIMG_TEST_DATA_GIF=\"$(TEST_DATA_GIF)\" -DGIMG_TEST_OUT_GIF=\"$(TEST_OUT_GIF)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/tiff/ (object name from basename for link).
$(OBJ_DIR)/tests/%.o: tests/codec/tiff/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Isrc/codec/tiff -Itests/codec/tiff -DGIMG_TEST_DATA_TIFF=\"$(TEST_DATA_TIFF)\" -DGIMG_TEST_OUT_TIFF=\"$(TEST_OUT_TIFF)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/ico/ (object name from basename for link).
$(OBJ_DIR)/tests/%.o: tests/codec/ico/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Isrc/codec/ico -Itests/codec/ico -DGIMG_TEST_DATA_ICO=\"$(TEST_DATA_ICO)\" -DGIMG_TEST_OUT_ICO=\"$(TEST_OUT_ICO)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/webp/ (object name from basename for link).
$(OBJ_DIR)/tests/%.o: tests/codec/webp/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Isrc/codec/webp -Isrc/container -Itests/codec/webp -DGIMG_TEST_DATA_WEBP=\"$(TEST_DATA_WEBP)\" -DGIMG_TEST_OUT_WEBP=\"$(TEST_OUT_WEBP)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Test in tests/codec/png/ (object name from basename for link)
$(OBJ_DIR)/tests/test_png_chunk.o: tests/codec/png/test_png_chunk.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: test_png_chunk ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(OBJ_DIR)/tests/test_jpeg_load.o: tests/codec/jpeg/test_jpeg_load.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: test_jpeg_load ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests/codec/jpeg -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(OBJ_DIR)/tests/test_jpeg_encode.o: tests/codec/jpeg/test_jpeg_encode.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: test_jpeg_encode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Wno-missing-field-initializers $(INCLUDE) -Isrc/codec/jpeg -Itests/codec/jpeg -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Project root for test data (run make from repo root so CURDIR is correct).
# Test binary may run from build/.../apps/; paths are compile-time absolute so data/out are found.
IMAGE_ROOT := $(CURDIR)
# Test data path for PNG tests (reference files from tests/data/png/generate.py).
TEST_DATA_PNG := $(IMAGE_ROOT)/tests/data/png
# Test data path for JPEG tests (optional cmyk_sample.jpg etc.).
TEST_DATA_JPEG := $(IMAGE_ROOT)/tests/data/jpeg
# Output directory for PNG encode test output (add to .gitignore); verifier reads this.
TEST_OUT_PNG := $(IMAGE_ROOT)/tests/out/png
# Output directory for JPEG encode test output; verifier reads this.
TEST_OUT_JPEG := $(IMAGE_ROOT)/tests/out/jpeg
# Test data path for BMP tests (fixtures from tests/data/bmp/generate.py).
# The root of the fixture tree.  A codec's fixtures live in a directory named
# after the codec, so a sweep that walks the registry finds them without any
# list here; the per-format variables below are for the tests that name one
# format on purpose.
TEST_DATA_ROOT := $(IMAGE_ROOT)/tests/data
TEST_OUT_ROOT := $(IMAGE_ROOT)/tests/out
TEST_DATA_BMP := $(IMAGE_ROOT)/tests/data/bmp
TEST_DATA_GIF := $(IMAGE_ROOT)/tests/data/gif
TEST_DATA_TIFF := $(IMAGE_ROOT)/tests/data/tiff
TEST_DATA_ICO := $(IMAGE_ROOT)/tests/data/ico
# Outside-written ICO fixtures (Pillow pillow.ico, Wine blank.ico). Not
# committed; tools/oracle/fetch.sh ico-refs materialises them at the commits
# tools/oracle/VERSIONS names.
TEST_DATA_ICO_EXT := $(IMAGE_ROOT)/third_party/ico-refs
TEST_DATA_WEBP := $(IMAGE_ROOT)/tests/data/webp
# Outside-written WebP corpora (libwebp-test-data, codec-corpus, Pillow,
# image-rs, golang.org/x/image). Not committed; tools/oracle/fetch.sh
# webp-refs materialises them at the commits tools/oracle/VERSIONS names.
TEST_DATA_WEBP_EXT := $(IMAGE_ROOT)/third_party/webp-refs
# Output directory for BMP encode test output.
TEST_OUT_BMP := $(IMAGE_ROOT)/tests/out/bmp
TEST_OUT_GIF := $(IMAGE_ROOT)/tests/out/gif
TEST_OUT_TIFF := $(IMAGE_ROOT)/tests/out/tiff
TEST_OUT_ICO := $(IMAGE_ROOT)/tests/out/ico
# Lossless encode output. verify_webp_output.py asks dwebp and cwebp.
TEST_OUT_WEBP := $(IMAGE_ROOT)/tests/out/webp
$(OBJ_DIR)/tests/test_png_decode.o: tests/codec/png/test_png_decode.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: test_png_decode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests/codec/png -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(OBJ_DIR)/tests/test_png_encode.o: tests/codec/png/test_png_encode.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object: test_png_encode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Wno-missing-field-initializers $(INCLUDE) -Itests/codec/png -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(PNG_TEST_UTILS_OBJ): tests/codec/png/png_test_utils.cpp $(FLAGS_STAMP)
	@printf "\n### Compiling Test Helper: png_test_utils ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests/codec/png -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(JPEG_TEST_UTILS_OBJ): tests/codec/jpeg/jpeg_test_utils.cpp $(FLAGS_STAMP)
	@printf "\n### Compiling Test Helper: jpeg_test_utils ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -Itests/codec/jpeg -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Pattern rule for building test executables. Args: $1 = source path, $2 = executable name (from TEST_PAIRS).
# Tests are compiled to .o files first, then linked separately (relink only when library changes).
define test-executable-rule
TEST_OBJ_$1 := $(OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(APP_DIR)/$2$(EXE_EXTENSION): \
		$$(TEST_OBJ_$1) \
		$(TEST_HELPER_OBJ) \
		$(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking %s Test ###\n" "$2"
	@mkdir -p $$(@D)
	$$(CXX) $$(CXXFLAGS) -o $$@ $$(TEST_OBJ_$1) $$(TEST_HELPER_OBJ) $$(LDFLAGS) $$(TESTFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $$(LDLIBS)
endef

# Test binaries need $(COMPRESS_LIBS) and $(CUTIL_LIBS) $(COLOR_LIBS) as well as the image
# library: image's .so has NEEDED entries for both, and the linker has to be
# able to resolve them. The sibling fallback used to hide this by adding
# -rpath-link to LDFLAGS; with the libraries installed there is no such hint,
# and the install directory is not on the linker's default search path either.

# testPng_decode, testPng_encode, test_jpeg_load use explicit rules (link test utils).
TEST_PAIRS_OTHER := $(filter-out tests/codec/png/test_png_decode.cpp|testPng_decode tests/codec/png/test_png_encode.cpp|testPng_encode tests/codec/jpeg/test_jpeg_load.cpp|testJpeg_load tests/codec/jpeg/test_jpeg_encode.cpp|testJpeg_encode,$(TEST_PAIRS))
# Generate build rules for all other tests (one pair = source|name)
$(foreach pair,$(TEST_PAIRS_OTHER),$(eval $(call test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

# JPEG load test links jpeg_test_utils (load_jpeg_file, raster_pixel_hash, rasters_equal).
$(APP_DIR)/testJpeg_load$(EXE_EXTENSION): $(OBJ_DIR)/tests/test_jpeg_load.o $(TEST_HELPER_OBJ) $(JPEG_TEST_UTILS_OBJ) $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking testJpeg_load Test ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/test_jpeg_load.o $(TEST_HELPER_OBJ) $(JPEG_TEST_UTILS_OBJ) $(LDFLAGS) $(TESTFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

# JPEG encode test links jpeg_test_utils (load_jpeg_file, raster_pixel_hash for round-trip test).
$(APP_DIR)/testJpeg_encode$(EXE_EXTENSION): $(OBJ_DIR)/tests/test_jpeg_encode.o $(TEST_HELPER_OBJ) $(JPEG_TEST_UTILS_OBJ) $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking testJpeg_encode Test ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/test_jpeg_encode.o $(TEST_HELPER_OBJ) $(JPEG_TEST_UTILS_OBJ) $(LDFLAGS) $(TESTFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

# Dump JPEG raster to stdout (for compare_pillow_ours.py).
$(OBJ_DIR)/tests/dump_jpeg_raster.o: tests/codec/jpeg/dump_jpeg_raster.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling dump_jpeg_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
$(APP_DIR)/dump_jpeg_raster$(EXE_EXTENSION): $(OBJ_DIR)/tests/dump_jpeg_raster.o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking dump_jpeg_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/dump_jpeg_raster.o $(LDFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

# Dump JPEG file structure: segments in order with offset, size, hex dump (no library dependency).
$(OBJ_DIR)/tests/dump_jpeg_structure.o: tests/codec/jpeg/dump_jpeg_structure.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling dump_jpeg_structure ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
$(APP_DIR)/dump_jpeg_structure$(EXE_EXTENSION): $(OBJ_DIR)/tests/dump_jpeg_structure.o
	@printf "\n### Linking dump_jpeg_structure ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/dump_jpeg_structure.o $(LDFLAGS) $(LDLIBS)

jpeg-dump-structure: $(APP_DIR)/dump_jpeg_structure$(EXE_EXTENSION) ## Build dump_jpeg_structure; run: build/.../dump_jpeg_structure <file.jpg>

# Decode BMP files and dump each raster, for tests/data/bmp/bmpsuite_sweep.py.
$(OBJ_DIR)/tests/dump_bmp_raster.o: tests/codec/bmp/dump_bmp_raster.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling dump_bmp_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
$(APP_DIR)/dump_bmp_raster$(EXE_EXTENSION): $(OBJ_DIR)/tests/dump_bmp_raster.o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking dump_bmp_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/dump_bmp_raster.o $(LDFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

$(OBJ_DIR)/tests/resample_tool.o: tests/tools/resample/resample_tool.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling resample_tool ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(APP_DIR)/resample_tool$(EXE_EXTENSION): $(OBJ_DIR)/tests/resample_tool.o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking resample_tool ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/resample_tool.o $(LDFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

resample-tool: $(APP_DIR)/resample_tool$(EXE_EXTENSION) ## Build resample_tool; used by tests/data/verify_resample.py

bmp-dump-raster: $(APP_DIR)/dump_bmp_raster$(EXE_EXTENSION) ## Build dump_bmp_raster; used by tests/data/bmp/bmpsuite_sweep.py

# Decode ICO/CUR files and dump each entry's raster, for verify_ico_pixels.py.
$(OBJ_DIR)/tests/dump_ico_raster.o: tests/codec/ico/dump_ico_raster.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling dump_ico_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
$(APP_DIR)/dump_ico_raster$(EXE_EXTENSION): $(OBJ_DIR)/tests/dump_ico_raster.o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking dump_ico_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/dump_ico_raster.o $(LDFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

ico-dump-raster: $(APP_DIR)/dump_ico_raster$(EXE_EXTENSION) ## Build dump_ico_raster; used by tests/data/ico/verify_ico_pixels.py

# Decode WebP files and dump each item's raster, for verify_webp_pixels.py.
$(OBJ_DIR)/tests/dump_webp_raster.o: tests/codec/webp/dump_webp_raster.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling dump_webp_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION): $(OBJ_DIR)/tests/dump_webp_raster.o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking dump_webp_raster ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/dump_webp_raster.o $(LDFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

webp-dump-raster: $(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) ## Build dump_webp_raster; used by tests/data/webp/verify_webp_pixels.py

# Encode lossy WebP (stub VP8) for the Phase G rate/distortion harness.
$(OBJ_DIR)/tests/encode_webp_lossy.o: tests/codec/webp/encode_webp_lossy.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling encode_webp_lossy ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
$(APP_DIR)/encode_webp_lossy$(EXE_EXTENSION): $(OBJ_DIR)/tests/encode_webp_lossy.o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking encode_webp_lossy ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/encode_webp_lossy.o $(LDFLAGS) $(IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

webp-encode-lossy: $(APP_DIR)/encode_webp_lossy$(EXE_EXTENSION) ## Build encode_webp_lossy; used by tests/data/webp/verify_webp_rd.py

TEST_DATA_WEBP_RD := $(IMAGE_ROOT)/third_party/webp-rd

webp-rd: $(APP_DIR)/encode_webp_lossy$(EXE_EXTENSION) ## Fetch PNG corpus and gate lossy quality against cwebp -m 0 at matched size
	@$(CURDIR)/tools/oracle/fetch.sh webp-rd && \
	printf "\033[0;30;43m\n### WebP lossy RD (vs cwebp -m 0 at matched size) ###\033[0m\n\n" && \
	LD_LIBRARY_PATH="$(TEST_LD_PATH):$(LIB_INSTALL_PATH)/$(SUITE)" \
	GIMG_WEBP_ENCODE=$(APP_DIR)/encode_webp_lossy$(EXE_EXTENSION) \
		python3 $(CURDIR)/tests/data/webp/verify_webp_rd.py --corpus $(TEST_DATA_WEBP_RD)

.PHONY: webp-encode-lossy webp-rd

# The corpus is materialised out of the pinned image rather than fetched.
#
# bmpsuite's repository holds a generator, not the images, so "the corpus" is
# whatever `make` produced from that commit - which is a property of the
# machine that ran it until it is built somewhere pinned. It is built inside
# the image at the commit tools/oracle/VERSIONS names, and copied out here
# because this library's own decoder has to read the same files and does not
# run in there. Verified byte-identical to a host build of the same commit, 91
# files, when this was written.
BMPSUITE_DIR := $(IMAGE_ROOT)/tests/out/bmpsuite
BMPSUITE_OUT := $(IMAGE_ROOT)/tests/out/bmpsuite-sweep

bmpsuite: bmp-dump-raster ## Run the bmpsuite conformance sweep against the four pinned decoders
	@mkdir -p $(BMPSUITE_DIR) $(BMPSUITE_OUT)
	@printf '### Materialising the pinned bmpsuite corpus ###\n'
	@$(ORACLE_EXEC) --scratch "$(BMPSUITE_DIR)" bmpsuite -- \
		sh -c 'cd /opt/bmpsuite && cp -r g q b x "$$1"/' sh "$(BMPSUITE_DIR)"
	@python3 $(CURDIR)/tests/data/bmp/bmpsuite_sweep.py \
		--decoder $(APP_DIR)/dump_bmp_raster$(EXE_EXTENSION) \
		--suite $(if $(BMPSUITE),$(BMPSUITE),$(BMPSUITE_DIR)) \
		--out $(BMPSUITE_OUT)

####################################################################
# Oracles
####################################################################
#
# Every reference decoder this library is measured against is pinned into one
# container image and reached through tools/oracle/oracle-exec. See
# tools/oracle/containers/IMAGES for the pins. The argument for this library
# having an image at all is not the argument the other libraries had. Theirs
# was drift. Ours was absence:
#
#   An oracle can be correctly pinned and still absent, and absence is the
#   failure mode that reads as success.
#
# GHOTI_ORACLE_MODE=host runs this machine's own decoders instead, and says so
# in the line every gate prints. It is not a fallback: nothing selects it
# automatically, because a gate whose reference is not the one it names prints
# the same green line as one whose is.
# Read from containers/IMAGES, which every reference there shares, so the tag
# built here is the one oracle-exec looks for. It used to be written out
# without the localhost/ prefix: podman stores the two as one image, docker as
# two, so on a docker machine `make oracle-build` built an image oracle-exec
# never found.
ORACLE_IMAGE := $(shell awk -F'\t' '$$1 == "pillow" { print $$2; exit }' \
	tools/oracle/containers/IMAGES)
ORACLE_EXEC := tools/oracle/oracle-exec
ORACLE_ENGINE ?= docker
# The second references (Go and image-rs decoders) have an image of their own;
# tools/oracle/containers/second-refs/Containerfile says why.
ORACLE_SECOND_IMAGE := $(shell awk -F'\t' '$$1 == "goimage" { print $$2; exit }' \
	tools/oracle/containers/IMAGES)
ORACLE_SECOND_SOURCES := $(shell find tools/oracle/containers/second-refs -type f)

oracle-build: ## Build both pinned oracle images (every reference and corpus 'make oracle-verify' names)
	@printf '### Building %s ###\n' "$(ORACLE_IMAGE)"
	$(ORACLE_ENGINE) build -t $(ORACLE_IMAGE) \
		-f tools/oracle/containers/image-refs/Containerfile tools/oracle
	@$(MAKE) --no-print-directory oracle-build-second

oracle-build-second: ## Build the second-reference image (goimage, imagers) alone
	@printf '### Building %s ###\n' "$(ORACLE_SECOND_IMAGE)"
	$(ORACLE_ENGINE) build -t $(ORACLE_SECOND_IMAGE) \
		-f tools/oracle/containers/second-refs/Containerfile tools/oracle
	@$(MAKE) --no-print-directory oracle-verify

oracle-verify: ## Print which reference answers for each name, and at what version
	@python3 tools/oracle/oracle_env.py

# The three oracle tools are our sources compiled against the image's headers,
# inside the image, which is the property that makes them a pinned reference
# rather than a reference-shaped thing built against whatever this machine has.
# They are written into gitignored build/ directories that are mounted
# read-write for the compile; everything else the container sees is read-only.
JPEG_ORACLE_TOOLS := dump_jpeg_pixels_ref dump_jpeg_coef_ref

oracle-tools: ## Build the JPEG, GIF, BMP and TIFF oracle tools inside the image
	@mkdir -p tests/tools/jpeg-oracle/build tests/tools/gif-oracle/build \
		tests/tools/bmp-oracle/build tests/tools/tiff-oracle/build
	@for t in $(JPEG_ORACLE_TOOLS); do \
		printf '### Building oracle tool %s (in %s) ###\n' "$$t" "$(ORACLE_IMAGE)"; \
		$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/jpeg-oracle/build" \
			libjpeg -- gcc -O2 -g -std=c17 -Wall -Wextra \
			-o "$(CURDIR)/tests/tools/jpeg-oracle/build/$$t" \
			"$(CURDIR)/tests/tools/jpeg-oracle/$$t.c" -ljpeg || exit 1; \
	done
	@# ljdec is the odd one: the two above link Debian's libjpeg-turbo 2.1.5,
	@# which is what every eight-bit comparison here is measured against, and
	@# this one links the 3.0.4 built in the image, because it reads
	@# cinfo.data_precision and calls the 12- and 16-bit scanline entry points
	@# that 2.1.5 does not have. Its headers and static library live at
	@# GIMG_LJT_ROOT; before deb13-4 the image kept only the two binaries and
	@# this tool could be built against nothing but the host's libjpeg.
	@printf '### Building oracle tool ljdec (in %s) ###\n' "$(ORACLE_IMAGE)"
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/jpeg-oracle/build" \
		libjpeg12 -- sh -c 'gcc -O2 -g -std=c17 -Wall -Wextra -Werror \
			-o "$$1" "$$2" -I"$$GIMG_LJT_ROOT/include" \
			"$$GIMG_LJT_ROOT/lib/libjpeg.a"' sh \
		"$(CURDIR)/tests/tools/jpeg-oracle/build/ljdec" \
		"$(CURDIR)/tests/tools/jpeg-oracle/ljdec.c"
	@printf '### Building oracle tool dump_gif_pixels_giflib (in %s) ###\n' "$(ORACLE_IMAGE)"
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/gif-oracle/build" \
		giflib -- gcc -O2 -g -std=c17 -Wall -Wextra \
		-o "$(CURDIR)/tests/tools/gif-oracle/build/dump_gif_pixels_giflib" \
		"$(CURDIR)/tests/tools/gif-oracle/dump_gif_pixels_giflib.c" -lgif
	@printf '### Building oracle tool dump_bmp_pixels_bmplib (in %s) ###\n' "$(ORACLE_IMAGE)"
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/bmp-oracle/build" \
		bmplib -- sh -c 'gcc -O2 -g -std=c17 -Wall -Wextra -o "$$1" "$$2" \
			-I"$$BMPLIB_ROOT" -L"$$BMPLIB_ROOT/build" -lbmp' sh \
		"$(CURDIR)/tests/tools/bmp-oracle/build/dump_bmp_pixels_bmplib" \
		"$(CURDIR)/tests/tools/bmp-oracle/dump_bmp_pixels_bmplib.c"
	@printf '### Building oracle tool dump_tiff_pixels_libtiff (in %s) ###\n' "$(ORACLE_IMAGE)"
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/tiff-oracle/build" \
		libtiff -- gcc -O2 -g -std=c17 -Wall -Wextra -Werror \
		-o "$(CURDIR)/tests/tools/tiff-oracle/build/dump_tiff_pixels_libtiff" \
		"$(CURDIR)/tests/tools/tiff-oracle/dump_tiff_pixels_libtiff.c" -ltiff
	@printf '### Building oracle tool logluv_libtiff (in %s) ###\n' "$(ORACLE_IMAGE)"
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/tiff-oracle/build" \
		libtiff -- gcc -O2 -g -std=c17 -Wall -Wextra -Werror \
		-o "$(CURDIR)/tests/tools/tiff-oracle/build/logluv_libtiff" \
		"$(CURDIR)/tests/tools/tiff-oracle/logluv_libtiff.c" -ltiff -lm
	@# SGI LogLuv in every form, byte order and layout, written by libtiff:
	@# the sample set's three LogLuv files are all big-endian and stripped.
	@printf '### Writing the LogLuv variants with libtiff ###\n'
	@rm -rf tests/data/tiff-logluv && mkdir -p tests/data/tiff-logluv
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/data/tiff-logluv" \
		libtiff -- "$(CURDIR)/tests/tools/tiff-oracle/build/logluv_libtiff" \
		--write "$(CURDIR)/tests/data/tiff-logluv"
	@printf '### Building oracle tool make_fax_tiffs_libtiff (in %s) ###\n' "$(ORACLE_IMAGE)"
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/tools/tiff-oracle/build" \
		libtiff -- gcc -O2 -g -std=c17 -Wall -Wextra -Werror \
		-o "$(CURDIR)/tests/tools/tiff-oracle/build/make_fax_tiffs_libtiff" \
		"$(CURDIR)/tests/tools/tiff-oracle/make_fax_tiffs_libtiff.c" -ltiff
	@# The sample set's only two fax files are both one-dimensional Group 3
	@# with FillOrder 2, so Group 4, two-dimensional coding, byte-aligned
	@# rows and the other fill order have nothing in the corpus at all.
	@# libtiff writes them here instead: another encoder, which is the only
	@# thing that can surprise a decoder.
	@printf '### Writing the CCITT variants with libtiff ###\n'
	@rm -rf tests/data/tiff-fax && mkdir -p tests/data/tiff-fax
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/data/tiff-fax" \
		libtiff -- "$(CURDIR)/tests/tools/tiff-oracle/build/make_fax_tiffs_libtiff" \
		"$(CURDIR)/tests/data/tiff-fax"
	@# The libtiff sample corpus lives in the image, and the sweep that reads
	@# it runs on the host, so it is copied out here rather than mounted: a
	@# read-only mount of the image's own filesystem is not a thing the engine
	@# offers, and a corpus the comparison cannot open is a comparison that
	@# silently shrinks. tests/data/tiff-corpus is gitignored - the pin is the
	@# digest in tools/oracle/VERSIONS, not these bytes.
	@printf '### Copying the libtiffpic corpus out of %s ###\n' "$(ORACLE_IMAGE)"
	@rm -rf tests/data/tiff-corpus && mkdir -p tests/data/tiff-corpus
	@$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/data/tiff-corpus" \
		libtiffpic -- sh -c 'cp -R /opt/libtiffpic/. "$$1"' sh \
		"$(CURDIR)/tests/data/tiff-corpus"
	@# The depth series, read by ImageMagick rather than by libtiff.
	@#
	@# libtiff's RGBA reader refuses every depth outside 1, 2, 4, 8 and 16,
	@# so the sweep that corroborates this codec everywhere else is blind to
	@# exactly the depths that are hardest to get right - 6, 10, 12, 14, 24
	@# and 32, where a sample straddles byte boundaries. ImageMagick reads
	@# them through libtiff's scanline API and is the only reference here
	@# that can see them. Dumped as 16-bit RGBA so one comparison serves
	@# every depth.
	@printf '### Dumping the depth series with ImageMagick ###\n'
	@rm -rf tests/data/tiff-depth && mkdir -p tests/data/tiff-depth
	@if [ -d tests/data/tiff-corpus/depth ]; then \
		$(ORACLE_EXEC) --scratch "$(CURDIR)/tests/data/tiff-depth" \
			imagemagick -- sh -c 'cd "$$1" && for f in *.tif; do \
				case "$$f" in *palette*|*separated*) continue;; esac; \
				magick "$$f" -depth 16 "$$2/$$f.rgba" || exit 1; \
			done' sh "$(CURDIR)/tests/data/tiff-corpus/depth" \
			"$(CURDIR)/tests/data/tiff-depth"; \
	fi
	@printf '\033[0;32mOracle tools built against the pinned references.\033[0m\n'

.PHONY: oracle-build oracle-build-second oracle-verify oracle-tools

####################################################################
# What make test reads that git does not hold.
#
# Every one of these is pinned - a digest, a commit, or the oracle image's
# version - and produced by a script, so a fresh clone makes them rather than
# failing a gate for the want of them: the RFC 6386 text, the corpora
# tools/oracle/fetch.sh fetches, and everything `make oracle-tools` builds
# and writes inside the pinned image (the oracle tools, the libtiff sample
# set, the CCITT and LogLuv variants, the depth series). Nothing skips. A
# machine that cannot make them - no network, no container engine - fails
# here, saying which, rather than in a test that has nothing to read.
#
# The scripts keep what they already have, so this costs a few checks when
# everything is present. The oracle half is rebuilt when a pin or an oracle
# tool's source changes, or when one of its directories is gone.
####################################################################

ORACLE_INPUTS_STAMP := tests/out/.oracle-inputs
ORACLE_INPUT_DIRS := tests/data/tiff-corpus tests/data/tiff-fax \
	tests/data/tiff-logluv tests/data/tiff-depth
ORACLE_INPUT_SOURCES := tools/oracle/containers/IMAGES tools/oracle/VERSIONS \
	$(wildcard tests/tools/*-oracle/*.c) $(ORACLE_SECOND_SOURCES)

test-inputs: ## Fetch and generate everything make test reads that git does not hold
	@sh tools/webp/fetch.sh
	@sh tools/oracle/fetch.sh all
	@for d in $(ORACLE_INPUT_DIRS); do \
		[ -d "$$d" ] || rm -f $(ORACLE_INPUTS_STAMP); \
	done
	@$(MAKE) --no-print-directory $(ORACLE_INPUTS_STAMP)

$(ORACLE_INPUTS_STAMP): $(ORACLE_INPUT_SOURCES)
	@command -v $(ORACLE_ENGINE) >/dev/null 2>&1 || { \
		printf '\033[0;31m\n### No container engine (%s) ###\033[0m\n' \
			"$(ORACLE_ENGINE)" >&2; \
		printf 'make test compares against the references pinned in %s,\n' \
			"$(ORACLE_IMAGE)" >&2; \
		printf 'which needs podman or docker. Install one, or name it with\n' >&2; \
		printf 'ORACLE_ENGINE= (and GHOTI_CONTAINER_ENGINE= for oracle-exec).\n' >&2; \
		exit 1; }
	@$(ORACLE_ENGINE) image inspect $(ORACLE_IMAGE) >/dev/null 2>&1 || \
		$(MAKE) --no-print-directory oracle-build
	@# The second image is asked for its pin rather than only looked for: its
	@# tag stays put when containers/second-refs changes, and the pin carries
	@# the digest of those sources, so an image built from older ones is
	@# rebuilt here instead of being refused by every sweep that asks it.
	@python3 tools/oracle/oracle_env.py goimage imagers >/dev/null 2>&1 || \
		$(MAKE) --no-print-directory oracle-build-second
	@$(MAKE) --no-print-directory oracle-tools
	@mkdir -p $(@D) && touch $@

.PHONY: test-inputs

# The targets that list test-inputs beside $(TEST_GATES). Prerequisites have no
# order under -j, so in a fresh clone `make -j8 test` ran check-vp8-tables
# before tools/webp/fetch.sh had written third_party/rfc6386/rfc6386.txt, and
# the gate failed with "RFC 6386 is not here" while the fetch was still in
# flight. Order-only, and only for these goals: `make test-build` or a gate
# asked for by name still reads what is there and refuses, rather than
# fetching.
TEST_INPUTS_FIRST_GOALS := test test-quiet test-valgrind test-valgrind-quiet
ifneq ($(filter $(TEST_INPUTS_FIRST_GOALS),$(MAKECMDGOALS)),)
$(TEST_GATES): | test-inputs
endif

# The three oracle tools used to have a target each here, building them
# against this machine's headers into the same directories `oracle-tools` now
# writes to. They are gone rather than kept beside it, because a binary in
# tests/tools/*/build built against the host's libjpeg is indistinguishable
# from one built against the pinned 2.1.5 - it runs, it answers, and it answers
# for a version nothing records. A second resolution path that only in-tree
# builds exercise is one that silently rots, which is the same rule that
# forbids a sibling-checkout fallback for pkg-config.
#
# GHOTI_ORACLE_MODE=host still runs those binaries on this machine rather than
# in the image, which is how the two were diffed against each other; what it no
# longer does is build a second set nobody can tell apart.

# IJG v10 used to be built here, by a target that told you to fetch a tarball
# from ijg.org by hand into third_party/. It is in the pinned oracle image
# now, at the SHA-256 tools/oracle/VERSIONS names, and reachable as the
# reference `ijg10`:
#
#   tools/oracle/oracle-exec ijg10 -- /opt/jpeg-10/djpeg -pnm <file>
#
# Nothing compares against it yet, and IMAGES says why: measured over every
# fixture here it reads a strict subset of what libjpeg-turbo already reads,
# and disagrees with it on half of the overlap.

# PNG tests link the shared png_test_utils helper.
$(APP_DIR)/testPng_decode$(EXE_EXTENSION): $(OBJ_DIR)/tests/test_png_decode.o $(TEST_HELPER_OBJ) $(PNG_TEST_UTILS_OBJ) $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking testPng_decode Test ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/test_png_decode.o $(TEST_HELPER_OBJ) $(PNG_TEST_UTILS_OBJ) $(LDFLAGS) $(TESTFLAGS) $(IMAGELIBRARY) $(LDLIBS)

$(APP_DIR)/testPng_encode$(EXE_EXTENSION): $(OBJ_DIR)/tests/test_png_encode.o $(TEST_HELPER_OBJ) $(PNG_TEST_UTILS_OBJ) $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Linking testPng_encode Test ###\n"
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ_DIR)/tests/test_png_encode.o $(TEST_HELPER_OBJ) $(PNG_TEST_UTILS_OBJ) $(LDFLAGS) $(TESTFLAGS) $(IMAGELIBRARY) $(LDLIBS)

####################################################################
# Examples
####################################################################

# Pattern rule for example executables
# Links the archive, so it depends on the archive: naming only the shared
# library left nothing in the chain that builds the archive, so a clean tree
# could not build the examples at all.
#
# A $(CC) link, as the library's is, whose driver adds nothing after the
# archive: $(LDLIBS) goes last, as on every link (see LDLIBS).
$(APP_DIR)/examples/%$(EXE_EXTENSION): examples/%.c \
		$(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@printf "\n### Compiling Example: $* ###\n"
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ $< $(LDFLAGS) $(IMAGELIBRARY) $(LDLIBS)

####################################################################
# Commands
####################################################################

# General commands
.PHONY: clean clean-test-out cloc docs docs-pdf examples coverage check-symbols check-vp8-tables check-spec-fixtures
.PHONY: fuzz fuzz-clean fuzz-png fuzz-png-encode fuzz-jpeg fuzz-jpeg-encode fuzz-bmp fuzz-bmp-encode fuzz-gif fuzz-gif-encode fuzz-tiff fuzz-tiff-encode fuzz-ico fuzz-ico-encode fuzz-webp fuzz-webp-encode
.PHONY: fuzz-run-png_load fuzz-run-png_encode fuzz-run-jpeg_load fuzz-run-jpeg_encode
.PHONY: fuzz-run-bmp_load fuzz-run-bmp_encode fuzz-run-gif_load fuzz-run-gif_encode
.PHONY: fuzz-run-tiff_load fuzz-run-tiff_encode fuzz-run-ico_load fuzz-run-ico_encode
.PHONY: fuzz-run-webp_load fuzz-run-webp_encode
.PHONY: bmp-dump-raster ico-dump-raster bmpsuite resample-tool
# Release build commands
.PHONY: all install test test-build test-run test-verify test-run-check check-test-run check-tool-answers check-hardening check-link test-quiet test-asan test-asan-build test-asan-run test-ubsan test-valgrind test-valgrind-quiet test-verify-png test-verify-jpeg test-verify-bmp test-verify-gif test-verify-structure test-watch uninstall watch check-sanitizer-build
# Debug build commands
.PHONY: all-debug install-debug test-debug test-valgrind-debug test-watch-debug uninstall-debug watch-debug


watch: ## Watch the file directory for changes and compile the target
	@while true; do \
		make --no-print-directory all; \
		printf "\033[0;32m\n"; \
		printf "#########################\n"; \
		printf "# Waiting for changes.. #\n"; \
		printf "#########################\n"; \
		printf "\033[0m\n"; \
		inotifywait -qr -e modify -e create -e delete -e move src include tests Makefile --exclude '/\.'; \
		done

test-watch: ## Watch the file directory for changes and run the unit tests
	@while true; do \
		make --no-print-directory all; \
		make --no-print-directory test; \
		printf "\033[0;32m\n"; \
		printf "#########################\n"; \
		printf "# Waiting for changes.. #\n"; \
		printf "#########################\n"; \
		printf "\033[0m\n"; \
		inotifywait -qr -e modify -e create -e delete -e move src include tests Makefile --exclude '/\.'; \
		done

examples: ## Build all examples
examples: $(APP_DIR)/$(TARGET) $(EXAMPLES)
	@printf "\033[0;32m\n"
	@printf "############################\n"
	@printf "### Examples built       ###\n"
	@printf "############################\n"
	@printf "\033[0m\n"
	@printf "Examples are available in: $(APP_DIR)/examples/\n"
	@printf "\n"
	@printf "\033[0;33mTo run examples:\033[0m\n"
ifeq ($(OS_NAME), Linux)
	@printf "  Linux: Set LD_LIBRARY_PATH to include the library directory:\n"
	@printf "    export LD_LIBRARY_PATH=\"$(APP_DIR):$$LD_LIBRARY_PATH\"\n"
	@printf "    $(APP_DIR)/examples/example\n"
else ifeq ($(OS_NAME), Mac)
	@printf "  macOS: Set DYLD_LIBRARY_PATH to include the library directory:\n"
	@printf "    export DYLD_LIBRARY_PATH=\"$(APP_DIR):$$DYLD_LIBRARY_PATH\"\n"
	@printf "    $(APP_DIR)/examples/example\n"
else ifeq ($(OS_NAME), Windows)
	@printf "  Windows (MSYS2): The DLL must be in the same directory or in PATH.\n"
	@printf "  Option 1 - Run from the library directory:\n"
	@printf "    cd $(APP_DIR)\n"
	@printf "    ./examples/example$(EXE_EXTENSION)\n"
	@printf "  Option 2 - Add library directory to PATH:\n"
	@printf "    export PATH=\"$(APP_DIR):$$PATH\"\n"
	@printf "    $(APP_DIR)/examples/example$(EXE_EXTENSION)\n"
	@printf "  Option 3 - Copy DLL to example directories:\n"
	@printf "    cp $(APP_DIR)/$(TARGET) $(APP_DIR)/examples/\n"
	@printf "    Then run: $(APP_DIR)/examples/example$(EXE_EXTENSION)\n"
endif
	@printf "\n"

# So tests can load image lib and its dependency (e.g. compress for PNG), plus
# compress's own dependency on cutil. cutil's build tree has no release/debug
# component, so only the leading OS component of BUILD applies to it.
TEST_LD_PATH := $(APP_DIR):$(LIB_INSTALL_PATH)/$(SUITE)

####################################################################
# Symbol namespace check
####################################################################

# The only instrument that sees a strict-aliasing violation.
#
# Measured on gcc 14.2 with this library's own sanitizer flags, one defect per
# program: heap-use-after-free, stack-buffer-overflow, signed integer overflow
# and float-to-int overflow are caught at every -O, and a strict-aliasing
# violation at none of them - an instrumented build of one the optimizer
# actually exploits still prints the wrong answer and reports nothing.  So
# there is no runtime gate for this class and there is not going to be one.
#
# It found six real violations in jpeg_entropy.c, all one idiom: an array of
# typed pointers cast wholesale to const void * const *, where the element
# conversion is legal and the array conversion is not.  Nothing stops a
# seventh, which is what this exists for.
#
# -fstrict-aliasing IS LOAD-BEARING, and the -O level is not.  Measured, all
# on the planted violation below:
#
#                      explicit -fstrict-aliasing   gcc default
#   -O0 / -O1                    warns                 silent
#   -O2 / -O3 / -Os              warns                 warns
#   no -O at all                 warns                 silent
#
# -Wstrict-aliasing reports nothing while -fno-strict-aliasing is in effect,
# and that is what gcc defaults to below -O2.  So the level appears to matter
# and does not: what matters is that the flag is on, and this passes it
# explicitly, which is why -fsyntax-only with no optimization still sees
# everything.  Dropping -fstrict-aliasing would make this gate silent at any
# level, and silent reads as clean - which is what the planted control below
# is for.  It is checked on every run rather than trusted.
#
# The sweep compiles the library's own sources, so it defines GIMG_BUILD as
# the library build does. Without it, on Windows every exported definition
# meets a dllimport declaration and the sweep fails to compile at all; on
# Linux GIMG_BUILD changes nothing.
ALIAS_FLAGS := -std=c17 -O2 -fstrict-aliasing -fsyntax-only -Wstrict-aliasing=1
#
# -Wstrict-aliasing is GCC's. clang accepts the flag and warns about nothing, so
# under `make CC=clang` the planted control below found the gate blind and
# test-build failed there for a reason that had nothing to do with the code.
# A violation is a property of the source, not of the compiler that builds it,
# so a clang build runs this sweep with GCC (ALIAS_CC: gcc when CC is clang,
# CC otherwise). A machine with clang and no GCC fails the control, loudly, as
# it should: it has no instrument for this.
ALIAS_CC ?= $(if $(findstring clang,$(CC_IDENTITY)),gcc,$(CC))

check-aliasing: ## Fail on a strict-aliasing violation; no sanitizer sees these
	@printf "\n### Checking strict aliasing ###\n"
	@files='$(SOURCES)'; \
	if [ -z "$$files" ]; then \
		printf "\033[0;31m### check-aliasing swept no files at all ###\033[0m\n" >&2; \
		printf "SOURCES is empty, so this gate proved nothing.\n" >&2; \
		exit 1; \
	fi; \
	tmp=$$(mktemp -d) || exit 1; \
	trap 'rm -rf "$$tmp"' EXIT INT TERM; \
	printf '#include <stdint.h>\nint32_t probe(float *f){int32_t *p=(int32_t *)f; *f=1.0f; return *p;}\n' > $$tmp/plant.c; \
	if ! $(ALIAS_CC) $(ALIAS_FLAGS) $$tmp/plant.c 2>&1 | grep -q 'strict-aliasing'; then \
		printf "\033[0;31m### check-aliasing is blind ###\033[0m\n" >&2; \
		printf "A planted type-punning violation produced no warning, so a clean\n" >&2; \
		printf "sweep below would mean nothing. ALIAS_FLAGS must keep\n" >&2; \
		printf "%s\n" "-fstrict-aliasing; the -O level is not what this depends on." >&2; \
		exit 1; \
	fi; \
	if ! $(ALIAS_CC) $(ALIAS_FLAGS) -DGIMG_BUILD $(INCLUDE) $$files > $$tmp/out 2>&1; then \
		printf "\033[0;31m### check-aliasing could not look ###\033[0m\n" >&2; \
		printf "The sweep failed to compile, so it found nothing for the wrong\n" >&2; \
		printf "reason. This is not the same as finding nothing:\n\n" >&2; \
		head -20 $$tmp/out >&2; \
		exit 1; \
	fi; \
	found=$$(grep -E 'warning:.*strict-aliasing' $$tmp/out || true); \
	if [ -n "$$found" ]; then \
		printf "\033[0;31m### Strict-aliasing violations ###\033[0m\n" >&2; \
		printf "%s\n" "$$found" >&2; \
		printf "\nNo sanitizer detects these at any -O. Convert element by element\n" >&2; \
		printf "rather than casting an array of T * to an array of void *.\n" >&2; \
		exit 1; \
	fi; \
	printf "  %s sources, no strict-aliasing violations (%s)\n" "$$(printf '%s\n' $$files | wc -l)" '$(ALIAS_CC)'

check-symbols: ## Fail if any exported symbol lacks the version namespace
check-symbols: $(APP_DIR)/$(TARGET)
ifeq ($(OS_NAME), Linux)
# mangle_path is gcov's, not ours: a --coverage build links it into the library
# and it is the only symbol libgcov exports whose name does not begin with an
# underscore, so it is the only one the '^_' filter below misses. Without this
# line `make coverage` fails here - after the instrumented build and before the
# clean that would undo it - leaving instrumented objects that a later plain
# `make` silently links.
	@leaked=$$(nm -D --defined-only $(APP_DIR)/$(TARGET) \
		| awk '$$2 ~ /^[TDBR]$$/ {print $$3}' \
		| grep -v '^$(LIBVER_SYMBOL)_' | grep -v '^_' \
		| grep -v '^mangle_path$$' || true); \
	if [ -n "$$leaked" ]; then \
		printf "\033[0;31m\n### Exported symbols missing the $(LIBVER_SYMBOL)_ namespace ###\033[0m\n" >&2; \
		printf "%s\n" "$$leaked" >&2; \
		printf "\nEach needs a '#define <name> GHOTIIO_IMAGE(<name>)' line in namespace.h.\n" >&2; \
		exit 1; \
	fi
	@unexported=$$(find include -name '*.h' -exec awk '/^#if DOXYGEN/{d=1} d==0 && /^[a-z_][A-Za-z0-9_ ]*\**[[:space:]]*gimg_[a-z0-9_]+[[:space:]]*\(/{print FILENAME": "$$0} /^#endif/{d=0}' {} + \
		| grep -vE 'typedef|static inline' || true); \
	if [ -n "$$unexported" ]; then \
		printf "\033[0;31m\n### Public declarations without GIMG_API ###\033[0m\n" >&2; \
		printf "%s\n" "$$unexported" >&2; \
		printf "\nThese are hidden in the shared library. The tests link the archive and\n" >&2; \
		printf "would not notice; a consumer gets an undefined reference.\n" >&2; \
		exit 1; \
	fi
	@undata=$$(find include -name '*.h' -exec grep -nE '^[[:space:]]*extern[[:space:]]+[^"(]*;' {} + || true); \
	data=$$(find include -name '*.h' -exec cat {} + | grep -cE '^GIMG_API_DATA extern [^(]*;' || true); \
	if [ -n "$$undata" ]; then \
		printf "\033[0;31m\n### Public variables declared without GIMG_API_DATA ###\033[0m\n" >&2; \
		printf "%s\n" "$$undata" >&2; \
		printf "\nA program that links the DLL must import a variable (dllimport):\n" >&2; \
		printf "declared plain extern it is found only by MinGW's auto-import, and\n" >&2; \
		printf "by MSVC not at all. Declare it 'GIMG_API_DATA extern ...;'.\n" >&2; \
		exit 1; \
	fi; \
	if [ "$$data" -eq 0 ]; then \
		printf "\033[0;31m\n### check-symbols found no exported variable ###\033[0m\n" >&2; \
		printf "The pattern read no 'GIMG_API_DATA extern' declaration from include/,\n" >&2; \
		printf "so the check above would pass having looked at nothing.\n" >&2; \
		exit 1; \
	fi; \
	printf "  %s public variables, each declared with GIMG_API_DATA\n" "$$data"
	@types=$$(find include -name '*.h' ! -name namespace.h -exec cat {} + \
		| sed -nE -e 's/^\} *(GIMG_[A-Za-z0-9_]+);.*/\1/p' \
			-e 's/^typedef [^;(]*[ *](GIMG_[A-Za-z0-9_]+);.*/\1/p' \
			-e 's/^typedef [^;(]*\(\*(GIMG_[A-Za-z0-9_]+)\).*/\1/p' \
		| sort -u); \
	if [ -z "$$types" ]; then \
		printf "\033[0;31m\n### check-symbols found no public type names ###\033[0m\n" >&2; \
		printf "The patterns read no typedef from include/, so the type check below\n" >&2; \
		printf "would pass having looked at nothing.\n" >&2; \
		exit 1; \
	fi; \
	untyped=$$(for t in $$types; do \
		grep -q "^#define $$t GHOTIIO_IMAGE($$t)$$" include/ghoti.io/image/namespace.h || echo "$$t"; \
	done); \
	if [ -n "$$untyped" ]; then \
		printf "\033[0;31m\n### Public types missing the version namespace ###\033[0m\n" >&2; \
		printf "%s\n" "$$untyped" >&2; \
		printf "\nA type leaves no symbol for the check above to see, so it is checked\n" >&2; \
		printf "here. Each needs a '#define <name> GHOTIIO_IMAGE(<name>)' line in\n" >&2; \
		printf "namespace.h, so that two versions whose structs differ in layout\n" >&2; \
		printf "cannot be taken for one type (C++ mangles the type's name into\n" >&2; \
		printf "every function that takes it).\n" >&2; \
		exit 1; \
	fi; \
	printf "  %s public types, each in the namespace\n" "$$(printf '%s\n' $$types | wc -l)"
	@split=$$(nm -D --undefined-only $(APP_DIR)/$(TARGET) \
		| awk '{print $$2}' | grep '^$(LIBVER_SYMBOL)_' || true); \
	if [ -n "$$split" ]; then \
		printf "\033[0;31m\n### Renamed but undefined - a split symbol ###\033[0m\n" >&2; \
		printf "%s\n" "$$split" >&2; \
		printf "\nA translation unit referenced the namespaced name while the one that\n" >&2; \
		printf "defines it did not see the rename - usually an internal header that\n" >&2; \
		printf "declares or defines something without including macros.h first.\n" >&2; \
		exit 1; \
	fi
	@# A library must not end its host's process: every failure is a result
	@# the caller sees. Read from the built library's imports, so an assert()
	@# (live, since nothing defines NDEBUG), an abort() or an exit() is seen
	@# wherever it came from - a header's inline function included. glibc's
	@# own stack-protector and fortify handlers end the process on memory
	@# corruption, and are not these names.
	@undef=$$(nm -D --undefined-only $(APP_DIR)/$(TARGET) | awk '{print $$2}' | sed 's/@.*//'); \
	n=$$(printf '%s\n' $$undef | grep -c . || true); \
	if [ "$$n" -eq 0 ]; then \
		printf "\033[0;31m\n### check-symbols read no imported symbol ###\033[0m\n" >&2; \
		printf "The library imports nothing it could be seen calling, so the check\n" >&2; \
		printf "for abort(), exit() and assert() below would pass having looked at nothing.\n" >&2; \
		exit 1; \
	fi; \
	ends=$$(printf '%s\n' $$undef | grep -xE 'abort|exit|_exit|_Exit|quick_exit|__assert_fail|__assert_perror_fail|__assert|__assert2|_assert|_wassert|raise' || true); \
	if [ -n "$$ends" ]; then \
		printf "\033[0;31m\n### The library can end its caller's process ###\033[0m\n" >&2; \
		printf "%s\n" "$$ends" >&2; \
		printf "\nIt imports these, so some path in it calls abort(), exit() or assert().\n" >&2; \
		printf "Return a GIMG_Result instead (GIMG_ERR_INTERNAL for a broken invariant),\n" >&2; \
		printf "or show that the condition cannot arise and take the call out.\n" >&2; \
		exit 1; \
	fi; \
	printf "  %s imported symbols, none of them abort, exit or assert\n" "$$n"
	@# The floating-point functions are libs/math's (see MATH_PC). Read from the
	@# imports, so a call the compiler made on its own is seen too: GCC turns a
	@# sin and a cos of one argument into sincos, which no source names.
	@undef=$$(nm -D --undefined-only $(APP_DIR)/$(TARGET) | awk '{print $$2}' | sed 's/@.*//'); \
	libm=$$(printf '%s\n' $$undef | grep -xE '$(LIBM_FUNCTIONS_RE)' || true); \
	if [ -n "$$libm" ]; then \
		printf "\033[0;31m\n### The library calls libm ###\033[0m\n" >&2; \
		printf "%s\n" "$$libm" >&2; \
		printf "\nCall the gmath_ function of the same name from ghoti.io/math instead,\n" >&2; \
		printf "so every target computes the result with the same code.\n" >&2; \
		exit 1; \
	fi; \
	printf "  no <math.h> function among them\n"
	@nomacros=$$(find include src -name '*.h' \
		! -name 'libver.h' ! -name 'libver_gen.h' ! -name 'namespace.h' ! -name 'macros.h' \
		-exec grep -L '#include <ghoti.io/image/macros.h>' {} + || true); \
	if [ -n "$$nomacros" ]; then \
		printf "\033[0;31m\n### Headers that do not include macros.h ###\033[0m\n" >&2; \
		printf "%s\n" "$$nomacros" >&2; \
		printf "\nEvery header must include <ghoti.io/image/macros.h> before it declares\n" >&2; \
		printf "anything, so that the renames in namespace.h are already in effect. A\n" >&2; \
		printf "header that skips it can name a type before that type has been renamed,\n" >&2; \
		printf "producing two different types under one spelling.\n" >&2; \
		exit 1; \
	fi
	@badguards=$$(find include src -name '*.h' \
		-exec awk 'FNR==1{d=0} !d && /^#ifndef/{print $$2; d=1}' {} + \
		| awk '$$1 !~ /^GHOTI_IO_GIMG_/ {print $$1}' || true); \
	if [ -n "$$badguards" ]; then \
		printf "\033[0;31m\n### Include guards with the wrong prefix ###\033[0m\n" >&2; \
		printf "%s\n" "$$badguards" >&2; \
		printf "\nGuards mirror the path: GHOTI_IO_GIMG_<PATH>_H. A guard without the\n" >&2; \
		printf "library token is one rename away from colliding with another library's.\n" >&2; \
		exit 1; \
	fi
	@dupguards=$$(find include src -name '*.h' \
		-exec awk 'FNR==1{d=0} !d && /^#ifndef/{print $$2; d=1}' {} + \
		| sort | uniq -d || true); \
	if [ -n "$$dupguards" ]; then \
		printf "\033[0;31m\n### Headers sharing an include guard ###\033[0m\n" >&2; \
		printf "%s\n" "$$dupguards" >&2; \
		printf "\nTwo headers with one guard means whichever is included second is\n" >&2; \
		printf "silently empty. Guards mirror the path: GHOTI_IO_GIMG_<PATH>_H.\n" >&2; \
		exit 1; \
	fi
	@# C17 5.1.1.2: a source file that is not empty shall end in a new-line.
	@# GCC says nothing; clang -pedantic-errors refuses the file, which is how
	@# jpeg_entropy.c was found. Swept here so no compiler has to be the one.
	@noeol=$$(find include src -name '*.[ch]' | while read -r f; do \
		if [ -s "$$f" ] && [ -n "$$(tail -c 1 "$$f")" ]; then printf '%s\n' "$$f"; fi; \
	done); \
	if [ -n "$$noeol" ]; then \
		printf "\033[0;31m\n### Sources that do not end in a newline ###\033[0m\n" >&2; \
		printf "%s\n" "$$noeol" >&2; \
		printf "\nC17 requires one (5.1.1.2), and clang -pedantic-errors refuses the file.\n" >&2; \
		exit 1; \
	fi
	@printf "\033[0;32mEvery exported symbol carries the $(LIBVER_SYMBOL)_ namespace.\033[0m\n"
	@printf "\033[0;32mEvery public declaration carries GIMG_API.\033[0m\n"
	@printf "\033[0;32mEvery header includes macros.h.\033[0m\n"
	@printf "\033[0;32mEvery include guard is unique and correctly prefixed.\033[0m\n"
	@printf "\033[0;32mEvery source ends in a newline.\033[0m\n"
	@printf "\033[0;32mNothing in the library can end its caller's process.\033[0m\n"
else
	@printf "check-symbols: skipped (Linux only)\n"
endif

# The hardening flags above, read back from the library they built: a flag the
# compiler or the linker took and did nothing with looks exactly like one that
# worked, and so does a flag lost from a variable. On ELF it requires
#   - a PT_GNU_RELRO segment and BIND_NOW (-z relro, -z now);
#   - a reference to __stack_chk_fail (-fstack-protector-strong), or on
#     32-bit x86 to __stack_chk_fail_local, the hidden stub PIC code calls;
#   - a reference to at least one glibc checked call, __*_chk, when the
#     library was optimized (_FORTIFY_SOURCE; BUILD=debug builds without it).
# -fstack-clash-protection and -fcf-protection leave nothing this reads
# reliably: the probes are ordinary instructions, and the CET property note is
# kept only when every object linked has it, startup files included, so its
# absence says something about the toolchain rather than about these flags.
# Both are in the flag stamp, which is where they are seen. Elsewhere this
# reports that it did not look.
check-hardening: ## Fail if the built library lacks RELRO, BIND_NOW, the stack canary or fortified calls, or links accept a library named too early
check-hardening: $(APP_DIR)/$(TARGET)
ifeq ($(OS_NAME), Linux)
	@printf "\n### Checking the library's hardening ###\n"
	@so='$(APP_DIR)/$(TARGET)'; bad=0; \
	command -v readelf >/dev/null 2>&1 || { printf 'check-hardening: readelf is required\n' >&2; exit 1; }; \
	dyn=$$(readelf -d -W "$$so") || exit 1; \
	seg=$$(readelf -l -W "$$so") || exit 1; \
	sym=$$(readelf --dyn-syms -W "$$so") || exit 1; \
	allsym=$$(readelf -s -W "$$so") || exit 1; \
	if printf '%s\n' "$$seg" | grep -q 'GNU_RELRO'; then printf '  PT_GNU_RELRO present\n'; \
	else printf '  no PT_GNU_RELRO segment (-Wl,-z,relro)\n' >&2; bad=1; fi; \
	if printf '%s\n' "$$dyn" | grep -E -q '\(BIND_NOW\)|\(FLAGS\).*BIND_NOW|\(FLAGS_1\).*NOW'; then printf '  BIND_NOW set\n'; \
	else printf '  BIND_NOW not set (-Wl,-z,now)\n' >&2; bad=1; fi; \
	if printf '%s\n' "$$allsym" | grep -E -q ' (UND|[0-9]+) __stack_chk_fail(_local)?(@| |$$)'; then printf '  calls __stack_chk_fail\n'; \
	else printf '  no reference to __stack_chk_fail (-fstack-protector-strong)\n' >&2; bad=1; fi; \
	chk=$$(printf '%s\n' "$$sym" | awk '$$7 == "UND" && $$8 ~ /^__[a-z0-9_]+_chk(@|$$)/ {sub(/@.*/, "", $$8); print $$8}' | sort -u); \
	if [ '$(OPT_CFLAGS)' != -O0 ]; then \
		if [ -n "$$chk" ]; then printf '  %s fortified calls: %s\n' "$$(printf '%s\n' $$chk | wc -l | tr -d ' ')" "$$(printf '%s ' $$chk)"; \
		else printf '  no __*_chk reference in an optimized build (-D_FORTIFY_SOURCE=3)\n' >&2; bad=1; fi; \
	else \
		printf '  compiled at -O0 (BUILD=debug), which leaves _FORTIFY_SOURCE out: not required\n'; \
	fi; \
	: "--as-needed is not in the library to be read back, so a probe is linked \
	   with this make's flags: -lm named before the object that calls cos() \
	   must be refused, and the same link in order must pass (the control)."; \
	tmp=$$(mktemp -d) || exit 1; \
	trap 'rm -rf "$$tmp"' EXIT INT TERM; \
	printf '#include <math.h>\nint main(int c, char ** v) {\n  (void)v;\n  return (int)cos((double)c);\n}\n' > "$$tmp/p.c"; \
	if ! $(CC) $(CFLAGS) -c "$$tmp/p.c" -o "$$tmp/p.o" > "$$tmp/log" 2>&1 || \
		! $(CC) $(CFLAGS) -o "$$tmp/in-order" "$$tmp/p.o" $(LDFLAGS) -lm >> "$$tmp/log" 2>&1; then \
		printf '  the link-order probe did not link in order:\n' >&2; sed 's/^/    /' "$$tmp/log" >&2; bad=1; \
	elif $(CC) $(CFLAGS) -o "$$tmp/early" $(LDFLAGS) -lm "$$tmp/p.o" > "$$tmp/log" 2>&1; then \
		printf '  a link naming -lm before the object that needs it succeeded (-Wl,--as-needed)\n' >&2; bad=1; \
	else printf '  a library named before what needs it is refused (--as-needed)\n'; fi; \
	if [ "$$bad" != 0 ]; then \
		printf '\033[0;31m### %s is missing hardening its flags ask for ###\033[0m\n' "$$so" >&2; exit 1; fi; \
	printf '\033[0;32mThe library carries RELRO, BIND_NOW, the stack canary and the fortified calls its flags ask for, and links refuse a library named too early.\033[0m\n'
else
	@printf "check-hardening: not looked at (it reads ELF; this is $(OS_NAME))\n"
endif

# What the C links name. The library and the examples are C, and a NEEDED
# libstdc++ in either is a C++ runtime loaded by every program that uses them
# for nothing (it came from a -lstdc++ in LDFLAGS, then LDLIBS, and from linking
# the library with $(CXX)). Neither needs libm: the floating point is
# libs/math's, so that every target computes it with the same code, and a
# NEEDED libm means something calls it again (check-symbols names the
# function). readelf reads each one back.
check-link: ## Fail if the library or an example needs libstdc++ or libm
check-link: $(APP_DIR)/$(TARGET) $(EXAMPLES)
ifeq ($(OS_NAME), Linux)
	@printf "\n### Checking what the C links name ###\n"
	@command -v readelf >/dev/null 2>&1 || { printf 'check-link: readelf is required\n' >&2; exit 1; }; \
	bad=0; \
	for f in $(APP_DIR)/$(TARGET) $(EXAMPLES); do \
		dyn=$$(readelf -d -W "$$f") || exit 1; \
		if printf '%s\n' "$$dyn" | grep -q '(NEEDED).*\[libstdc++'; then \
			printf '  %s needs libstdc++, and it is C\n' "$$f" >&2; bad=1; \
		elif printf '%s\n' "$$dyn" | grep -q '(NEEDED).*\[libm\.so'; then \
			printf '  %s needs libm, where libs/math is to supply it\n' "$$f" >&2; bad=1; \
		else printf '  %s: no libstdc++, no libm\n' "$$(basename "$$f")"; fi; \
	done; \
	if [ "$$bad" != 0 ]; then \
		printf '\033[0;31m### a C link names libstdc++ or libm ###\033[0m\n' >&2; exit 1; fi; \
	printf '\033[0;32mThe library and the examples need neither libstdc++ nor libm.\033[0m\n'
else
	@printf "check-link: not looked at (it reads ELF; this is $(OS_NAME))\n"
endif

# The committed include is what the library compiles. This fails when it is
# not byte-identical to what tools/webp/gen_vp8_tables.py emits from the
# pinned RFC 6386 text, which is how a hand edit of the numbers is caught.
check-spec-fixtures: ## Fail if a committed spec-derived fixture is not what its generator writes
# The GIF fixtures whose expectations come from GIF89a (tests/data/gif/spec_*)
# are committed, and the test compares the decoder with the committed
# expectations - so a generator changed without regenerating, or a fixture
# edited by hand, would leave the test checking something nobody wrote down.
# The generator imports nothing but the standard library and rebuilds every
# file in memory with --check.
	@if ! command -v python3 >/dev/null 2>&1; then \
		printf "\033[0;31m\n### python3 is required to check the spec fixtures ###\033[0m\n" >&2; \
		exit 1; \
	fi; \
	if ! python3 -I $(CURDIR)/tests/data/gif/generate_spec.py --check; then \
		printf "\033[0;31m\n### The committed GIF spec fixtures are stale ###\033[0m\n" >&2; \
		printf "Regenerate with:\n  python3 -I tests/data/gif/generate_spec.py\n" >&2; \
		exit 1; \
	fi

check-vp8-tables: ## Fail if the VP8 tables are not what the RFC 6386 generator produces
	@rfc=$(CURDIR)/third_party/rfc6386/rfc6386.txt; \
	if [ ! -f "$$rfc" ]; then \
		printf "\033[0;31m\n### RFC 6386 is not here ###\033[0m\n" >&2; \
		printf "The VP8 coefficient tables are generated from that text.\n" >&2; \
		printf "Fetch it with:\n  tools/webp/fetch.sh\n" >&2; \
		exit 1; \
	fi; \
	if ! command -v python3 >/dev/null 2>&1; then \
		printf "\033[0;31m\n### python3 is required to check the VP8 tables ###\033[0m\n" >&2; \
		exit 1; \
	fi; \
	tmp=$$(mktemp -d) || exit 1; \
	trap 'rm -rf "$$tmp"' EXIT; \
	if ! python3 $(CURDIR)/tools/webp/gen_vp8_tables.py --rfc "$$rfc" --out "$$tmp" >"$$tmp/err" 2>&1; then \
		printf "\033[0;31m\n### The VP8 table generator failed ###\033[0m\n" >&2; \
		cat "$$tmp/err" >&2; \
		exit 1; \
	fi; \
	if ! diff -u $(CURDIR)/src/codec/webp/webp_vp8_proba.inc "$$tmp/webp_vp8_proba.inc" >"$$tmp/diff" 2>&1; then \
		printf "\033[0;31m\n### The committed VP8 tables are stale ###\033[0m\n" >&2; \
		head -40 "$$tmp/diff" >&2; \
		printf "\nRegenerate with:\n  tools/webp/gen_vp8_tables.py\n" >&2; \
		exit 1; \
	fi; \
	printf "\033[0;32mVP8 tables are byte-identical to the RFC 6386 generator.\033[0m\n"

# make test is three steps, and the last two can be run on their own:
#
#   make test-build   builds the library, every test program and tool, and runs
#                     the gates that read only the tree and the compiler
#                     (TEST_GATES). It needs no container engine and runs no
#                     test.
#   make test-inputs  fetches and generates what the tests read that git does
#                     not hold; its oracle half needs a container engine.
#   make test-run     runs every test program and every verifier against what
#                     test-build built, after test-inputs. It compiles nothing.
#
# test-run is for a machine that has the container engine the oracles need but
# not the compiler under test: build where that compiler is (a build
# container, say), then run on the other machine over the same tree at the same
# path - the test programs carry absolute paths to their data, and an rpath to
# PREFIX. Replaying the output of `make -n test` there does not do this: every
# object depends on the flag stamp, whose rule always runs, so -n lists every
# compile and link, and running that list rebuilds the tree with the second
# machine's compiler, after which nothing says the binaries that ran are not
# the ones that were built.
#
# So test-run refuses, before it runs anything, when
#   - this BUILD has no flag stamp (test-build never ran);
#   - the library, a test program or a tool it runs is missing;
#   - one of those is older than the stamp: it was built under other flags or
#     another compiler and has not been rebuilt since;
#   - the compiler the stamp records is not the one expected. By default that is
#     the compiler this make would use ($(CC) and $(CXX): the first line of
#     --version and the target). TEST_COMPILER=TEXT instead requires TEXT in
#     both recorded identities, for the case above, where the machine running
#     the tests has a different compiler on purpose:
#         make test-run PREFIX=... TEST_COMPILER='(GCC) 16.2.0'
# It does not compare sources with binaries: it runs what was built.
# The examples are among them: they are the one C link here, and nothing built
# them, so a link order that broke them (see LDLIBS) went unseen.
TEST_RUN_ARTIFACTS := $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) \
	$(APP_DIR)/resample_tool$(EXE_EXTENSION) $(APP_DIR)/dump_ico_raster$(EXE_EXTENSION) \
	$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) $(EXAMPLES)
TEST_COMPILER ?=

# The check is tools/test-run-check.sh; check-test-run below puts it in front
# of a scratch stamp to show each refusal firing.
define check-test-build
@sh tools/test-run-check.sh '$(FLAGS_STAMP)' '$(CC) = $(CC_IDENTITY)' \
	'$(CXX) = $(CXX_IDENTITY)' '$(subst ','"'"',$(TEST_COMPILER))' \
	$(TEST_RUN_ARTIFACTS)
endef

# Two knobs for running what another machine built, both empty by default:
#
#   TEST_LAUNCHER  a command put in front of every test program, for a build
#                  this machine cannot execute directly (an emulator, say:
#                  TEST_LAUNCHER='qemu-s390x -L /usr/s390x-linux-gnu').
#   TEST_TOOL_DIR  where the verifiers find resample_tool, dump_ico_raster and
#                  dump_webp_raster (default the build's apps directory): a
#                  directory of stand-ins that run the built ones under the same
#                  launcher, or that answer for them from a run elsewhere.
#
# The verifiers are the same scripts either way, reading the files the test
# programs wrote; neither knob changes what is compared.
TEST_LAUNCHER ?=
TEST_TOOL_DIR ?= $(APP_DIR)

# The two halves of the recipe test and test-run share: every test program,
# then every verifier.
define run-test-programs
@mkdir -p $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) $(TEST_OUT_ICO) $(TEST_OUT_WEBP)
@failed=""; \
for test_exe in $(TEST_EXECUTABLES); do \
	test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
	printf "\033[0;30;43m\n"; \
	printf "############################\n"; \
	printf "### Running %s tests ###\n" "$$test_name"; \
	printf "############################"; \
	printf "\033[0m\n\n"; \
	GIMG_IMAGE_ROOT="$(IMAGE_ROOT)" LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(TEST_LAUNCHER) $$test_exe --gtest_brief=1 || failed="$$failed $$test_name"; \
done; \
if [ -n "$$failed" ]; then printf '\n### Failing suites:%s ###\n' "$$failed" >&2; exit 1; fi
$(call run-examples,)
endef

# Each example, run where what it writes is test output rather than a build
# file, and then what it printed and wrote checked: an example that builds and
# then fails is as broken as one that does not build, and one that exits 0
# having written the wrong picture is broken too. tests/data/verify_examples.py
# reads the APNG with zlib alone (its own reading of the PNG and APNG
# specifications) and compares every composited frame with the animation the
# example describes. What an earlier run left is deleted first, so a stale
# file cannot pass for a new one. $(1) non-empty prints one line per example
# (test-quiet) instead of its output.
define run-examples
@mkdir -p $(TEST_OUT_ROOT)/examples
@rm -f $(TEST_OUT_ROOT)/examples/*.out $(TEST_OUT_ROOT)/examples/*.png
@for example in $(abspath $(EXAMPLES)); do \
	name=$$(basename $$example $(EXE_EXTENSION)); \
	[ -n "$(1)" ] || printf "\n### Running example %s ###\n" "$$name"; \
	if (cd $(TEST_OUT_ROOT)/examples && LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(TEST_LAUNCHER) $$example > $$name.out); then \
		if [ -n "$(1)" ]; then printf "%-30s %8s %10s \033[0;32mPASS\033[0m\n" "example $$name" - -; \
		else cat $(TEST_OUT_ROOT)/examples/$$name.out; fi; \
	else \
		cat $(TEST_OUT_ROOT)/examples/$$name.out; \
		printf "\033[0;31mexample %s failed\033[0m\n" "$$name" >&2; exit 1; \
	fi; \
done
@python3 $(CURDIR)/tests/data/verify_examples.py $(TEST_OUT_ROOT)/examples '$(VERSION_STRING)'
endef

define run-verifiers
@mkdir -p $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) $(TEST_OUT_ICO) $(TEST_OUT_WEBP)
@# Every step below is joined with && rather than ;.
@# It used to be ';', and five of these six could not fail the build: the
@# recipe is one shell command list, its status is the last command's, and
@# `verify && printf passed; printf next-banner; ...` throws away every
@# status but the last. Reproduced on GNU Make 4.4.1 before it was changed:
@# a recipe whose first step is `false && printf` exits 0.
@printf "\033[0;30;43m\n############################\n### Verifying output against the pinned references ###\n############################\033[0m\n\n" && \
python3 $(CURDIR)/tools/oracle/oracle_env.py pillow && \
printf "\033[0;30;43m\n### Verifying PNG output ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/png/verify_png_output.py $(TEST_OUT_PNG) && \
printf "\033[0;32mPNG output verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Checking every written PNG and APNG with pngcheck ###\033[0m\n\n" && \
python3 $(CURDIR)/tools/oracle/oracle_env.py pngcheck && \
python3 $(CURDIR)/tests/data/png/verify_png_pngcheck.py $(TEST_OUT_ROOT) && \
printf "\033[0;32mpngcheck verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying JPEG output ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/jpeg/verify_jpeg_output.py $(TEST_OUT_JPEG) && \
printf "\033[0;32mJPEG output verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying BMP output ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/bmp/verify_bmp_output.py $(TEST_OUT_BMP) && \
printf "\033[0;32mBMP output verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying GIF output ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/gif/verify_gif_output.py $(TEST_OUT_GIF) && \
printf "\033[0;32mGIF output verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying ICO/CUR structure against icotool ###\033[0m\n\n" && \
$(CURDIR)/tools/oracle/fetch.sh ico-refs && \
python3 $(CURDIR)/tests/data/ico/verify_ico_structure.py $(TEST_DATA_ICO) $(TEST_DATA_ICO_EXT) && \
printf "\033[0;32mICO/CUR structure verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying ICO/CUR pixels against Pillow/ImageMagick/GdkPixbuf ###\033[0m\n\n" && \
LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_ICO_DUMP=$(TEST_TOOL_DIR)/dump_ico_raster$(EXE_EXTENSION) \
	python3 $(CURDIR)/tests/data/ico/verify_ico_pixels.py $(TEST_DATA_ICO) $(TEST_DATA_ICO_EXT) && \
printf "\033[0;32mICO/CUR pixel verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying ICO/CUR output against outside readers ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/ico/verify_ico_output.py $(TEST_OUT_ICO) && \
printf "\033[0;32mICO/CUR output verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying WebP structure against webpinfo ###\033[0m\n\n" && \
$(CURDIR)/tools/oracle/fetch.sh webp-refs && \
python3 $(CURDIR)/tests/data/webp/verify_webp_structure.py $(TEST_DATA_WEBP) $(TEST_DATA_WEBP_EXT) && \
printf "\033[0;32mWebP structure verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying WebP pixels against dwebp/anim_dump ###\033[0m\n\n" && \
LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(TEST_TOOL_DIR)/dump_webp_raster$(EXE_EXTENSION) \
	python3 $(CURDIR)/tests/data/webp/verify_webp_pixels.py $(TEST_DATA_WEBP) $(TEST_DATA_WEBP_EXT) && \
printf "\033[0;32mWebP pixel verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying WebP encode output against dwebp ###\033[0m\n\n" && \
LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(TEST_TOOL_DIR)/dump_webp_raster$(EXE_EXTENSION) \
	python3 $(CURDIR)/tests/data/webp/verify_webp_output.py $(TEST_OUT_WEBP) && \
printf "\033[0;32mWebP encode output verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying VP8 intra prediction against dwebp ###\033[0m\n\n" && \
LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(TEST_TOOL_DIR)/dump_webp_raster$(EXE_EXTENSION) \
	python3 $(CURDIR)/tests/data/webp/verify_vp8_intra.py && \
printf "\033[0;32mVP8 intra prediction verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying VP8 interframe prediction ###\033[0m\n\n" && \
LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(TEST_TOOL_DIR)/dump_webp_raster$(EXE_EXTENSION) \
	python3 $(CURDIR)/tests/data/webp/verify_vp8_inter.py && \
printf "\033[0;32mVP8 interframe verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying output structure ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/verify_structure.py $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) && \
printf "\033[0;32mOutput structure verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying the resampler ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/verify_resample.py $(TEST_TOOL_DIR)/resample_tool$(EXE_EXTENSION) && \
printf "\033[0;32mResampler verification passed.\033[0m\n" && \
printf "\033[0;30;43m\n### Verifying the ICC corpus ###\033[0m\n\n" && \
python3 $(CURDIR)/tests/data/icc/verify_icc.py && \
printf "\033[0;32mICC corpus verification passed.\033[0m\n"
endef

define run-tests
$(run-test-programs)
$(run-verifiers)
endef

# The programs are a target beside the gates, not the recipe of `test`: make does not run the recipe of a target one of
# whose prerequisites failed, with -k either, so one failing gate used to leave every test program unrun. With `make -k
# test` the programs now run whatever a gate does, and `test` fails if either does. .WAIT keeps them after the gates under
# -j; a make older than 4.4 takes it for the empty target it is here.
.PHONY: run-tests .WAIT
.WAIT:

test: ## Make and run the Unit tests, then verify written output against outside decoders
test: test-inputs test-build .WAIT run-tests

run-tests: test-inputs $(TEST_RUN_ARTIFACTS)
	$(run-tests)

test-build: ## Build everything make test runs, and run the gates that need no container engine
test-build: $(TEST_RUN_ARTIFACTS) $(TEST_GATES)

test-run: ## Run the tests and verifiers against what test-build built; compiles nothing
test-run: test-run-check
	@$(MAKE) --no-print-directory test-inputs
	$(run-tests)

test-verify: ## Run only test-run's verifiers, over what the test programs wrote (maybe elsewhere)
test-verify: test-run-check
	@$(MAKE) --no-print-directory test-inputs
	$(run-verifiers)

test-run-check: ## Say whether test-run would run this tree, and why not
	$(check-test-build)

# The refusals above, each seen to fire, and the two ways of passing seen to
# pass, against a stamp and a program made in a scratch directory. A check that
# has never been put where it must refuse is not known to refuse anything: a
# typo in one comparison would let every tree through, and the run that shows it
# is the run that tests the wrong binaries. The script is called directly, with
# this make's own identities, so nothing in the build tree is read or touched;
# it used to be a sub-make, which under `make -n` inherited the -n, ran no check
# and so reported every refusal as missing.
# tools/tool-answers.py stands in for the verifiers' tools when the build they
# would run is somewhere else (TEST_TOOL_DIR above). Its self-test records,
# answers and replays a question through a stand-in tool in a scratch
# directory, and fails unless the answer comes back whole at the replaying
# call's paths and a question about other bytes is refused.
check-tool-answers: ## Show that the verifiers' tool stand-ins answer only what was asked
	@printf "\n### Checking tools/tool-answers.py ###\n"
	@python3 tools/tool-answers.py selftest

check-test-run: ## Show that test-run refuses a missing, stale or other-compiler build
	@printf "\n### Checking test-run's refusals ###\n"
	@tmp=$$(mktemp -d) || exit 1; \
	trap 'rm -rf "$$tmp"' EXIT INT TERM; \
	st="$$tmp/.flags"; bin="$$tmp/prog"; \
	this_cc='$(CC) = $(CC_IDENTITY)'; this_cxx='$(CXX) = $(CXX_IDENTITY)'; \
	sub() { sh tools/test-run-check.sh "$$st" "$$this_cc" "$$this_cxx" "$${1:-}" \
		"$$bin" > "$$tmp/out" 2>&1; }; \
	stamp() { printf '%s\n' flags "cc: $$1" "c++: $$2" > "$$st"; touch -t 200101010000 "$$st"; }; \
	prog() { : > "$$bin"; touch -t "$$1" "$$bin"; }; \
	bad=0; \
	refuses() { what="$$1"; shift; \
		if sub "$$@"; then printf '  test-run accepted %s\n' "$$what" >&2; bad=1; \
		elif ! grep -q "$$expect" "$$tmp/out"; then \
			printf '  test-run refused %s, but not for that reason:\n' "$$what" >&2; \
			sed 's/^/    /' "$$tmp/out" >&2; bad=1; \
		else printf '  refuses %s\n' "$$what"; fi; }; \
	accepts() { what="$$1"; shift; \
		if sub "$$@"; then printf '  accepts %s\n' "$$what"; \
		else printf '  test-run refused %s:\n' "$$what" >&2; sed 's/^/    /' "$$tmp/out" >&2; bad=1; fi; }; \
	expect='nothing has been built'; refuses 'a tree with no stamp'; \
	stamp "$$this_cc" "$$this_cxx"; \
	expect='not built'; refuses 'a missing program'; \
	prog 200001010000; \
	expect='older than the last change'; refuses 'a program older than the stamp'; \
	prog 200201010000; \
	accepts "a tree this make's compilers built"; \
	stamp 'cc = cc (Other) 0.0.1 [elsewhere]' "$$this_cxx"; prog 200201010000; \
	expect='built by another compiler'; refuses 'a library another C compiler built'; \
	stamp "$$this_cc" 'c++ = c++ (Other) 0.0.1 [elsewhere]'; prog 200201010000; \
	refuses 'tests another C++ compiler built'; \
	stamp 'cc = cc (Other) 0.0.1 [elsewhere]' 'c++ = c++ (Other) 0.0.1 [elsewhere]'; prog 200201010000; \
	accepts "it with TEST_COMPILER naming the compiler that built it" '(Other) 0.0.1'; \
	refuses 'it with TEST_COMPILER naming another' '(Other) 0.0.2'; \
	stamp 'cc = cc (Other) 0.0.1 [elsewhere]' "$$this_cxx"; prog 200201010000; \
	refuses 'it with TEST_COMPILER naming only its C compiler' '(Other) 0.0.1'; \
	stamp "$$this_cc" 'c++ = c++ (Other) 0.0.1 [elsewhere]'; prog 200201010000; \
	refuses 'it with TEST_COMPILER naming only its C++ compiler' '(Other) 0.0.1'; \
	printf '%s\n' flags > "$$st"; touch -t 200101010000 "$$st"; \
	refuses 'a stamp that records no compiler' '(Other) 0.0.1'; \
	refuses 'a stamp that records no compiler, with no TEST_COMPILER'; \
	if [ "$$bad" != 0 ]; then \
		printf '\033[0;31m### test-run would run binaries it should refuse ###\033[0m\n' >&2; exit 1; fi; \
	printf '\033[0;32mtest-run refuses every build it should, and runs the ones it should.\033[0m\n'

# The examples as test-quiet runs them: one line each, then the check.
# test-quiet's own recipe is one shell command, which cannot hold the
# define's several lines, so it calls this.
.PHONY: test-run-examples-quiet
test-run-examples-quiet:
	$(call run-examples,quiet)

test-quiet: ## Run tests with minimal output (one line per test suite)
test-quiet: test-inputs $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TEST_GATES) $(APP_DIR)/dump_ico_raster$(EXE_EXTENSION) $(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) $(EXAMPLES)
	@mkdir -p $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) $(TEST_OUT_ICO) $(TEST_OUT_WEBP)
	@total_tests=0; total_passed=0; total_failed=0; total_time=0; failed_suites=""; \
	printf "\n\033[1;36m%-30s %8s %10s %s\033[0m\n" "Test Suite" "Tests" "Time" "Status"; \
	printf "\033[1;36m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		output=$$(GIMG_IMAGE_ROOT="$(IMAGE_ROOT)" LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$test_exe --gtest_brief=1 2>&1); \
		exit_code=$$?; \
		num_tests=$$(echo "$$output" | grep -oP '\[\s*=+\s*\]\s*\K\d+(?=\s+tests?)' | head -1); \
		time_ms=$$(echo "$$output" | grep -oP '\(\K\d+(?=\s*ms\s*total\))' | head -1); \
		[ -z "$$num_tests" ] && num_tests=0; \
		[ -z "$$time_ms" ] && time_ms=0; \
		total_tests=$$((total_tests + num_tests)); \
		total_time=$$((total_time + time_ms)); \
		if [ $$exit_code -eq 0 ]; then \
			total_passed=$$((total_passed + num_tests)); \
			printf "%-30s %8d %8dms \033[0;32mPASS\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms"; \
		else \
			failures=$$(echo "$$output" | grep -oP '\[\s*FAILED\s*\]\s*\K\d+' | head -1); \
			[ -z "$$failures" ] && failures=$$num_tests; \
			: "A suite that died rather than reporting - a crash, an abort, a \
			   failure to start - prints neither a test count nor a FAILED \
			   line, so both of those come out zero and the run used to add \
			   nothing to the total and call itself PASS while the suite's \
			   own row said FAIL. A non-zero exit is at least one failure."; \
			[ "$$failures" -eq 0 ] && failures=1; \
			total_failed=$$((total_failed + failures)); \
			total_passed=$$((total_passed + num_tests - failures)); \
			printf "%-30s %8d %8dms \033[0;31mFAIL\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms"; \
			failed_suites="$$failed_suites\n\033[0;31m=== $$test_name FAILURES ===\033[0m\n$$output\n"; \
		fi; \
	done; \
	printf "\033[1;36m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	if [ $$total_failed -eq 0 ]; then \
		printf "\033[0;32m%-30s %8d %6dms PASS\033[0m\n\n" "TOTAL" "$$total_tests" "$$total_time"; \
		$(MAKE) --no-print-directory -s test-run-examples-quiet && \
		python3 $(CURDIR)/tests/data/png/verify_png_output.py $(TEST_OUT_PNG) && \
		python3 $(CURDIR)/tests/data/png/verify_png_pngcheck.py $(TEST_OUT_ROOT) && \
		python3 $(CURDIR)/tests/data/jpeg/verify_jpeg_output.py $(TEST_OUT_JPEG) && \
		python3 $(CURDIR)/tests/data/bmp/verify_bmp_output.py $(TEST_OUT_BMP) && \
		python3 $(CURDIR)/tests/data/gif/verify_gif_output.py $(TEST_OUT_GIF) && \
		$(CURDIR)/tools/oracle/fetch.sh ico-refs && \
		python3 $(CURDIR)/tests/data/ico/verify_ico_structure.py $(TEST_DATA_ICO) $(TEST_DATA_ICO_EXT) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_ICO_DUMP=$(APP_DIR)/dump_ico_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/ico/verify_ico_pixels.py $(TEST_DATA_ICO) $(TEST_DATA_ICO_EXT) && \
		python3 $(CURDIR)/tests/data/ico/verify_ico_output.py $(TEST_OUT_ICO) && \
		$(CURDIR)/tools/oracle/fetch.sh webp-refs && \
		python3 $(CURDIR)/tests/data/webp/verify_webp_structure.py $(TEST_DATA_WEBP) $(TEST_DATA_WEBP_EXT) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_webp_pixels.py $(TEST_DATA_WEBP) $(TEST_DATA_WEBP_EXT) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_webp_output.py $(TEST_OUT_WEBP) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_vp8_intra.py && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_vp8_inter.py && \
		python3 $(CURDIR)/tests/data/verify_structure.py $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) && \
		printf "\033[0;32mPNG, JPEG, BMP, GIF, ICO and WebP output verified, and structurally checked.\033[0m\n"; \
	else \
		printf "\033[0;31m%-30s %8d %6dms FAIL (%d failed)\033[0m\n" "TOTAL" "$$total_tests" "$$total_time" "$$total_failed"; \
		printf "$$failed_suites\n"; \
		exit 1; \
	fi

# ThreadSanitizer. Scoped to the concurrency test rather than the whole suite:
# TSan instruments every memory access, and the rest of the suite is
# single-threaded, so a full instrumented run would cost minutes to re-prove
# that code with one thread has no races.
#
# This is not redundant with testThreads under `make test`. That test compares
# concurrent output against solitary output, so it finds a race that actually
# corrupted something on that run; TSan finds the race whether it corrupted
# anything or not. The JPEG encoder had both kinds at once - reciprocal
# quantizer tables in statics, which produced wrong bytes, and derived Huffman
# tables published without ordering, whose contents were identical either way
# and which no output comparison could ever have seen.
#
# Sources are compiled directly rather than through the object tree: an
# instrumented object dropped into build/ would be linked by a later plain
# build with no diagnostic.
#
# Only this library is instrumented. The libraries it links (cutil, compress,
# color) are whatever PREFIX holds, and ThreadSanitizer sees a race inside code
# that was not built with -fsanitize=thread only as an uninstrumented access: it
# misses the race or reports it from the caller's side. For the target to see
# races inside a dependency, build that dependency with -fsanitize=thread too
# and point PREFIX and PKG_CONFIG_PATH at the instrumented build.
TSAN_DIR := $(BUILD_DIR)/tsan
TSAN_FLAGS := -fsanitize=thread -g -O1 -fPIC
# Each test is its own binary, since each has its own main(). The second is the
# one that uses what threads share on purpose: the registry, one loaded
# document, the lazily built tables and the per-thread memory cap. The third
# is the animation caches with recoveries in them: the logs of what the frames
# under a cached canvas recovered from, replayed by every decode that starts
# from it. The fourth decodes one WebP of lossy inter frames from four threads:
# the VP8 sequence state the cache's head hands from one decode to the next,
# and the copies its checkpoints keep and give out.
TSAN_TESTS := tests/unit/test_threads.cpp tests/unit/test_threads_shared.cpp \
	tests/codec/test_threads_recovery_logs.cpp \
	tests/codec/test_webp_inter_frames.cpp

# Every object and program is a file target, rebuilt behind its own flags
# stamp, so check-sanitizer-build can build the tree without running it. The
# flags are the ones this target has always used; unlike the release and ASan
# trees they carry no -Werror.
TSAN_OBJ_DIR := $(TSAN_DIR)/objects
TSAN_FLAGS_STAMP := $(TSAN_OBJ_DIR)/.flags
TSAN_LIBOBJECTS := $(patsubst src/%.c,$(TSAN_OBJ_DIR)/%.o,$(SOURCES))
TSAN_TEST_PROGRAMS := $(addprefix $(TSAN_DIR)/tests/,$(basename $(notdir $(TSAN_TESTS))))
TSAN_C_FLAGS := $(TSAN_FLAGS) -std=c17 -DGIMG_BUILD $(INCLUDE)
TSAN_TEST_CXXFLAGS := $(TSAN_FLAGS) -std=c++20 $(INCLUDE) \
	-DGIMG_TEST_DATA_ROOT=\"$(TEST_DATA_ROOT)\" -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" \
	-DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\"
TSAN_TEST_LIBS := $(LDFLAGS) $(TESTFLAGS) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) \
	$(LDLIBS) -lpthread

$(TSAN_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(TSAN_C_FLAGS)' '$(TSAN_TEST_CXXFLAGS)' '$(TSAN_TEST_LIBS)' \
		'cc: $(CC) = $(CC_IDENTITY)' 'c++: $(CXX) = $(CXX_IDENTITY)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(TSAN_OBJ_DIR)/%.o: src/%.c $(TSAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(TSAN_C_FLAGS) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define tsan-test-program-rule
$(TSAN_DIR)/tests/$(basename $(notdir $1)).o: $1 $(TSAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $$(@D)
	$(CXX) $(TSAN_TEST_CXXFLAGS) -c $$< -MMD -MP -MF $$(@:.o=.d) -o $$@

$(TSAN_DIR)/tests/$(basename $(notdir $1)): $(TSAN_DIR)/tests/$(basename $(notdir $1)).o $(TSAN_LIBOBJECTS)
	$(CXX) $(TSAN_FLAGS) -o $$@ $$< $(TSAN_LIBOBJECTS) $(TSAN_TEST_LIBS)
endef
$(foreach t,$(TSAN_TESTS),$(eval $(call tsan-test-program-rule,$t)))

-include $(TSAN_LIBOBJECTS:.o=.d) $(TSAN_TEST_PROGRAMS:=.d)

test-tsan: ## Build the concurrency test under ThreadSanitizer and run it (Linux only)
ifeq ($(OS_NAME), Linux)
test-tsan: $(TSAN_TEST_PROGRAMS)
	@printf "\033[0;30;43m\n############################\n### ThreadSanitizer ###\n############################\033[0m\n\n"
	@for t in $(TSAN_TEST_PROGRAMS); do \
		env -u LD_PRELOAD $$t || exit 1; \
	done
	@printf "\033[0;32mThreadSanitizer found no data races.\033[0m\n"
else
test-tsan:
	@echo "test-tsan is Linux only."
endif

test-verify-resample: ## Run only the resampler comparison against Pillow
test-verify-resample: $(APP_DIR)/resample_tool$(EXE_EXTENSION)
	@printf "\033[0;30;43m\n############################\n### Verifying the resampler (PIL) ###\n############################\033[0m\n\n"
	@python3 $(CURDIR)/tests/data/verify_resample.py $(APP_DIR)/resample_tool$(EXE_EXTENSION) && \
	printf "\033[0;32mResampler verification passed.\033[0m\n"

test-verify-icc: ## Run only the ICC corpus check against littleCMS
	@printf "\033[0;30;43m\n############################\n### Verifying the ICC corpus (littleCMS) ###\n############################\033[0m\n\n"
	@python3 $(CURDIR)/tests/data/icc/verify_icc.py && \
	printf "\033[0;32mICC corpus verification passed.\033[0m\n"

test-verify-structure: ## Run only the structural check of written output
	@python3 $(CURDIR)/tests/data/verify_structure.py $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) && \
		printf "\033[0;32mOutput structure verification passed.\033[0m\n"

test-verify-png: ## Run only PNG output verification, pngcheck's included (run 'make test' for full test + verify)
	@mkdir -p $(TEST_OUT_PNG)
	@python3 $(CURDIR)/tests/data/png/verify_png_output.py $(TEST_OUT_PNG) && \
		printf "\033[0;32mPNG output verification passed.\033[0m\n" && \
		python3 $(CURDIR)/tests/data/png/verify_png_pngcheck.py $(TEST_OUT_ROOT) && \
		printf "\033[0;32mpngcheck verification passed.\033[0m\n"

test-verify-jpeg: ## Run only JPEG output verification (run 'make test' for full test + verify)
	@mkdir -p $(TEST_OUT_JPEG)
	@python3 $(CURDIR)/tests/data/jpeg/verify_jpeg_output.py $(TEST_OUT_JPEG) && \
		printf "\033[0;32mJPEG output verification passed.\033[0m\n"

test-verify-bmp: ## Run only BMP output verification (run 'make test' for full test + verify)
	@mkdir -p $(TEST_OUT_BMP)
	@python3 $(CURDIR)/tests/data/bmp/verify_bmp_output.py $(TEST_OUT_BMP) && \
		printf "\033[0;32mBMP output verification passed.\033[0m\n"

test-verify-gif: ## Run only GIF output verification (run 'make test' for full test + verify)
	@mkdir -p $(TEST_OUT_GIF)
	@python3 $(CURDIR)/tests/data/gif/verify_gif_output.py $(TEST_OUT_GIF) && \
		printf "\033[0;32mGIF output verification passed.\033[0m\n"

test-verify-ico: $(APP_DIR)/dump_ico_raster$(EXE_EXTENSION) ## Run ICO/CUR structure, pixel and output verification
	@mkdir -p $(TEST_OUT_ICO)
	@$(CURDIR)/tools/oracle/fetch.sh ico-refs && \
		python3 $(CURDIR)/tests/data/ico/verify_ico_structure.py $(TEST_DATA_ICO) $(TEST_DATA_ICO_EXT) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_ICO_DUMP=$(APP_DIR)/dump_ico_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/ico/verify_ico_pixels.py $(TEST_DATA_ICO) $(TEST_DATA_ICO_EXT) && \
		python3 $(CURDIR)/tests/data/ico/verify_ico_output.py $(TEST_OUT_ICO) && \
		printf "\033[0;32mICO/CUR verification passed.\033[0m\n"

test-verify-webp: $(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) ## Run WebP structure, pixel and encode-output verification against libwebp
	@mkdir -p $(TEST_OUT_WEBP)
	@$(CURDIR)/tools/oracle/fetch.sh webp-refs && \
		python3 $(CURDIR)/tests/data/webp/verify_webp_structure.py $(TEST_DATA_WEBP) $(TEST_DATA_WEBP_EXT) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_webp_pixels.py $(TEST_DATA_WEBP) $(TEST_DATA_WEBP_EXT) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_webp_output.py $(TEST_OUT_WEBP) && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_vp8_intra.py && \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" GIMG_WEBP_DUMP=$(APP_DIR)/dump_webp_raster$(EXE_EXTENSION) \
			python3 $(CURDIR)/tests/data/webp/verify_vp8_inter.py && \
		printf "\033[0;32mWebP structure, pixel and encode-output verification passed.\033[0m\n"

test-valgrind: ## Run all tests under valgrind (Linux only)
test-valgrind: test-inputs $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TEST_GATES)
ifeq ($(OS_NAME), Linux)
	@failed=""; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		printf "\033[0;30;43m\n"; \
		printf "############################\n"; \
		printf "### Running %s tests under Valgrind ###\n" "$$test_name"; \
		printf "############################"; \
		printf "\033[0m\n\n"; \
		if ! LD_LIBRARY_PATH="$(TEST_LD_PATH)" valgrind $(VALGRIND_FLAGS) $$test_exe --gtest_brief=1; then \
			failed="$$failed $$test_name"; \
		fi; \
	done; \
	if [ -n "$$failed" ]; then \
		printf "\033[0;31m\n### Valgrind found errors in:%s ###\033[0m\n" "$$failed" >&2; \
		exit 1; \
	fi
else
	@printf "\033[0;31m\n"
	@printf "Valgrind is only available on Linux\n"
	@printf "\033[0m\n"
	@exit 1
endif

# test-valgrind-quiet: PASS only when BOTH (1) all tests pass AND (2) no leaks.
# So "FAIL" here can mean test assertion failures (e.g. decode returns error 5)
# even when Valgrind reports 0 errors and 0 leaks. Use test-valgrind-noleak to
# pass when Valgrind is clean regardless of test results.
test-valgrind-quiet: ## Run tests under valgrind with minimal output (Linux only)
test-valgrind-quiet: test-inputs $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TEST_GATES)
ifeq ($(OS_NAME), Linux)
	@total_tests=0; total_passed=0; total_failed=0; total_time=0; failed_suites=""; \
	printf "\n\033[1;35m%-30s %8s %10s %s\033[0m\n" "Test Suite (Valgrind)" "Tests" "Time" "Status"; \
	printf "\033[1;35m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	for test_exe in $(TEST_EXECUTABLES); do \
		test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
		output=$$(LD_LIBRARY_PATH="$(TEST_LD_PATH)" valgrind $(VALGRIND_FLAGS) $$test_exe --gtest_brief=1 2>&1); \
		exit_code=$$?; \
		num_tests=$$(echo "$$output" | grep -oP '\[\s*=+\s*\]\s*\K\d+(?=\s+tests?)' | head -1); \
		time_ms=$$(echo "$$output" | grep -oP '\(\K\d+(?=\s*ms\s*total\))' | head -1); \
		[ -z "$$num_tests" ] && num_tests=0; \
		[ -z "$$time_ms" ] && time_ms=0; \
		total_tests=$$((total_tests + num_tests)); \
		total_time=$$((total_time + time_ms)); \
		has_leak=$$(echo "$$output" | grep -c "are definitely lost\|are indirectly lost\|are possibly lost" || true); \
		if [ $$exit_code -eq 0 ] && [ $$has_leak -eq 0 ]; then \
			total_passed=$$((total_passed + num_tests)); \
			printf "%-30s %8d %8dms \033[0;32mPASS\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms"; \
		else \
			failures=$$(echo "$$output" | grep -oP '\[\s*FAILED\s*\]\s*\K\d+' | head -1); \
			[ -z "$$failures" ] && failures=0; \
			if [ $$has_leak -gt 0 ]; then \
				status_msg="LEAK"; \
			else \
				status_msg="FAIL"; \
			fi; \
			total_failed=$$((total_failed + 1)); \
			total_passed=$$((total_passed + num_tests - failures)); \
			printf "%-30s %8d %8dms \033[0;31m%s\033[0m\n" "$$test_name" "$$num_tests" "$$time_ms" "$$status_msg"; \
			failed_suites="$$failed_suites\n\033[0;31m=== $$test_name FAILURES ===\033[0m\n$$output\n"; \
		fi; \
	done; \
	printf "\033[1;35m%-30s %8s %10s %s\033[0m\n" "------------------------------" "--------" "----------" "------"; \
	if [ $$total_failed -eq 0 ]; then \
		printf "\033[0;32m%-30s %8d %6dms PASS\033[0m\n\n" "TOTAL" "$$total_tests" "$$total_time"; \
	else \
		printf "\033[0;31m%-30s %8d %6dms FAIL (%d suites)\033[0m\n" "TOTAL" "$$total_tests" "$$total_time" "$$total_failed"; \
		printf "$$failed_suites\n"; \
		exit 1; \
	fi
else
	@printf "\033[0;31m\n"
	@printf "Valgrind is only available on Linux\n"
	@printf "\033[0m\n"
	@exit 1
endif

####################################################################
# Sanitizer builds (ASan + UBSan): separate build dir, run test suite
####################################################################
# -fno-sanitize-recover makes UBSan abort instead of printing and carrying on.
# Without it a UBSan finding is a line in a log and the suite still passes,
# which is exactly how a signed overflow in exif.c's read_u32 survived being
# reported by all four fuzz harnesses at once: nothing was watching, because
# nothing failed.
#
# float-cast-overflow is named explicitly because the two sanitizer builds here
# do not otherwise agree on what "undefined" covers.  It is in clang's
# -fsanitize=undefined group and not in GCC's, so the fuzz harnesses below -
# which are built with clang - have always checked it, while `make test-asan`,
# built with GCC, never has.  That is not a hypothetical gap: the comment on
# FUZZ_FLAGS records a double-to-uint32 conversion in the PNG colour writer
# that came out of a fuzz run, and this gate could not have seen it.  Measured
# rather than assumed - `(int)1e30` under the old flags prints -2147483648 and
# exits 0, and under these it aborts.
#
# One list feeds both the checks and the no-recover set, because those two
# drifting apart is how a check gets enabled and then quietly allowed to pass.
UBSAN_CHECKS := undefined,float-cast-overflow
# The sanitizer build pins its own -O1 rather than inheriting the release -O3
# through CFLAGS, which is what it did until now.  It lands after CFLAGS on
# the compile line and the last -O wins.
#
# Not for detection.  Measured on gcc 14.2 with these exact checks, one defect
# per program: heap-use-after-free, stack-buffer-overflow, signed integer
# overflow and float-to-int overflow are all caught at -O0, -O1, -O2 and -O3
# alike, and a strict-aliasing violation is caught at none of them - an
# instrumented build of one the optimizer actually exploits still prints the
# wrong answer and reports nothing.  So the level buys no detection either
# way, and the hazard that was supposed to justify inheriting is not visible
# to this instrument at all; `make check-aliasing` is what covers that.
#
# The reason is reproduction.  The fuzz harnesses build at their own -O1, so
# pinning here puts the sanitizer gate and the fuzzers on one codegen and a
# finding from either reproduces under the other.  It also stops the gate
# moving silently the next time the release level moves.
ASAN_UBSAN_FLAGS := -fsanitize=address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1
ASAN_BUILD_DIR := ./build/$(BUILD)-asan
ASAN_OBJ_DIR := $(ASAN_BUILD_DIR)/objects
ASAN_FLAGS_STAMP := $(ASAN_OBJ_DIR)/.flags
ASAN_APP_DIR := $(ASAN_BUILD_DIR)/apps

ASAN_LIBOBJECTS := $(patsubst src/%.c,$(ASAN_OBJ_DIR)/%.o,$(SOURCES))
ASAN_TARGET := $(BASE_NAME_PREFIX)-asan.$(LIB_EXTENSION)
ASAN_IMAGELIBRARY := -L $(ASAN_APP_DIR) -l$(SUITE)-$(PROJECT)$(BRANCH)-asan

# The instrumented image library is loaded through the executable's NEEDED list,
# and the ASan runtime insists on being initialised before anything it has to
# intercept.  Preloading it is the remedy the runtime itself names when it
# refuses to start ("ASan runtime does not come first in initial library list").
ASAN_RUNTIME := $(shell $(CC) -print-file-name=libasan.so)

ASAN_CFLAGS := $(CFLAGS) $(ASAN_UBSAN_FLAGS) -U_FORTIFY_SOURCE -DGIMG_BUILD -DGIMG_TEST_BUILD
ASAN_CXXFLAGS := $(CXXFLAGS) $(ASAN_UBSAN_FLAGS) -U_FORTIFY_SOURCE
ASAN_LDFLAGS := $(LDFLAGS) $(ASAN_UBSAN_FLAGS)
ifeq ($(UNAME_S), Linux)
	ASAN_CFLAGS += -fPIC
endif

$(ASAN_OBJ_DIR)/%.o: src/%.c $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling (ASan+UBSan): $< ###\n"
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_APP_DIR)/$(ASAN_TARGET): $(ASAN_LIBOBJECTS)
	@printf "\n### Linking ASan+UBSan Image Library ###\n"
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) -shared -o $@ $^ $(ASAN_LDFLAGS) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

# ASan test helper (optional)
ASAN_TEST_HELPER_OBJ := $(patsubst $(OBJ_DIR)/%,$(ASAN_OBJ_DIR)/%,$(TEST_HELPER_OBJ))
ifneq ($(TEST_HELPER_SRC),)
$(ASAN_TEST_HELPER_OBJ): $(TEST_HELPER_SRC) $(ASAN_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@
endif

# ASan test objects: generic and PNG-specific
$(ASAN_OBJ_DIR)/tests/%.o: tests/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -DGIMG_TEST_DATA_ROOT=\"$(TEST_DATA_ROOT)\" -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# Tests in tests/codec/bmp/ (mirrors the non-ASan rule; without this the ASan
# build has no way to make test_bmp_*.o and `make test-asan` does not build).
$(ASAN_OBJ_DIR)/tests/%.o: tests/codec/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object (ASan): $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -DGIMG_TEST_DATA_ROOT=\"$(TEST_DATA_ROOT)\" -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -DGIMG_TEST_DATA_BMP=\"$(TEST_DATA_BMP)\" -DGIMG_TEST_DATA_GIF=\"$(TEST_DATA_GIF)\" -DGIMG_TEST_OUT_PNG=\"$(TEST_OUT_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/codec/bmp/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Isrc/codec/bmp -Itests/codec/bmp -DGIMG_TEST_DATA_BMP=\"$(TEST_DATA_BMP)\" -DGIMG_TEST_OUT_BMP=\"$(TEST_OUT_BMP)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/codec/gif/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object (ASan+UBSan): $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Isrc/codec/gif -Itests/codec/gif -DGIMG_TEST_DATA_GIF=\"$(TEST_DATA_GIF)\" -DGIMG_TEST_OUT_GIF=\"$(TEST_OUT_GIF)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/codec/tiff/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object (ASan+UBSan): $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Isrc/codec/tiff -Itests/codec/tiff -DGIMG_TEST_DATA_TIFF=\"$(TEST_DATA_TIFF)\" -DGIMG_TEST_OUT_TIFF=\"$(TEST_OUT_TIFF)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/codec/ico/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object (ASan+UBSan): $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Isrc/codec/ico -Itests/codec/ico -DGIMG_TEST_DATA_ICO=\"$(TEST_DATA_ICO)\" -DGIMG_TEST_OUT_ICO=\"$(TEST_OUT_ICO)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/%.o: tests/codec/webp/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling Test Object (ASan+UBSan): $* ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Isrc/codec/webp -Isrc/container -Itests/codec/webp -DGIMG_TEST_DATA_WEBP=\"$(TEST_DATA_WEBP)\" -DGIMG_TEST_OUT_WEBP=\"$(TEST_OUT_WEBP)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/test_png_chunk.o: tests/codec/png/test_png_chunk.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/test_png_decode.o: tests/codec/png/test_png_decode.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests/codec/png -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/test_png_encode.o: tests/codec/png/test_png_encode.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -Wno-missing-field-initializers $(INCLUDE) -Itests/codec/png -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/png_test_utils.o: tests/codec/png/png_test_utils.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests/codec/png -DGIMG_TEST_DATA_PNG=\"$(TEST_DATA_PNG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define asan-test-executable-rule
ASAN_TEST_OBJ_$1 := $(ASAN_OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(ASAN_APP_DIR)/$2$(EXE_EXTENSION): \
		$$(ASAN_TEST_OBJ_$1) \
		$(ASAN_TEST_HELPER_OBJ) \
		| $(ASAN_APP_DIR)/$(ASAN_TARGET)
	@printf "\n### Linking ASan %s Test ###\n" "$2"
	@mkdir -p $$(@D)
	$$(CXX) $$(ASAN_CXXFLAGS) -o $$@ $$(ASAN_TEST_OBJ_$1) $$(ASAN_TEST_HELPER_OBJ) $$(ASAN_LDFLAGS) $$(TESTFLAGS) $$(ASAN_IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $$(LDLIBS)
endef

$(foreach pair,$(TEST_PAIRS_OTHER),$(eval $(call asan-test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

$(ASAN_APP_DIR)/testPng_decode$(EXE_EXTENSION): $(ASAN_OBJ_DIR)/tests/test_png_decode.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/png_test_utils.o | $(ASAN_APP_DIR)/$(ASAN_TARGET)
	@printf "\n### Linking ASan testPng_decode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $@ $(ASAN_OBJ_DIR)/tests/test_png_decode.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/png_test_utils.o $(ASAN_LDFLAGS) $(TESTFLAGS) $(ASAN_IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

$(ASAN_APP_DIR)/testPng_encode$(EXE_EXTENSION): $(ASAN_OBJ_DIR)/tests/test_png_encode.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/png_test_utils.o | $(ASAN_APP_DIR)/$(ASAN_TARGET)
	@printf "\n### Linking ASan testPng_encode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $@ $(ASAN_OBJ_DIR)/tests/test_png_encode.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/png_test_utils.o $(ASAN_LDFLAGS) $(TESTFLAGS) $(ASAN_IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

$(ASAN_OBJ_DIR)/tests/test_jpeg_encode.o: tests/codec/jpeg/test_jpeg_encode.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: test_jpeg_encode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -Wno-missing-field-initializers $(INCLUDE) -Isrc/codec/jpeg -Itests/codec/jpeg -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/tests/jpeg_test_utils.o: tests/codec/jpeg/jpeg_test_utils.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test Helper: jpeg_test_utils ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) $(INCLUDE) -Itests/codec/jpeg -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_APP_DIR)/testJpeg_encode$(EXE_EXTENSION): $(ASAN_OBJ_DIR)/tests/test_jpeg_encode.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/jpeg_test_utils.o | $(ASAN_APP_DIR)/$(ASAN_TARGET)
	@printf "\n### Linking ASan testJpeg_encode ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $@ $(ASAN_OBJ_DIR)/tests/test_jpeg_encode.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/jpeg_test_utils.o $(ASAN_LDFLAGS) $(TESTFLAGS) $(ASAN_IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

$(ASAN_OBJ_DIR)/tests/test_jpeg_load.o: tests/codec/jpeg/test_jpeg_load.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@printf "\n### Compiling ASan Test: test_jpeg_load ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -Wno-missing-field-initializers $(INCLUDE) -Isrc/codec/jpeg -Itests/codec/jpeg -DGIMG_TEST_DATA_JPEG=\"$(TEST_DATA_JPEG)\" -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_APP_DIR)/testJpeg_load$(EXE_EXTENSION): $(ASAN_OBJ_DIR)/tests/test_jpeg_load.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/jpeg_test_utils.o | $(ASAN_APP_DIR)/$(ASAN_TARGET)
	@printf "\n### Linking ASan testJpeg_load ###\n"
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $@ $(ASAN_OBJ_DIR)/tests/test_jpeg_load.o $(ASAN_TEST_HELPER_OBJ) $(ASAN_OBJ_DIR)/tests/jpeg_test_utils.o $(ASAN_LDFLAGS) $(TESTFLAGS) $(ASAN_IMAGELIBRARY) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS) $(LDLIBS)

ASAN_TEST_EXECUTABLES := $(addprefix $(ASAN_APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))

.PHONY: check-arch-flags print-arch-fp-flags
print-arch-fp-flags:
	@echo '$(ARCH_FP_FLAGS)'

check-arch-flags: ## Fail unless the SSE flags follow the compiler's target, not the build machine
	@CC='$(CC)' EXTRA_CFLAGS='$(EXTRA_CFLAGS)' MAKE='$(MAKE_COMMAND)' tools/check-arch-flags.sh

# The ASan tree is built with its own flags (-O1 and the instrumentation), and
# with -Werror a warning that only those flags raise fails test-asan while
# `make test` passes, and would go unseen until someone ran test-asan, because
# nothing else builds the tree. So `make test` builds every ASan+UBSan test
# program (the instrumented library's objects and its link, the test objects
# and the test links) without running them: running is test-asan's job. Linux
# only, where the sanitizer is part of the toolchain.
#
# test-inputs, a prerequisite of test-asan, is left out: it fetches and
# generates the data the programs read when they run, and builds none of them.
# The ThreadSanitizer programs are built too (test-tsan's; they link against the
# ordinary dependencies).
check-sanitizer-build: ## Fail if the ASan+UBSan or ThreadSanitizer test programs stop building
ifeq ($(OS_NAME), Linux)
check-sanitizer-build: $(ASAN_APP_DIR)/$(ASAN_TARGET) $(ASAN_TEST_EXECUTABLES) $(TSAN_TEST_PROGRAMS)
	@printf 'The ASan+UBSan and ThreadSanitizer test programs build.\n'
else
	@printf 'check-sanitizer-build: skipped (Linux only)\n'
endif

# Every ASan+UBSan program in $(3) in turn, under the runtime $(1), with $(2)
# put in front of the library path. test-asan and test-asan-run share it, so
# the two cannot run the programs under different environments. The output
# directories are made first, as run-test-programs makes them: the encode
# tests write there and fail when one is missing, which in a fresh clone it
# is.
define run-asan-programs
@mkdir -p $(TEST_OUT_PNG) $(TEST_OUT_JPEG) $(TEST_OUT_BMP) $(TEST_OUT_GIF) $(TEST_OUT_ICO) $(TEST_OUT_WEBP)
@for test_exe in $(3); do \
	test_name=$$(basename $$test_exe $(EXE_EXTENSION)); \
	printf "\033[0;30;43m\n### Running %s (ASan+UBSan) ###\033[0m\n\n" "$$test_name"; \
	GIMG_IMAGE_ROOT="$(IMAGE_ROOT)" LD_LIBRARY_PATH="$(2)$(ASAN_APP_DIR):$(TEST_LD_PATH)" LD_PRELOAD="$(1)" ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $$test_exe --gtest_brief=1 || exit 1; \
done
endef

test-asan: ## Run all tests with AddressSanitizer + UndefinedBehaviorSanitizer (Linux only)
test-asan: test-inputs $(ASAN_APP_DIR)/$(ASAN_TARGET) $(ASAN_TEST_EXECUTABLES)
ifeq ($(OS_NAME), Linux)
	@printf "\033[0;36m\n"
	@printf "###########################################\n"
	@printf "### Running tests with ASan + UBSan    ###\n"
	@printf "###########################################\n"
	@printf "\033[0m\n"
	$(call run-asan-programs,$(ASAN_RUNTIME),,$(ASAN_TEST_EXECUTABLES))
	@printf "\033[0;32m\nAll tests passed with ASan + UBSan.\033[0m\n"
else
	@printf "\033[0;31mSanitizer builds are currently only supported on Linux.\033[0m\n"
	@exit 1
endif

# test-asan in two halves, as test-build and test-run are test in two: build
# where the compiler is, and run where the references are - a machine with the
# container engine the oracle comparisons start, which a build container does
# not have. Run there, test-asan skips those comparisons, so the code that
# only they reach would never run under the sanitizers.
#
#   make test-asan-build PREFIX=...    on the machine with the compiler
#   make test-asan-run PREFIX=... TEST_COMPILER='(GCC) 16.2.0'
#                                      on the other, over the same tree at the
#                                      same path
#
# The sanitizer runtime has to be the one the programs were built against,
# and the second machine's compiler, if it has one, is another. So
# test-asan-build keeps a copy of libasan and libubsan in the tree, under their
# sonames, and test-asan-run preloads that copy. The name matters: the runtime
# finds itself in the initial library list by looking for "libasan.so" in a
# path, and a copy under another name stops every program at startup with
# "ASan runtime does not come first in initial library list".
#
# ASAN_TESTS narrows both halves to some programs (by name, as TEST_NAMES spells
# them); it is every program by default. test-asan-run checks the tree as
# test-run does (tools/test-run-check.sh, against the ASan flag stamp), and
# compiles nothing.
ASAN_TESTS ?= $(TEST_NAMES)
ASAN_RUN_EXECUTABLES := $(addprefix $(ASAN_APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(ASAN_TESTS)))
ASAN_KEPT_RUNTIME_DIR := $(ASAN_APP_DIR)/runtime
ASAN_KEPT_RUNTIME = $(firstword $(wildcard $(ASAN_KEPT_RUNTIME_DIR)/libasan.so.*))

test-asan-build: ## Build the ASan+UBSan library and programs, and keep the sanitizer runtime they need
test-asan-build: $(ASAN_APP_DIR)/$(ASAN_TARGET) $(ASAN_RUN_EXECUTABLES)
ifeq ($(OS_NAME), Linux)
	@# A copy kept by an earlier compiler may have another soname, and would
	@# otherwise sit beside this one for test-asan-run to choose.
	@mkdir -p $(ASAN_KEPT_RUNTIME_DIR) && rm -f $(ASAN_KEPT_RUNTIME_DIR)/libasan.so.* $(ASAN_KEPT_RUNTIME_DIR)/libubsan.so.*
	@for lib in libasan.so libubsan.so; do \
		src=$$($(CC) -print-file-name=$$lib); \
		soname=$$(readelf -d "$$src" 2>/dev/null | sed -n 's/.*(SONAME).*\[\(.*\)\]$$/\1/p'); \
		if [ -z "$$soname" ]; then printf 'test-asan-build: no SONAME in %s\n' "$$src" >&2; exit 1; fi; \
		cp -fL "$$src" "$(ASAN_KEPT_RUNTIME_DIR)/$$soname" || exit 1; \
		printf '### Kept %s as %s ###\n' "$$src" "$(ASAN_KEPT_RUNTIME_DIR)/$$soname"; \
	done
else
	@printf "\033[0;31mSanitizer builds are currently only supported on Linux.\033[0m\n"
	@exit 1
endif

test-asan-run: ## Run what test-asan-build built, under the runtime it kept; compiles nothing
ifeq ($(OS_NAME), Linux)
	@RUN_TARGET=test-asan-run BUILD_TARGET=test-asan-build sh tools/test-run-check.sh \
		'$(ASAN_FLAGS_STAMP)' '$(CC) = $(CC_IDENTITY)' \
		'$(CXX) = $(CXX_IDENTITY)' '$(subst ','"'"',$(TEST_COMPILER))' \
		$(ASAN_APP_DIR)/$(ASAN_TARGET) $(ASAN_RUN_EXECUTABLES)
	@if [ -z "$(ASAN_KEPT_RUNTIME)" ]; then \
		printf '\033[0;31m\n### test-asan-run: no sanitizer runtime in %s ###\033[0m\n' "$(ASAN_KEPT_RUNTIME_DIR)" >&2; \
		printf 'Run make test-asan-build, with the same PREFIX and BUILD, first.\n' >&2; exit 1; fi
	@$(MAKE) --no-print-directory test-inputs
	$(call run-asan-programs,$(CURDIR)/$(ASAN_KEPT_RUNTIME),$(CURDIR)/$(ASAN_KEPT_RUNTIME_DIR):,$(ASAN_RUN_EXECUTABLES))
	@printf "\033[0;32m\nAll %s programs passed with ASan + UBSan.\033[0m\n" "$(words $(ASAN_RUN_EXECUTABLES))"
else
	@printf "\033[0;31mSanitizer builds are currently only supported on Linux.\033[0m\n"
	@exit 1
endif

test-ubsan: ## Alias for test-asan (ASan+UBSan run together)
test-ubsan: test-asan

clean: ## Remove all contents of the build directories.
# Removes ./build itself rather than the trees a particular invocation would
# have written to. Every tree the build makes is a sibling under ./build named
# for its configuration -- linux/release, linux/release-asan, linux/debug,
# linux/release-fuzz -- and naming them individually means a clean removes
# only the ones whose variables the current command line happens to expand to.
# `make clean` after `make BUILD=debug` left the whole debug tree behind, and
# no `clean` at any setting ever removed the fuzz tree.
#
# Leftover objects are worse than leftover disk. They are instrumented or
# built with different flags, they still link, and they still run, so the
# mistake surfaces as a result that disagrees with the source rather than as a
# build failure.
	-@rm -rvf ./build

clean-test-out: ## Remove test output (tests/out/jpeg, tests/out/png). Run 'make test' to regenerate.
	-@rm -rf $(TEST_OUT_JPEG) $(TEST_OUT_PNG) $(TEST_OUT_BMP)
	@mkdir -p $(TEST_OUT_JPEG) $(TEST_OUT_PNG) $(TEST_OUT_BMP)
	@echo "Test output dirs cleared. Run 'make test' to regenerate."

# Files will be as follows:
# /usr/local/lib/(SUITE)/
#   lib(SUITE)-(PROJECT)(BRANCH).so.(MAJOR).(MINOR)
#   lib(SUITE)-(PROJECT)(BRANCH).so.(MAJOR) link to previous
#   lib(SUITE)-(PROJECT)(BRANCH).so link to previous
# Where the dynamic loader configuration fragment goes. Overridable so a
# staged or user-prefix install has somewhere to write it; the default is the
# system location, which is what an ordinary `sudo make install` uses.
LDCONF_INSTALL_PATH ?= /etc/ld.so.conf.d

# What goes in the .pc Requires: field. Built from the same variables the
# compile uses, so a dependency on another branch cannot be named one way for
# the build and another way for consumers.
PC_REQUIRES := $(COMPRESS_PC) $(CUTIL_PC) $(COLOR_PC) $(MATH_PC)

# Where this project's own .pc file is installed. Defaults to the directory
# pkg-config is already being told to search, but separate from it so a
# staged install can write somewhere else without also redirecting lookups.
PKGCONFIG_INSTALL_PATH ?= $(PC_INSTALL_PATH)

# $(LDCONF_INSTALL_PATH)/(SUITE)-(PROJECT)(BRANCH).conf will point to $(LIB_INSTALL_PATH)/(SUITE)
# /usr/local/include/(SUITE)/(PROJECT)(BRANCH)
#   *.h copied from ./include/(PROJECT)
# /usr/local/share/pkgconfig
#   (SUITE)-(PROJECT)(BRANCH).pc created

install: ## Install the library globally, requires sudo
# Depends on all: install used to copy whatever happened to be in the build
# directory, so it could install a stale artifact or fail outright on a clean
# tree.
install: all
	# Installing the shared library.
	@mkdir -p $(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Linux)
# Install the .so file
	@cp $(APP_DIR)/$(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/
	@ln -f -s $(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)
	# Installing the ld configuration file.
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then mkdir -p $(LDCONF_INSTALL_PATH); fi
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then echo "$(LIB_INSTALL_PATH)/$(SUITE)" > $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf; fi
endif
ifeq ($(OS_NAME), Windows)
# The .dll goes in bin/, where the loader finds it once that directory is on
# PATH - Windows has no rpath. The import library goes where the .pc's -L
# points, lib/$(SUITE)/, as the .so does on Linux; in lib/ no -L named it.
	@mkdir -p $(BIN_INSTALL_PATH) $(LIB_INSTALL_PATH)/$(SUITE)
	@cp $(APP_DIR)/$(TARGET).a $(LIB_INSTALL_PATH)/$(SUITE)/
	@cp $(APP_DIR)/$(TARGET) $(BIN_INSTALL_PATH)/
endif
	# Installing the headers.
	# Removed first: this directory is owned entirely by this project and
	# branch, and copying over the top of it would leave headers behind that
	# have since been renamed or deleted.
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@mkdir -p $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@if [ -d include/ghoti.io ]; then \
		cp -r include/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@if [ -d $(GEN_DIR)/ghoti.io ]; then \
		cp -r $(GEN_DIR)/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@if [ -n "$$(find $(GEN_DIR) -maxdepth 1 -name '*.h' 2>/dev/null)" ]; then \
		mkdir -p $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ghoti.io/$(PROJECT); \
		cp $(GEN_DIR)/*.h $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ghoti.io/$(PROJECT)/; \
	fi
	# Installing the pkg-config files.
	@mkdir -p $(PKGCONFIG_INSTALL_PATH)
	@cat pkgconfig/$(SUITE)-$(PROJECT).pc | sed 's/(SUITE)/$(SUITE)/g; s/(PROJECT)/$(PROJECT)/g; s/(BRANCH)/$(BRANCH)/g; s/(VERSION)/$(VERSION)/g; s|(PC_LIB_DIR)|$(PC_LIB_DIR)|g; s|(PC_INCLUDE_DIR)|$(PC_INCLUDE_DIR)|g; s|(REQUIRES)|$(PC_REQUIRES)|g' > $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
ifeq ($(OS_NAME), Linux)
	# Running ldconfig.
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) installed"

uninstall: ## Delete the globally-installed files.  Requires sudo.
	# Deleting the shared library.
ifeq ($(OS_NAME), Linux)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)*
	# Deleting the ld configuration file.
	@rm -f $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf
endif
ifeq ($(OS_NAME), Windows)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(TARGET).a
	@rm -f $(BIN_INSTALL_PATH)/$(TARGET)
endif
	# Deleting the headers.
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	# Deleting the pkg-config files.
	@rm -f $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
	# Cleaning up (potentially) no longer needed directories.
	@rmdir --ignore-fail-on-non-empty $(INCLUDE_INSTALL_PATH)/$(SUITE)
	@rmdir --ignore-fail-on-non-empty $(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Linux)
	# Running ldconfig.
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) has been uninstalled"

debug: ## Build the project in DEBUG mode
	make all BUILD=debug

install-debug: ## Install the DEBUG library globally, requires sudo
	make install BUILD=debug

uninstall-debug: ## Delete the DEBUG globally-installed files.  Requires sudo.
	make uninstall BUILD=debug

test-debug: ## Make and run the Unit tests in DEBUG mode
	make test BUILD=debug

test-valgrind-debug: ## Run all tests under valgrind in DEBUG mode (Linux only)
	make test-valgrind BUILD=debug

watch-debug: ## Watch the file directory for changes and compile the target in DEBUG mode
	make watch BUILD=debug

test-watch-debug: ## Watch the file directory for changes and run the unit tests in DEBUG mode
	make test-watch BUILD=debug

docs: ## Generate the documentation in the ./docs subdirectory
	doxygen

docs-pdf: docs ## Generate the documentation as a pdf, at ./docs/(SUITE)-(PROJECT)(BRANCH).pdf
	cd ./docs/latex/ && make
	mv -f ./docs/latex/refman.pdf ./docs/$(SUITE)-$(PROJECT)$(BRANCH)-docs.pdf

cloc: ## Count the lines of code used in the project
	cloc src include tests Makefile

####################################################################
# Fuzz target (libFuzzer): PNG/APNG load and decode
####################################################################
FUZZ_CXX ?= clang++
# A fuzz harness without a sanitizer only reports hard crashes, so it walks past
# every out-of-bounds read that happens to land on mapped memory and every
# signed overflow.  Both were present in the JPEG decoder and neither was found
# until address and undefined-behaviour checking were turned on here.
# -fno-sanitize-recover=undefined so that undefined behaviour fails the run
# instead of printing a line into a log.  Without it UBSan reports and carries
# on, the fuzzer finds no crash, and the finding survives only as long as
# somebody is reading the output - which is how a signed-overflow shift in the
# EXIF reader once went unacted upon while all four harnesses reported it, and
# how a double-to-uint32 conversion in the PNG colour writer nearly did again.
# The same UBSAN_CHECKS list as the ASan gate, so the two cannot drift: clang
# already has float-cast-overflow inside "undefined", but naming it keeps one
# list rather than two that happen to agree today.
FUZZ_FLAGS := -fsanitize=fuzzer,address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1
FUZZ_LIB_FLAGS := -fsanitize=fuzzer-no-link,address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1
# Check if clang++ is available for fuzz
FUZZ_CXX_OK := $(shell which $(FUZZ_CXX) 2>/dev/null)

# The library itself must be instrumented, not just the harness.  ASan only
# checks accesses made by instrumented code, so a harness linked against the
# ordinary archive reports nothing for an out-of-bounds read inside the codec -
# which is exactly where the bugs are.  Build the sources once with clang and
# the same sanitizers, and link the harnesses against that.
FUZZ_CC := $(shell command -v clang 2>/dev/null)
FUZZ_OBJ_DIR := ./build/$(BUILD)-fuzz/objects
FUZZ_FLAGS_STAMP := $(FUZZ_OBJ_DIR)/.flags
FUZZ_LIBOBJECTS := $(patsubst src/%.c,$(FUZZ_OBJ_DIR)/%.o,$(SOURCES))

$(FUZZ_OBJ_DIR)/%.o: src/%.c $(FUZZ_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(FUZZ_CC) -std=c17 $(FUZZ_LIB_FLAGS) $(INCLUDE) -DGIMG_BUILD -c $< -MMD -MP -MF $(@:.o=.d) -o $@

FUZZ_DEPFILES := $(FUZZ_LIBOBJECTS:.o=.d)
-include $(FUZZ_DEPFILES)

FUZZ_LIBS := $(FUZZ_LIBOBJECTS) $(COMPRESS_LIBS) $(CUTIL_LIBS) $(COLOR_LIBS) $(MATH_LIBS)

# One directory per harness under tests/fuzz/corpus/<name>/, matching the rest
# of the suite. Only *.seed files are tracked; campaign units are gitignored.
FUZZ_ARTIFACTS := tests/out/fuzz
FUZZ_CORPUS := tests/fuzz/corpus
# Where libFuzzer puts the input it was holding when something went wrong:
# crash-, leak-, timeout-, oom- and slow-unit- files.
#
# With no -artifact_prefix it writes them into the working directory, which for
# every target here is the repository root. .gitignore has named those five
# shapes since the harnesses landed, so none was ever at risk of being
# committed - but a gitignore makes litter invisible rather than absent, and
# three slow-unit files sat in the root from 2026-10-02 until someone looked.
# tests/out is what .gitignore's own comment calls the place for stray output.
# A smoke-test length by default; for a real campaign: make fuzz FUZZ_TIME=3600
FUZZ_TIME ?= 60
# Build-target name, harness basename, corpus subdirectory.
FUZZ_HARNESSES := \
	png:fuzz_png_load:png_load \
	png-encode:fuzz_png_encode:png_encode \
	jpeg:fuzz_jpeg_load:jpeg_load \
	jpeg-encode:fuzz_jpeg_encode:jpeg_encode \
	bmp:fuzz_bmp_load:bmp_load \
	bmp-encode:fuzz_bmp_encode:bmp_encode \
	gif:fuzz_gif_load:gif_load \
	gif-encode:fuzz_gif_encode:gif_encode \
	tiff:fuzz_tiff_load:tiff_load \
	tiff-encode:fuzz_tiff_encode:tiff_encode \
	ico:fuzz_ico_load:ico_load \
	ico-encode:fuzz_ico_encode:ico_encode \
	webp:fuzz_webp_load:webp_load \
	webp-encode:fuzz_webp_encode:webp_encode

# $1 = make suffix (png), $2 = harness basename (fuzz_png_load), $3 = corpus dir
define fuzz-rule
fuzz-$1: $(FUZZ_LIBOBJECTS) ## Build the $2 fuzz harness (requires clang++)
	@if [ -z "$(FUZZ_CXX_OK)" ]; then \
		echo "fuzz-$1 requires $(FUZZ_CXX); install clang or set FUZZ_CXX"; exit 1; \
	fi
	@mkdir -p $(OBJ_DIR) $(APP_DIR) $(FUZZ_CORPUS)/$3
	$(FUZZ_CXX) $(CXXFLAGS) $(INCLUDE) $(FUZZ_FLAGS) -c tests/fuzz/$2.cpp -o $(OBJ_DIR)/$2.o
	$(FUZZ_CXX) $(FUZZ_FLAGS) -o $(APP_DIR)/$2$(EXE_EXTENSION) $(OBJ_DIR)/$2.o $(LDFLAGS) $(FUZZ_LIBS) $(LDLIBS)
	@echo "Fuzz harness: $(APP_DIR)/$2$(EXE_EXTENSION). Run: make fuzz-run-$3 FUZZ_TIME=$(FUZZ_TIME)"

fuzz-run-$3: fuzz-$1 ## Run the $3 fuzzer for $(FUZZ_TIME) seconds
	@mkdir -p $(FUZZ_CORPUS)/$3 $(FUZZ_ARTIFACTS)/$3
	@printf "\n### Fuzzing $3 for $(FUZZ_TIME)s ###\n"
	@# -artifact_prefix must end in a slash to mean a directory, and libFuzzer
	@# does not create it - hence the mkdir above.
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/$2$(EXE_EXTENSION) $(FUZZ_CORPUS)/$3 \
		-max_total_time=$(FUZZ_TIME) -print_final_stats=1 \
		-artifact_prefix=$(FUZZ_ARTIFACTS)/$3/
endef

$(foreach entry,$(FUZZ_HARNESSES),$(eval $(call fuzz-rule,$(word 1,$(subst :, ,$(entry))),$(word 2,$(subst :, ,$(entry))),$(word 3,$(subst :, ,$(entry))))))

fuzz: ## Build and run every fuzzer for $(FUZZ_TIME) seconds each
fuzz: $(addprefix fuzz-run-,$(foreach entry,$(FUZZ_HARNESSES),$(word 3,$(subst :, ,$(entry)))))

fuzz-clean: ## Remove the fuzz build (keeps the corpus)
	-@rm -rf ./build/$(BUILD)-fuzz

coverage: ## Build instrumented, run the tests, and report line coverage
# Cleans first because the object files would otherwise be reused without the
# instrumentation, then cleans and rebuilds at the end: leaving the
# instrumented objects behind would have a later `make` silently link them,
# and leaving the tree cleaned would break any sibling project that links
# this one. The cost is one extra build; coverage is not run often.
	@$(MAKE) --no-print-directory clean > /dev/null
# The instrumented build, the report and the restoration of the tree are one
# shell command so that the cleanup runs whatever fails. Letting a failure
# stop the recipe leaves the --coverage objects in build/, and the next
# ordinary `make` links them into a library that needs the gcov runtime; every
# later build then fails with undefined references to __gcov_init until
# somebody works out why.
#
# TEST_GATES is cleared because --coverage links the gcov runtime, which
# exports mangle_path. check-symbols is right to reject that in a shipping
# build and wrong to reject it here, and it made this target fail before it
# ever produced a report.
	@status=0; \
	$(MAKE) --no-print-directory test TEST_GATES= \
		EXTRA_CFLAGS="--coverage -O0 -U_FORTIFY_SOURCE" \
		EXTRA_LDFLAGS="--coverage" > /dev/null || status=$$?; \
	if [ $$status -eq 0 ]; then \
		tools/coverage.sh $(OBJ_DIR) || status=$$?; \
	else \
		printf "coverage: the instrumented test run failed; no report\n" >&2; \
	fi; \
	$(MAKE) --no-print-directory clean > /dev/null; \
	$(MAKE) --no-print-directory all > /dev/null; \
	exit $$status

help: ## Display this help
	@grep -E '^[ a-zA-Z_-]+:.*?## .*$$' Makefile | sort | sed 's/\([^:]*\):.*## \(.*\)/\1:\2/' | awk -F: '{name=$$1; sub(/^[^:]*:/, ""); printf "%-15s %s\n", name, $$0}' | sed "s/(SUITE)/$(SUITE)/g; s/(PROJECT)/$(PROJECT)/g; s/(BRANCH)/$(BRANCH)/g"


####################################################################
# Flag stamps
####################################################################
# Each build tree carries the flag string it was built with. The stamp is
# rewritten only when that string differs -- written to a scratch file,
# compared, moved into place only on a difference -- so its mtime moves on a
# flag change and on nothing else. The object rules above depend on it.
#
# This replaces listing `Makefile` as a prerequisite, which was too broad (a
# comment-only edit recompiled everything) and too narrow (a command-line
# override such as `make EXTRA_CFLAGS=-O2` changes no file's mtime and so was
# invisible).
#
# These rules sit at the end of the file for two reasons. A rule's target
# expands when make reads the line, so a stamp rule above its own OBJ_DIR
# definition has an empty target: not an error, just a rule that silently does
# not exist. And the first target in a makefile is the default goal, so a stamp
# rule above `all:` makes a bare `make` build the stamp and nothing else.
#
# Adding the stamp to "every rule that compiles" is easy to get wrong, because
# four of these rules spell their target as a variable -- $(TEST_HELPER_OBJ),
# $(PNG_TEST_UTILS_OBJ), $(JPEG_TEST_UTILS_OBJ), $(ASAN_TEST_HELPER_OBJ) --
# and so are invisible to any search for a target ending in `.o`. Enumerate by
# the recipe instead: a rule that runs a compile is a rule that needs the
# stamp. The exceptions are test-tsan, which rm -rf's its own tree first, and
# the fuzz-* targets, which are phony; both rebuild unconditionally.
#
# The check is behavioural, not textual. Build, change a flag, and every
# object's mtime must move; build again with the same flags and none may:
#
#   find $(BUILD_DIR) -name '*.o' -printf '%T@ %p\n'   # before and after
#   make test EXTRA_CXXFLAGS=-DDELIBERATELY_DIFFERENT
#
# A partial answer is worse than none: when only some rules carry the stamp, a
# C++ flag change rebuilds the C library and leaves the C++ tests stale.
.PHONY: force-flags

$(FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CFLAGS) $(CXXFLAGS) $(LDFLAGS) $(LDLIBS) $(INCLUDE)' \
		'cc: $(CC) = $(CC_IDENTITY)' 'c++: $(CXX) = $(CXX_IDENTITY)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(ASAN_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(ASAN_CFLAGS) $(ASAN_CXXFLAGS) $(ASAN_LDFLAGS) $(LDLIBS) $(INCLUDE)' \
		'cc: $(CC) = $(CC_IDENTITY)' 'c++: $(CXX) = $(CXX_IDENTITY)' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@

$(FUZZ_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(FUZZ_FLAGS) $(FUZZ_LIB_FLAGS) $(INCLUDE)' \
		'cc: $(FUZZ_CC) = $(subst ',,$(shell $(FUZZ_CC) --version 2>/dev/null | head -n 1))' > $@.new
	@cmp -s $@.new $@ 2>/dev/null && rm -f $@.new || mv -f $@.new $@
