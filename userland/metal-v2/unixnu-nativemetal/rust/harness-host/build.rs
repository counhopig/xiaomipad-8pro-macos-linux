// SPDX-License-Identifier: BSD-2-Clause-Patent
//! Compile `cpp/pm4-a740` into a static archive so `nm-harness` can emit live Adreno 740
//! Sysmem / GMEM / Multi-Draw PM4 IBs directly against real `sheng` silicon over NMRP.

use std::env;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    let repo_root = manifest_dir.join("../..");
    let pm4_dir = repo_root.join("cpp/pm4-a740");
    let schema_inc = repo_root.join("schema/include");
    let pm4_inc = pm4_dir.join("include");
    let mesa_inc = pm4_dir.join("third_party/mesa-registers/generated");
    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR"));

    println!("cargo:rerun-if-changed={}", pm4_dir.join("src").display());
    println!("cargo:rerun-if-changed={}", pm4_dir.join("include").display());
    println!("cargo:rerun-if-changed={}", schema_inc.display());

    // The Frame #2 shader fixtures are local products of the Metal -> ir3 pipeline (assets/ is
    // git-ignored), so a clean clone may lack them. Generate the suite's constants here: embed
    // each file that exists, stub the ones missing, and let the suite skip gracefully instead of
    // failing to compile.
    let frame2_assets = [
        ("F2_V6_VS_PNTC_IR3", "frame2_v6/f2_v6_vs_pntc.ir3.bin"),
        ("F2_V6_FS_PNTC_IR3", "frame2_v6/f2_v6_fs_pntc.ir3.bin"),
        ("F2_FS_FULL16_THREAD64_IR3", "frame2_v6/f2_fs_full16_thread64.ir3.bin"),
        ("F2_FS_PVTMEM_SPILL_IR3", "frame2_v6/f2_fs_pvtmem_spill.ir3.bin"),
        ("F2_CS_LONG_GT127_IR3", "frame2_v6/f2_cs_long_instrlen_gt127.ir3.bin"),
        ("F2_V8_VS_HALF4_IO_IR3", "frame2_v8/f2_v8_vs_half4_io.ir3.bin"),
        ("F2_V8_FS_HALF4_IO_IR3", "frame2_v8/f2_v8_fs_half4_io.ir3.bin"),
        ("F2_V9_CS_SSBO8_IR3", "frame2_v9/f2_v9_cs_ssbo8.ir3.bin"),
    ];
    let mut generated = String::new();
    let mut all_present = true;
    for (name, rel) in frame2_assets {
        let path = manifest_dir.join("assets").join(rel);
        println!("cargo:rerun-if-changed={}", path.display());
        if path.is_file() {
            generated.push_str(&format!(
                "const {name}: &[u8] = include_bytes!(concat!(env!(\"CARGO_MANIFEST_DIR\"), \"/assets/{rel}\"));\n"
            ));
        } else {
            generated.push_str(&format!("const {name}: &[u8] = &[];\n"));
            all_present = false;
        }
    }
    generated.push_str(&format!("const F2_FRAME2_ASSETS_PRESENT: bool = {all_present};\n"));
    std::fs::write(out_dir.join("frame2_assets.rs"), generated)
        .expect("write frame2_assets.rs");

    let sources = [
        "ib_writer.cpp",
        "emitter.cpp",
        "sysmem_3d.cpp",
        "gmem_a740.cpp",
        "ubwc_a740.cpp",
        "descriptors_a740.cpp",
    ];

    let cxx = env::var("CXX").unwrap_or_else(|_| "c++".to_string());
    let ar = env::var("AR").unwrap_or_else(|_| "ar".to_string());

    let mut objects: Vec<PathBuf> = Vec::with_capacity(sources.len());
    for src in sources {
        let src_path = pm4_dir.join("src").join(src);
        let obj_path = out_dir.join(format!("{}.o", src.trim_end_matches(".cpp")));
        let status = Command::new(&cxx)
            .args([
                "-std=c++20",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Wno-missing-field-initializers",
                "-c",
            ])
            .arg(format!("-I{}", schema_inc.display()))
            .arg(format!("-I{}", pm4_inc.display()))
            .arg(format!("-I{}", mesa_inc.display()))
            .arg(&src_path)
            .arg("-o")
            .arg(&obj_path)
            .status()
            .unwrap_or_else(|e| panic!("failed to invoke C++ compiler `{cxx}`: {e}"));
        assert!(
            status.success(),
            "compiling {} failed with status {status}",
            src_path.display()
        );
        objects.push(obj_path);
    }

    let lib_path = out_dir.join("libpm4_a740_harness.a");
    let mut ar_cmd = Command::new(&ar);
    ar_cmd.arg("rcs").arg(&lib_path);
    for obj in &objects {
        ar_cmd.arg(obj);
    }
    let ar_status = ar_cmd
        .status()
        .unwrap_or_else(|e| panic!("failed to invoke archiver `{ar}`: {e}"));
    assert!(ar_status.success(), "archiving libpm4_a740_harness.a failed");

    println!("cargo:rustc-link-search=native={}", out_dir.display());
    println!("cargo:rustc-link-lib=static=pm4_a740_harness");
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_else(|_| "linux".to_string());
    if target_os == "macos" {
        println!("cargo:rustc-link-lib=c++");
    } else {
        println!("cargo:rustc-link-lib=stdc++");
    }
}
