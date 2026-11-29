// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Image.
//
// Ghoti.io Image is free software: you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License version 3 as
// published by the Free Software Foundation.

// ref-go-image: decode files with Go's standard library and golang.org/x/image
// and write what they decoded to, for tests/codec/test_second_reference.cpp.
//
//	ref-go-image <jpeg|png|tiff> <outdir> < paths
//	ref-go-image --version
//
// Each line of stdin is a path. The decoder is the package for the named
// format, called directly rather than through image.Decode, so that a file
// another package would claim is still put to the one under test. For path
// number i (from 0) stdout gets one of
//
//	file	i	ok	1	<the decoded type>
//	frame	i	0	<width>	<height>	<model>	<bits>
//	file	i	refused	<the decoder's error>
//
// and <outdir>/i.0.px holds the samples: four per pixel, row-major, one byte
// each at 8 bits or a little-endian uint16 at 16. The model says what the four
// are: "rgba" (straight alpha), "rgba-premul" (alpha-premultiplied, as Go's
// image.RGBA and image.RGBA64 hold them) or "cmyk" (ink, 0 = none, as Go's
// image.CMYK holds it). The last line is
//
//	end	<number of paths read>
//
// which the reader checks against the number it sent, so that a run cut short
// is not read as a run that decoded fewer files.
//
// Nothing here converts a colour that the decoder did not: a YCbCr image is
// turned into RGB with color.YCbCrToRGB, Go's own conversion, sample by
// sample, and a premultiplied image is written premultiplied.
package main

import (
	"bufio"
	"fmt"
	"image"
	"image/color"
	"image/jpeg"
	"image/png"
	"io"
	"os"
	"path/filepath"
	"runtime/debug"
	"strings"

	"golang.org/x/image/tiff"
)

func clean(s string) string {
	return strings.Map(func(r rune) rune {
		if r == '\t' || r == '\n' || r == '\r' {
			return ' '
		}
		return r
	}, s)
}

func decode(format string, r io.Reader) (img image.Image, err error) {
	defer func() {
		if p := recover(); p != nil {
			img = nil
			err = fmt.Errorf("panic: %v", p)
		}
	}()
	switch format {
	case "jpeg":
		return jpeg.Decode(r)
	case "png":
		return png.Decode(r)
	case "tiff":
		return tiff.Decode(r)
	}
	return nil, fmt.Errorf("no such format: %s", format)
}

// samples returns the model, the depth and the samples of img.
func samples(img image.Image) (string, int, []byte) {
	b := img.Bounds()
	w, h := b.Dx(), b.Dy()
	switch m := img.(type) {
	case *image.CMYK:
		out := make([]byte, 0, w*h*4)
		for y := b.Min.Y; y < b.Max.Y; y++ {
			i := m.PixOffset(b.Min.X, y)
			out = append(out, m.Pix[i:i+w*4]...)
		}
		return "cmyk", 8, out
	case *image.YCbCr:
		out := make([]byte, 0, w*h*4)
		for y := b.Min.Y; y < b.Max.Y; y++ {
			for x := b.Min.X; x < b.Max.X; x++ {
				yy := m.Y[m.YOffset(x, y)]
				ci := m.COffset(x, y)
				r, g, bl := color.YCbCrToRGB(yy, m.Cb[ci], m.Cr[ci])
				out = append(out, r, g, bl, 255)
			}
		}
		return "rgba", 8, out
	case *image.RGBA:
		out := make([]byte, 0, w*h*4)
		for y := b.Min.Y; y < b.Max.Y; y++ {
			i := m.PixOffset(b.Min.X, y)
			out = append(out, m.Pix[i:i+w*4]...)
		}
		return "rgba-premul", 8, out
	case *image.RGBA64:
		out := make([]byte, 0, w*h*8)
		for y := b.Min.Y; y < b.Max.Y; y++ {
			for x := b.Min.X; x < b.Max.X; x++ {
				c := m.RGBA64At(x, y)
				for _, v := range []uint16{c.R, c.G, c.B, c.A} {
					out = append(out, byte(v), byte(v>>8))
				}
			}
		}
		return "rgba-premul", 16, out
	case *image.Gray16, *image.NRGBA64, *image.Alpha16:
		out := make([]byte, 0, w*h*8)
		for y := b.Min.Y; y < b.Max.Y; y++ {
			for x := b.Min.X; x < b.Max.X; x++ {
				c := color.NRGBA64Model.Convert(img.At(x, y)).(color.NRGBA64)
				for _, v := range []uint16{c.R, c.G, c.B, c.A} {
					out = append(out, byte(v), byte(v>>8))
				}
			}
		}
		return "rgba", 16, out
	}
	out := make([]byte, 0, w*h*4)
	for y := b.Min.Y; y < b.Max.Y; y++ {
		for x := b.Min.X; x < b.Max.X; x++ {
			c := color.NRGBAModel.Convert(img.At(x, y)).(color.NRGBA)
			out = append(out, c.R, c.G, c.B, c.A)
		}
	}
	return "rgba", 8, out
}

func describe(img image.Image) string {
	if m, ok := img.(*image.YCbCr); ok {
		return fmt.Sprintf("%T %v", img, m.SubsampleRatio)
	}
	return fmt.Sprintf("%T", img)
}

func version() string {
	info, ok := debug.ReadBuildInfo()
	if !ok {
		return ""
	}
	xi := "?"
	for _, d := range info.Deps {
		if d.Path == "golang.org/x/image" {
			xi = d.Version
		}
	}
	return fmt.Sprintf("go-image %s golang.org/x/image %s", info.GoVersion, xi)
}

func main() {
	if len(os.Args) == 2 && os.Args[1] == "--version" {
		v := version()
		if v == "" {
			fmt.Fprintln(os.Stderr, "ref-go-image: no build information")
			os.Exit(2)
		}
		fmt.Println(v)
		return
	}
	if len(os.Args) != 3 {
		fmt.Fprintln(os.Stderr, "usage: ref-go-image <jpeg|png|tiff> <outdir> < paths")
		os.Exit(2)
	}
	format, outdir := os.Args[1], os.Args[2]
	if format != "jpeg" && format != "png" && format != "tiff" {
		fmt.Fprintf(os.Stderr, "ref-go-image: no such format: %s\n", format)
		os.Exit(2)
	}
	stdout := bufio.NewWriter(os.Stdout)
	defer stdout.Flush()
	in := bufio.NewScanner(os.Stdin)
	in.Buffer(make([]byte, 1<<16), 1<<20)
	n := 0
	for in.Scan() {
		path := in.Text()
		i := n
		n++
		f, err := os.Open(path)
		if err != nil {
			fmt.Fprintf(stdout, "file\t%d\trefused\t%s\n", i, clean(err.Error()))
			continue
		}
		img, err := decode(format, bufio.NewReader(f))
		f.Close()
		if err != nil {
			fmt.Fprintf(stdout, "file\t%d\trefused\t%s\n", i, clean(err.Error()))
			continue
		}
		model, bits, px := samples(img)
		name := filepath.Join(outdir, fmt.Sprintf("%d.0.px", i))
		if err := os.WriteFile(name, px, 0o644); err != nil {
			fmt.Fprintf(os.Stderr, "ref-go-image: %v\n", err)
			os.Exit(2)
		}
		b := img.Bounds()
		fmt.Fprintf(stdout, "file\t%d\tok\t1\t%s\n", i, clean(describe(img)))
		fmt.Fprintf(stdout, "frame\t%d\t0\t%d\t%d\t%s\t%d\n", i, b.Dx(), b.Dy(), model, bits)
	}
	if err := in.Err(); err != nil {
		fmt.Fprintf(os.Stderr, "ref-go-image: reading paths: %v\n", err)
		os.Exit(2)
	}
	fmt.Fprintf(stdout, "end\t%d\n", n)
}
