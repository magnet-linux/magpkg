local pkgs = import '../packages/packages.libsonnet';
[{
  name: 'cxx-runtime-smoke',
  buildDeps: [pkgs.buildEnv],
  runDeps: [pkgs.cxxRuntime],
  build: |||
    set -eu
    mkdir -p /out/usr/bin
    # The public compiler defaults to static executables.
    printf '*self_spec:\n%%{shared:}\n\n' >dynamic.specs
    cat >main.cc <<'CXX'
    #include <atomic>
    #include <cstdint>
    #include <stdexcept>
    #include <string_view>
    struct Pair { std::uint64_t a, b; };
    int main() {
        std::atomic<Pair> value{Pair{20, 22}};
        auto pair = value.load();
        try {
            if (pair.a + pair.b == 42) throw std::runtime_error("ok");
        } catch (const std::exception& e) {
            return std::string_view(e.what()) != "ok";
        }
        return 1;
    }
    CXX
    exe=/out/usr/bin/cxx-runtime-smoke
    g++ -std=c++20 -specs=dynamic.specs main.cc -latomic -o "$exe"
    readelf -dW "$exe" >dynamic
    for soname in libstdc++.so.6 libgcc_s.so.1 libatomic.so.1; do
        grep -F "[$soname]" dynamic
    done
  |||,
}]
