licenses="LICENSE-MIT LICENSE-APACHE LICENSE-BOOST"

port_build() {
    cmake_port shared "$src" -DFASTFLOAT_TEST=OFF -DFASTFLOAT_INSTALL=ON
}
