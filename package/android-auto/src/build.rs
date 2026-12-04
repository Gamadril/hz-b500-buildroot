/// cflags/libs of the target libraries from pkg-config (Buildroot's wrapper)
fn pkg_config(args: &[&str]) -> Vec<String> {
    let tool = std::env::var("PKG_CONFIG").unwrap_or_else(|_| "pkg-config".into());
    let out = std::process::Command::new(&tool)
        .args(args)
        .args(["gstreamer-1.0", "gstreamer-app-1.0", "libdrm"])
        .output()
        .expect("run pkg-config");
    assert!(out.status.success(), "pkg-config: gstreamer-1.0/gstreamer-app-1.0/libdrm missing");
    String::from_utf8(out.stdout).unwrap().split_whitespace().map(String::from).collect()
}

fn main() {
    println!("cargo:rerun-if-env-changed=PKG_CONFIG");
    for f in ["gst_sink.c", "cedar_sink.h", "alsa_sink.c", "alsa_sink.h", "touch_input.c",
              "media_input.c", "touch_input.h"] {
        println!("cargo:rerun-if-changed=native/{f}");
    }
    if std::env::var_os("CARGO_FEATURE_CEDAR").is_some() {
        assert_eq!(
            std::env::var("CARGO_CFG_TARGET_OS").unwrap(),
            "linux",
            "the video sink requires Linux"
        );
        // HZ-B500 mainline: GStreamer (Cedrus v4l2slh264dec + kmssink) behind
        // the CedarC sink interface (cedar_sink.h).
        let mut gst = cc::Build::new();
        gst.file("native/gst_sink.c").flag_if_supported("-std=gnu11").warnings(true);
        for flag in pkg_config(&["--cflags"]) {
            gst.flag(&flag);
        }
        gst.compile("aa_cedar_sink");
        for lib in pkg_config(&["--libs"]) {
            if let Some(name) = lib.strip_prefix("-l") {
                println!("cargo:rustc-link-lib={name}");
            } else if let Some(dir) = lib.strip_prefix("-L") {
                println!("cargo:rustc-link-search=native={dir}");
            }
        }
        cc::Build::new()
            .file("native/alsa_sink.c")
            .flag_if_supported("-std=c11")
            .warnings(true)
            .compile("aa_alsa_sink");
        cc::Build::new()
            .file("native/touch_input.c")
            .file("native/media_input.c")
            .flag_if_supported("-std=c11")
            .warnings(true)
            .compile("aa_touch_input");
        println!("cargo:rustc-link-lib=dl");
        println!("cargo:rustc-link-lib=pthread");
    }
    let out_dir_env = std::env::var_os("OUT_DIR").unwrap();
    let out_dir = std::path::Path::new(&out_dir_env);
    protobuf_codegen::Codegen::new()
        .out_dir(out_dir)
        .protoc()
        .includes(["protobuf"])
        .input("protobuf/Bluetooth.proto")
        .input("protobuf/StockBluetooth.proto")
        .input("protobuf/Wifi.proto")
        .cargo_out_dir("protobuf")
        .run_from_script();
}
