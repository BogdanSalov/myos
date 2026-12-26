licenses=LICENSE

port_build() {
    for kind in static shared; do
        cmake_port $kind "$src" -DBROTLI_BUILD_TOOLS=OFF -DBROTLI_DISABLE_TESTS=ON
    done
}
