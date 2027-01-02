licenses=LICENSE
port_build() {
    # The parser makes its nodes with the function of the document, like
    # createElement() does: that is how the browser learns of new elements.
    python3 - "$src" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1])/"source/lexbor/html/tree.h"
s=p.read_text()
a="""    return (lxb_dom_node_t *) lxb_html_interface_create(tree->document,
                                                        tag_id, ns);"""
if s.count(a)!=1: raise SystemExit("Lexbor patch anchor changed")
p.write_text(s.replace(a,"""    return (lxb_dom_node_t *) lxb_dom_document_create_interface(
        lxb_dom_interface_document(tree->document), tag_id, ns);"""))
PY
    cmake_port shared "$src" -DLEXBOR_BUILD_SHARED=ON -DLEXBOR_BUILD_STATIC=ON \
        -DLEXBOR_BUILD_TESTS=OFF -DLEXBOR_BUILD_EXAMPLES=OFF -DLEXBOR_BUILD_UTILS=OFF \
        -DLEXBOR_WITHOUT_THREADS=ON
}
