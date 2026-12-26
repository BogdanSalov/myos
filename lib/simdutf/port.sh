licenses="LICENSE-MIT LICENSE-APACHE"

port_build() {
    for kind in static shared; do
        cmake_port $kind "$src" -DSIMDUTF_TESTS=OFF -DSIMDUTF_TOOLS=OFF -DSIMDUTF_BENCHMARKS=OFF
    done
}
