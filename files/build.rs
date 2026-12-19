// Embeds QuasarFiles.manifest (long paths, per-monitor DPI, common controls 6) with the MSVC
// linker itself, so no resource compiler or extra crate is needed.
fn main() {
    println!("cargo:rerun-if-changed=QuasarFiles.manifest");
    println!("cargo:rerun-if-changed=build.rs");
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        let dir = std::env::var("CARGO_MANIFEST_DIR").unwrap();
        println!("cargo:rustc-link-arg-bins=/MANIFEST:EMBED");
        println!("cargo:rustc-link-arg-bins=/MANIFESTINPUT:{dir}\\QuasarFiles.manifest");
        println!("cargo:rustc-link-arg-bins=/MANIFESTUAC:NO");
    }
}
