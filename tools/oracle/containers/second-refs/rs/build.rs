// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Image.
//
// Ghoti.io Image is free software: you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License version 3 as
// published by the Free Software Foundation.

// Record which versions of the decoders were compiled in, from the Cargo.lock
// the build was held to (--locked), so that `--version` names what answers
// rather than what was asked for.
use std::fs;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=Cargo.lock");
    let lock = fs::read_to_string("Cargo.lock").expect("Cargo.lock");
    let wanted = ["image", "image-webp", "gif", "png", "jpeg-decoder", "tiff"];
    let mut found: Vec<String> = Vec::new();
    let mut name = String::new();
    for line in lock.lines() {
        if let Some(v) = line.strip_prefix("name = \"") {
            name = v.trim_end_matches('"').to_string();
        } else if let Some(v) = line.strip_prefix("version = \"") {
            if wanted.contains(&name.as_str()) {
                found.push(format!("{} {}", name, v.trim_end_matches('"')));
            }
        }
    }
    found.sort();
    if found.len() != wanted.len() {
        panic!("Cargo.lock does not name each of {:?} once: {:?}", wanted, found);
    }
    let rustc = std::env::var("RUSTC").unwrap_or_else(|_| "rustc".into());
    let out = Command::new(rustc).arg("--version").output().expect("rustc --version");
    let rv = String::from_utf8_lossy(&out.stdout);
    let rv = rv.split_whitespace().nth(1).unwrap_or("?").to_string();
    println!("cargo:rustc-env=REF_IMAGE_RS_VERSIONS=rustc {}, {}", rv, found.join(", "));
}
