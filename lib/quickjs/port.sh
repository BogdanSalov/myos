# Build only the upstream interpreter and its core support sources.
licenses=LICENSE

port_build() {
    mkdir -p "$work/obj" "$stage/usr/include/quickjs" "$stage/usr/lib"
    # Patch the private pinned source copy, not upstream or the shared fetch cache.
    # All page-originated string compilation in this QuickJS revision passes
    # through JS_EvalObject; host JS_Eval remains available for vetted scripts.
    python3 - "$src" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1])
p=root/"quickjs.c"
s=p.read_text()
def once(s,a,b):
    if s.count(a)!=1: raise SystemExit("QuickJS CSP patch anchor changed: "+a[:80])
    return s.replace(a,b,1)
s=once(s,"    JSValue eval_obj;","    JSValue eval_obj;\n    int deny_dynamic_code;")
s=once(s,"    if (!JS_IsString(val))\n        return JS_DupValue(ctx, val);\n    str = JS_ToCStringLen(ctx, &len, val);","    if (!JS_IsString(val))\n        return JS_DupValue(ctx, val);\n    if (ctx->deny_dynamic_code)\n        return JS_ThrowTypeError(ctx, \"CSP blocks dynamic code compilation\");\n    str = JS_ToCStringLen(ctx, &len, val);")
s=once(s,"void JS_SetContextOpaque(JSContext *ctx, void *opaque)","void JS_SetDynamicCodeAllowed(JSContext *ctx, int allowed)\n{\n    ctx->deny_dynamic_code = !allowed;\n}\n\nvoid JS_SetContextOpaque(JSContext *ctx, void *opaque)")
p.write_text(s)
p=root/"quickjs.h";s=p.read_text()
s=once(s,"void JS_SetContextOpaque(JSContext *ctx, void *opaque);","void JS_SetContextOpaque(JSContext *ctx, void *opaque);\nvoid JS_SetDynamicCodeAllowed(JSContext *ctx, int allowed);")
p.write_text(s)
PY
    cd "$work/obj"
    for unit in quickjs dtoa libregexp libunicode cutils; do
        logged "compile-$unit" "$MUSL_CC" $CFLAGS $CPPFLAGS -fPIC -fwrapv -fno-strict-aliasing \
            -D_GNU_SOURCE "-DCONFIG_VERSION=\"$version\"" -I"$src" -c "$src/$unit.c" -o "$unit.o"
    done
    logged link "$MUSL_CC" -shared $LDFLAGS -Wl,-soname,libquickjs.so.0 \
        -o "$stage/usr/lib/libquickjs.so.0" quickjs.o dtoa.o libregexp.o libunicode.o cutils.o -lm -lpthread
    ln -s libquickjs.so.0 "$stage/usr/lib/libquickjs.so"
    logged archive "$AR" rcs "$stage/usr/lib/libquickjs.a" quickjs.o dtoa.o libregexp.o libunicode.o cutils.o
    cp "$src/quickjs.h" "$stage/usr/include/quickjs/"
}
