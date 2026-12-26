licenses=LICENSE

port_build() {
    for kind in static shared; do
        cmake_port $kind "$src" -DZMIJ_TEST=OFF -DZMIJ_EXAMPLE=OFF
    done
}
