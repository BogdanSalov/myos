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
s=once(s,"    if (!JS_IsString(val))\n        return JS_DupValue(ctx, val);\n    str = JS_ToCStringLen(ctx, &len, val);","    if (!JS_IsString(val))\n        return JS_DupValue(ctx, val);\n    if (ctx->deny_dynamic_code)\n        return JS_ThrowEvalError(ctx, \"CSP blocks dynamic code compilation\");\n    str = JS_ToCStringLen(ctx, &len, val);")
s=once(s,"void JS_SetContextOpaque(JSContext *ctx, void *opaque)","void JS_SetDynamicCodeAllowed(JSContext *ctx, int allowed)\n{\n    ctx->deny_dynamic_code = !allowed;\n}\n\nvoid JS_SetContextOpaque(JSContext *ctx, void *opaque)")
s=once(s,"JSValue __attribute__((format(printf, 2, 3))) JS_ThrowTypeError(JSContext *ctx, const char *fmt, ...)\n{","""static JSValue __attribute__((format(printf, 2, 3))) JS_ThrowEvalError(JSContext *ctx, const char *fmt, ...)
{
    JSValue val;
    va_list ap;

    va_start(ap, fmt);
    val = JS_ThrowError(ctx, JS_EVAL_ERROR, fmt, ap);
    va_end(ap);
    return val;
}

JSValue __attribute__((format(printf, 2, 3))) JS_ThrowTypeError(JSContext *ctx, const char *fmt, ...)
{""")
# for await must not call return() of an iterator that said it is done.
s=once(s,"            if (js_iterator_get_value_done(ctx, sp))\n                goto exception;\n            sp += 1;","            if (js_iterator_get_value_done(ctx, sp))\n                goto exception;\n            sp += 1;\n            if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_BOOL && JS_VALUE_GET_BOOL(sp[-1])) {\n                JS_FreeValue(ctx, sp[-5]);\n                sp[-5] = JS_UNDEFINED;\n            }")
# The browser fetches modules itself: it compiles one without resolving what it
# imports, asks for the names and links when all of them are there.
s=once(s,"        m->func_obj = fun_obj;\n        if (js_resolve_module(ctx, m) < 0)","        m->func_obj = fun_obj;\n        if (!(flags & JS_EVAL_FLAG_NO_RESOLVE) && js_resolve_module(ctx, m) < 0)")
s=once(s,"(flag == JS_FREE_MODULE_NOT_RESOLVED && !m->resolved)","(flag == JS_FREE_MODULE_NOT_RESOLVED && !m->resolved && !ctx->rt->dynamic_import)")
s=once(s,"    void *module_loader_opaque;","    void *module_loader_opaque;\n    JSDynamicImportFunc *dynamic_import;\n    void *dynamic_import_opaque;")
s=once(s,"    JS_LoadModuleInternal(ctx, basename, filename,\n                          resolving_funcs, attributes);","""    if (ctx->rt->dynamic_import) {
        int r = ctx->rt->dynamic_import(ctx, basename, filename, resolving_funcs[0], resolving_funcs[1], ctx->rt->dynamic_import_opaque);
        JS_FreeCString(ctx, filename);
        if (r < 0)
            goto exception;
        JS_FreeCString(ctx, basename);
        return JS_UNDEFINED;
    }
    JS_LoadModuleInternal(ctx, basename, filename,
                          resolving_funcs, attributes);""")
s=once(s,"int JS_ResolveModule(JSContext *ctx, JSValueConst obj)","""int JS_GetModuleRequestCount(JSModuleDef *m)
{
    return m->req_module_entries_count;
}

JSAtom JS_GetModuleRequestName(JSContext *ctx, JSModuleDef *m, int i)
{
    return JS_DupAtom(ctx, m->req_module_entries[i].module_name);
}

void JS_SetDynamicImportFunc(JSRuntime *rt, JSDynamicImportFunc *fn, void *opaque)
{
    rt->dynamic_import = fn;
    rt->dynamic_import_opaque = opaque;
}

int JS_ResolveModule(JSContext *ctx, JSValueConst obj)""")
p.write_text(s)
p=root/"quickjs.h";s=p.read_text()
s=once(s,"#define JS_EVAL_FLAG_ASYNC (1 << 7)","#define JS_EVAL_FLAG_ASYNC (1 << 7)\n/* a module: don't look for what it imports */\n#define JS_EVAL_FLAG_NO_RESOLVE (1 << 8)")
s=once(s,"/* JS Job support */","""int JS_GetModuleRequestCount(JSModuleDef *m);
JSAtom JS_GetModuleRequestName(JSContext *ctx, JSModuleDef *m, int i);
/* import(): the host settles the promise when the module is there. -1: exception */
typedef int JSDynamicImportFunc(JSContext *ctx, const char *basename, const char *specifier, JSValueConst resolve, JSValueConst reject, void *opaque);
void JS_SetDynamicImportFunc(JSRuntime *rt, JSDynamicImportFunc *fn, void *opaque);

/* JS Job support */""")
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
