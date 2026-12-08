fn main() {
    pkg_config::probe_library("libarchive").expect("libarchive development files");
}
