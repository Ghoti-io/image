/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Image.
 *
 * Ghoti.io Image is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Image is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file macros.h
 * @brief Cross-compiler macros and utilities for the Ghoti.io Image library
 *
 * This header provides cross-compiler macros for common functionality
 * such as marking unused parameters, deprecated functions, and utility
 * macros for array operations.
 */

#ifndef GHOTI_IO_GIMG_MACROS_H
#define GHOTI_IO_GIMG_MACROS_H

// Included here so that the symbol renames are in effect in every translation
// unit before any declaration they apply to.
#include <ghoti.io/image/namespace.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Cross-compiler macro for marking a function parameter as unused
 *
 * Use this macro to suppress compiler warnings about unused parameters.
 * Works with GCC, Clang, and MSVC.
 *
 * @param X The parameter name to mark as unused
 *
 * Example:
 * @code
 * void my_function(int GIMG_MAYBE_UNUSED(param)) {
 *     // param is intentionally unused
 * }
 * @endcode
 */
#if defined(__GNUC__) || defined(__clang__)
#define GIMG_MAYBE_UNUSED(X) __attribute__((unused)) X

#elif defined(_MSC_VER)
#define GIMG_MAYBE_UNUSED(X) (void)(X)

#else
#define GIMG_MAYBE_UNUSED(X) X

#endif

/**
 * @brief Marks a function whose result must not be ignored.
 *
 * Every function of this library that returns a GIMG_Result carries it, the
 * public ones and the internal ones alike: a GIMG_Result reports something
 * that did not happen, and dropping one is how a failed allocation turns
 * into a file written without the data it was meant to hold. The compiler
 * then warns at every call that discards the result.
 *
 * In C++17 and later it is `[[nodiscard]]`, which an explicit cast to `void`
 * silences; in C and older C++ it is GCC's and clang's `warn_unused_result`,
 * which GCC reports even through a cast. It goes first in a declaration, or
 * straight after GIMG_API, so that the C++ form is in a place the standard
 * allows an attribute.
 */
#if defined(__cplusplus) && __cplusplus >= 201703L
#define GIMG_NODISCARD [[nodiscard]]
#elif defined(__GNUC__) || defined(__clang__)
#define GIMG_NODISCARD __attribute__((warn_unused_result))
#else
#define GIMG_NODISCARD
#endif

/**
 * @brief Cross-compiler macro for marking a function as deprecated
 *
 * Use this macro to mark functions that are deprecated and will be
 * removed in a future version. Works with GCC, Clang, and MSVC.
 *
 * Example:
 * @code
 * GIMG_DEPRECATED
 * void old_function(void);
 * @endcode
 */
#if defined(__GNUC__) || defined(__clang__)
#define GIMG_DEPRECATED __attribute__((deprecated))

#elif defined(_MSC_VER)
#define GIMG_DEPRECATED __declspec(deprecated)

#else
#define GIMG_DEPRECATED

#endif

/**
 * @brief API export macro for cross-platform library symbols
 *
 * Use this macro to mark functions that should be exported from the
 * shared library. Automatically handles Windows DLL export/import
 * and Unix symbol visibility.
 *
 * On Windows, code that links the static archive rather than the DLL must
 * define GIMG_STATIC: dllimport makes the compiler reference __imp_ thunks,
 * which only a DLL's import library provides. The test suite links the
 * archive, so the Makefile defines it there.
 *
 * Example:
 * @code
 * GIMG_API void public_function(void);
 * @endcode
 */
#ifdef __cplusplus
#define GIMG_EXTERN extern "C"
#else
#define GIMG_EXTERN
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
#ifdef GIMG_BUILD
#define GIMG_API GIMG_EXTERN __declspec(dllexport)
#elif defined(GIMG_STATIC)
#define GIMG_API GIMG_EXTERN
#else
#define GIMG_API GIMG_EXTERN __declspec(dllimport)
#endif
#else
#define GIMG_API GIMG_EXTERN __attribute__((visibility("default")))
#endif

/**
 * @brief Marks an exported *variable* as part of the public API.
 *
 * Same visibility as GIMG_API, but without the `extern "C"`.  A variable
 * declaration cannot carry a redundant linkage specification - `extern "C"
 * extern int x;` is ill-formed in C++ - so a declaration that needs both
 * `extern` and export uses this and sits inside the header's `extern "C"`
 * block like every other declaration, and so does the definition.
 *
 * Every exported variable carries it - the GIMG_PIXEL_* format constants are
 * the ones there are - and `make check-symbols` refuses a public `extern`
 * declaration without it. On Windows a program linking the DLL must import a
 * variable through its `__imp_` pointer: declared plain `extern`, the
 * constants linked only because MinGW's linker auto-imports what it can (and
 * not at all under `--disable-auto-import`), and an MSVC-built program could
 * not have linked them.
 */
#if defined(_WIN32) || defined(__CYGWIN__)
#ifdef GIMG_BUILD
#define GIMG_API_DATA __declspec(dllexport)
#elif defined(GIMG_STATIC)
#define GIMG_API_DATA
#else
#define GIMG_API_DATA __declspec(dllimport)
#endif
#else
#define GIMG_API_DATA __attribute__((visibility("default")))
#endif

/**
 * @brief Internal API export macro for testing
 *
 * This macro is used to export internal functions that are needed for testing
 * but should not be part of the public API. These functions are only exported
 * when GIMG_TEST_BUILD is defined during library compilation.
 *
 * Example:
 * @code
 * GIMG_INTERNAL_API void internal_function(void);
 * @endcode
 */
#ifdef GIMG_TEST_BUILD
#define GIMG_INTERNAL_API GIMG_API
#else
#define GIMG_INTERNAL_API
#endif

/**
 * @brief Macro for declaring a function to be run at library initialization
 *
 * Functions declared with this macro are automatically called when the library
 * is loaded, before main() is executed. This is useful for module
 * initialization, such as allocating global resources or setting up internal
 * data structures.
 *
 * Works with GCC, Clang, MinGW, and MSVC. On unsupported compilers, this macro
 * is a no-op.
 *
 * @param function_name The name of the function to be called at startup
 *
 * Example:
 * @code
 * GIMG_INIT_FUNCTION(my_module_constructor) {
 *     // Initialize module resources
 *     my_module_init();
 * }
 * @endcode
 *
 * @note The function must be declared as `static void function_name(void)`
 * @note Multiple init functions may be declared; execution order is not
 * guaranteed
 */
#ifdef _MSC_VER // If using Visual Studio

#include <windows.h>

// Define the startup macro for Visual Studio
#define GIMG_INIT_FUNCTION(function_name)                                      \
  __pragma(section(".CRT$XCU", read)) __declspec(allocate(".CRT$XCU")) void (  \
      *function_name##_init)(void) = function_name;                            \
  static void function_name(void)

#elif defined(__GNUC__) || defined(__clang__) || defined(__MINGW32__) ||       \
    defined(__MINGW64__) // If using GCC/Clang/MinGW

// Define the startup macro for GCC/Clang/MinGW
#define GIMG_INIT_FUNCTION(function_name)                                      \
  __attribute__((constructor)) static void function_name(void)

#else // Other compilers (add more cases as needed)

// Default no-op macro for unsupported compilers
#define GIMG_INIT_FUNCTION(function_name)

#endif

/**
 * @brief Macro for declaring a function to be run at library shutdown
 *
 * Functions declared with this macro are automatically called when the library
 * is unloaded, after main() returns. This is useful for module cleanup,
 * such as freeing global resources or destroying internal data structures.
 *
 * Works with GCC, Clang, MinGW, and MSVC. On unsupported compilers, this macro
 * is a no-op.
 *
 * @param function_name The name of the function to be called at shutdown
 *
 * Example:
 * @code
 * GIMG_CLEANUP_FUNCTION(my_module_destructor) {
 *     // Clean up module resources
 *     my_module_cleanup();
 * }
 * @endcode
 *
 * @note The function must be declared as `static void function_name(void)`
 * @note Multiple cleanup functions may be declared; execution order is not
 * guaranteed
 */
#ifdef _MSC_VER // If using Visual Studio

// Define the cleanup macro for Visual Studio
#define GIMG_CLEANUP_FUNCTION(function_name)                                   \
  __pragma(section(".CRT$XTU", read)) __declspec(allocate(".CRT$XTU")) void (  \
      *function_name##_cleanup)(void) = function_name;                         \
  static void function_name(void)

#elif defined(__GNUC__) || defined(__clang__) || defined(__MINGW32__) ||       \
    defined(__MINGW64__) // If using GCC/Clang/MinGW

// Define the cleanup macro for GCC/Clang/MinGW
#define GIMG_CLEANUP_FUNCTION(function_name)                                   \
  __attribute__((destructor)) static void function_name(void)

#else // Other compilers (add more cases as needed)

// Default no-op macro for unsupported compilers
#define GIMG_CLEANUP_FUNCTION(function_name)

#endif

/**
 * @brief Compile-time array size helper
 *
 * Calculates the number of elements in a statically-allocated array.
 * This is a compile-time constant and safe to use in constant expressions.
 *
 * @param a The array (not a pointer)
 * @return The number of elements in the array
 *
 * Example:
 * @code
 * int arr[10];
 * size_t count = GIMG_ARRAY_SIZE(arr);  // count = 10
 * @endcode
 */
#ifndef GIMG_ARRAY_SIZE
#define GIMG_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

/**
 * @brief Bit manipulation macro
 *
 * Creates a bitmask with a single bit set at the specified position.
 *
 * @param x The bit position (0-based)
 * @return A bitmask with bit x set
 *
 * Example:
 * @code
 * unsigned int flags = GIMG_BIT(3);  // flags = 0x08
 * @endcode
 */
#ifndef GIMG_BIT
#define GIMG_BIT(x) (1u << (x))
#endif

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_MACROS_H
