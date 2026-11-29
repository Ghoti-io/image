// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Image.
//
// Ghoti.io Image is free software: you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License version 3 as
// published by the Free Software Foundation.

//! ref-image-rs: decode files with the image-rs decoders and write what they
//! decoded to, for tests/codec/test_second_reference.cpp.
//!
//!     ref-image-rs <bmp|gif|ico|jpeg|png|tiff|webp> <outdir> < paths
//!     ref-image-rs --version
//!
//! The protocol is ref-go-image's, so that one reader serves both: for path
//! number i (from 0) stdout gets
//!
//!     file   i  ok  <frames>  <what the decoder said it decoded>
//!     frame  i  k  <width>  <height>  <model>  <bits>     (once per frame)
//!     file   i  refused  <the decoder's error>
//!
//! with <outdir>/i.k.px holding frame k's samples, four per pixel, one byte
//! each at 8 bits or a little-endian u16 at 16, and a last line `end <n>`.
//!
//! Each format goes to one decoder, named here rather than sniffed:
//!
//!   bmp, ico   image::codecs::{bmp, ico}, image-rs's own readers
//!   gif        image::codecs::gif, frames composited by image-rs on the
//!              logical screen (the `gif` crate parses and expands LZW)
//!   png        image::codecs::png (the `png` crate); an APNG is read as its
//!              animation, every frame composited by image-rs
//!   webp       image-webp; an animation is read frame by frame, composited
//!              by image-webp on its canvas
//!   jpeg       jpeg-decoder, which reads lossless (SOF3) files as well as
//!              DCT ones
//!   tiff       image::codecs::tiff (the `tiff` crate), converted to RGBA by
//!              image
//!
//! "rgba" is straight alpha. jpeg-decoder's output is passed on as it came,
//! one, three or four samples a pixel ("gray-raw", "rgb-raw", "cmyk-raw"),
//! one byte a sample or two, without this program deciding the byte order of
//! a two-byte sample or whether a CMYK 0 is ink or paper; the comparison
//! states which it measured.

use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, BufWriter, Write};
use std::panic;
use std::path::Path;

use image::{AnimationDecoder, DynamicImage, ImageDecoder};

struct Frame {
    width: u32,
    height: u32,
    model: &'static str,
    bits: u32,
    px: Vec<u8>,
}

fn clean(s: &str) -> String {
    s.chars()
        .map(|c| if c == '\t' || c == '\n' || c == '\r' { ' ' } else { c })
        .collect()
}

fn from_dynamic(img: DynamicImage) -> Result<Frame, String> {
    let (width, height) = (img.width(), img.height());
    let color = img.color();
    let per = color.bytes_per_pixel() as u32 / color.channel_count() as u32;
    match img {
        DynamicImage::ImageRgb32F(_) | DynamicImage::ImageRgba32F(_) => {
            Err(format!("float samples ({:?}) are not compared", color))
        }
        _ if per == 2 => {
            let raw = img.to_rgba16().into_raw();
            let mut px = Vec::with_capacity(raw.len() * 2);
            for v in raw {
                px.extend_from_slice(&v.to_le_bytes());
            }
            Ok(Frame { width, height, model: "rgba", bits: 16, px })
        }
        _ => Ok(Frame {
            width,
            height,
            model: "rgba",
            bits: 8,
            px: img.to_rgba8().into_raw(),
        }),
    }
}

fn frames_of<'a, D: AnimationDecoder<'a>>(d: D) -> Result<Vec<Frame>, String> {
    let mut out = Vec::new();
    for f in d.into_frames() {
        let f = f.map_err(|e| e.to_string())?;
        if f.left() != 0 || f.top() != 0 {
            return Err(format!(
                "frame {} is at ({}, {}), not a whole canvas",
                out.len(),
                f.left(),
                f.top()
            ));
        }
        let buf = f.into_buffer();
        out.push(Frame {
            width: buf.width(),
            height: buf.height(),
            model: "rgba",
            bits: 8,
            px: buf.into_raw(),
        });
    }
    Ok(out)
}

fn still<D: ImageDecoder>(mut d: D) -> Result<(Vec<Frame>, String), String> {
    d.set_limits(image::Limits::no_limits()).map_err(|e| e.to_string())?;
    let what = format!("{:?}", d.color_type());
    let img = DynamicImage::from_decoder(d).map_err(|e| e.to_string())?;
    Ok((vec![from_dynamic(img)?], what))
}

fn webp(path: &Path) -> Result<(Vec<Frame>, String), String> {
    let r = BufReader::new(File::open(path).map_err(|e| e.to_string())?);
    let mut d = image_webp::WebPDecoder::new(r).map_err(|e| e.to_string())?;
    let (w, h) = d.dimensions();
    let alpha = d.has_alpha();
    let size = d
        .output_buffer_size()
        .ok_or_else(|| "no output size".to_string())?;
    let channels = if alpha { 4 } else { 3 };
    let widen = |buf: &[u8]| -> Vec<u8> {
        if alpha {
            return buf.to_vec();
        }
        let mut px = Vec::with_capacity(buf.len() / 3 * 4);
        for p in buf.chunks_exact(3) {
            px.extend_from_slice(&[p[0], p[1], p[2], 255]);
        }
        px
    };
    let mut buf = vec![0u8; size];
    let mut out = Vec::new();
    if d.is_animated() {
        let n = d.num_frames();
        for _ in 0..n {
            d.read_frame(&mut buf).map_err(|e| e.to_string())?;
            out.push(Frame { width: w, height: h, model: "rgba", bits: 8, px: widen(&buf) });
        }
        return Ok((out, format!("animated, {} frames, {} channels", n, channels)));
    }
    d.read_image(&mut buf).map_err(|e| e.to_string())?;
    out.push(Frame { width: w, height: h, model: "rgba", bits: 8, px: widen(&buf) });
    Ok((out, format!("still, {} channels", channels)))
}

fn jpeg(path: &Path) -> Result<(Vec<Frame>, String), String> {
    let r = BufReader::new(File::open(path).map_err(|e| e.to_string())?);
    let mut d = jpeg_decoder::Decoder::new(r);
    let raw = d.decode().map_err(|e| e.to_string())?;
    let info = d.info().ok_or_else(|| "no image information".to_string())?;
    let (width, height) = (info.width as u32, info.height as u32);
    let n = width as usize * height as usize;
    use jpeg_decoder::PixelFormat;
    let channels = match info.pixel_format {
        PixelFormat::L8 | PixelFormat::L16 => 1,
        PixelFormat::RGB24 => 3,
        PixelFormat::CMYK32 => 4,
    };
    // How many bytes a sample takes is read from the length rather than from
    // the pixel format's name: a frame of more than eight bits comes back two
    // bytes a sample whatever the name says (RGB24 included). The bytes are
    // passed on in the order they came; the comparison is told so ("-raw")
    // and says which order it measured.
    if raw.len() != n * channels && raw.len() != n * channels * 2 {
        return Err(format!(
            "{:?}: {} bytes for {} pixels",
            info.pixel_format,
            raw.len(),
            n
        ));
    }
    let bits = if raw.len() == n * channels { 8 } else { 16 };
    let model = match channels {
        1 => "gray-raw",
        3 => "rgb-raw",
        _ => "cmyk-raw",
    };
    let px = raw;
    let what = format!("{:?} {:?}", info.coding_process, info.pixel_format);
    Ok((vec![Frame { width, height, model, bits, px }], what))
}

fn decode(format: &str, path: &Path) -> Result<(Vec<Frame>, String), String> {
    let open = || -> Result<BufReader<File>, String> {
        Ok(BufReader::new(File::open(path).map_err(|e| e.to_string())?))
    };
    match format {
        "bmp" => still(image::codecs::bmp::BmpDecoder::new(open()?).map_err(|e| e.to_string())?),
        "ico" => still(image::codecs::ico::IcoDecoder::new(open()?).map_err(|e| e.to_string())?),
        "gif" => {
            let d = image::codecs::gif::GifDecoder::new(open()?).map_err(|e| e.to_string())?;
            let f = frames_of(d)?;
            let what = format!("{} frames, composited", f.len());
            Ok((f, what))
        }
        "png" => {
            let mut d = image::codecs::png::PngDecoder::new(open()?).map_err(|e| e.to_string())?;
            if d.is_apng().map_err(|e| e.to_string())? {
                d.set_limits(image::Limits::no_limits()).map_err(|e| e.to_string())?;
                let what = format!("APNG {:?}", d.color_type());
                let f = frames_of(d.apng().map_err(|e| e.to_string())?)?;
                return Ok((f, what));
            }
            still(d)
        }
        "tiff" => still(image::codecs::tiff::TiffDecoder::new(open()?).map_err(|e| e.to_string())?),
        "webp" => webp(path),
        "jpeg" => jpeg(path),
        _ => Err(format!("no such format: {}", format)),
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 2 && args[1] == "--version" {
        println!("image-rs {}", env!("REF_IMAGE_RS_VERSIONS"));
        return;
    }
    if args.len() != 3 {
        eprintln!("usage: ref-image-rs <bmp|gif|ico|jpeg|png|tiff|webp> <outdir> < paths");
        std::process::exit(2);
    }
    let (format, outdir) = (args[1].as_str(), Path::new(&args[2]));
    if !["bmp", "gif", "ico", "jpeg", "png", "tiff", "webp"].contains(&format) {
        eprintln!("ref-image-rs: no such format: {}", format);
        std::process::exit(2);
    }
    // A decoder that panics has refused the file; the panic message is the
    // reason, and the default hook's report on stderr is not wanted.
    panic::set_hook(Box::new(|_| {}));
    let stdout = io::stdout();
    let mut out = BufWriter::new(stdout.lock());
    let mut n = 0usize;
    for line in io::stdin().lock().lines() {
        let path = line.unwrap_or_else(|e| {
            eprintln!("ref-image-rs: reading paths: {}", e);
            std::process::exit(2);
        });
        let i = n;
        n += 1;
        let p = Path::new(&path).to_path_buf();
        let got = panic::catch_unwind(|| decode(format, &p));
        let got = match got {
            Ok(r) => r,
            Err(e) => {
                let msg = e
                    .downcast_ref::<String>()
                    .cloned()
                    .or_else(|| e.downcast_ref::<&str>().map(|s| s.to_string()))
                    .unwrap_or_else(|| "?".into());
                Err(format!("panic: {}", msg))
            }
        };
        match got {
            Err(e) => {
                writeln!(out, "file\t{}\trefused\t{}", i, clean(&e)).unwrap();
            }
            Ok((frames, what)) => {
                for (k, f) in frames.iter().enumerate() {
                    let name = outdir.join(format!("{}.{}.px", i, k));
                    if let Err(e) = fs::write(&name, &f.px) {
                        eprintln!("ref-image-rs: {}: {}", name.display(), e);
                        std::process::exit(2);
                    }
                }
                writeln!(out, "file\t{}\tok\t{}\t{}", i, frames.len(), clean(&what)).unwrap();
                for (k, f) in frames.iter().enumerate() {
                    writeln!(
                        out,
                        "frame\t{}\t{}\t{}\t{}\t{}\t{}",
                        i, k, f.width, f.height, f.model, f.bits
                    )
                    .unwrap();
                }
            }
        }
    }
    writeln!(out, "end\t{}", n).unwrap();
}
