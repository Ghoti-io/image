# Reporting a vulnerability

Report it privately, through GitHub's private vulnerability reporting on this
repository (the Security tab, "Report a vulnerability"), rather than in a
public issue. The input file, the call that misbehaves, the commit you tested
and the platform are what make a report easiest to act on.

## No support and no warranty

This library has not been released, and no version of it is supported. Nothing
here promises a response, a fix, a timeline, an advisory or credit.

The library is distributed under the GNU Lesser General Public License version
3, WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
or FITNESS FOR A PARTICULAR PURPOSE. The disclaimer of warranty and the
limitation of liability are sections 15 and 16 of the GNU General Public
License (`COPYING`), which the Lesser General Public License incorporates.
Nothing in this file, or anywhere else in the documentation, changes them.

## What is worth reporting

- A read or write outside a buffer, a use after free, or undefined behaviour
  reached from the contents of a file or stream, including one that only a
  sanitizer sees.
- A load, decode, save or operation that allocates more than the limits it was
  given allow (`max_memory`, `max_decoded_pixels`, the frame and metadata
  caps), or that does work far out of proportion to its input under them.
- Metadata that a metadata policy asked to remove (`GIMG_META_STRIP_GPS`,
  `GIMG_META_DROP_ALL`) reaching the output.
- A refused save that wrote bytes to the caller's stream.

## Things that are deliberate

- **The limits are the caller's.** `GIMG_LIMIT_NONE` lifts a limit, and a
  program that lifts one has chosen to trust its input that far.
- **Calls made outside a limits scope are not capped.** A direct operation or
  raster creation without limits is bounded only by what the caller asked for;
  the `_with_limits` variants exist for callers who want a cap there.
- **The library never opens a file.** Every read and write goes through a
  stream the caller made, so which files are read is the caller's decision.
