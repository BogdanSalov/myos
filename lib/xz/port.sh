# liblzma is 0BSD; the other licenses of XZ Utils are for programs that are not built
licenses="COPYING COPYING.0BSD"

port_build() {
    for kind in static shared; do
        cmake_port $kind "$src" -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF -DXZ_TOOL_LZMADEC=OFF \
            -DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF -DXZ_DOC=OFF -DXZ_NLS=OFF \
            -DXZ_SYMBOL_VERSIONING=generic
    done
}
