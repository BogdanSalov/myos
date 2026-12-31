LIBWEB_C := lib/libweb/security/csp.c lib/libweb/network/fetch.c lib/libweb/network/session.c lib/libweb/html/document.c lib/libweb/html/forms.c lib/libweb/style/cascade.c lib/libweb/style/prepare.c lib/libweb/image/svg.c lib/libweb/layout/lines.c lib/libweb/script/runtime.c lib/libweb/script/dom.c lib/libweb/script/scripts.c lib/libweb/script/web_api.c
$(eval $(call musl_shlib,web,$(LIBWEB_C),curl.so.4 lexbor.so.3 gd_rgba quickjs.so.0 mbedtls))
$(MUSL_OBJ)/lib/libweb/network/fetch.o $(MUSL_OBJ)/lib/libweb/network/session.o: $(call port_stamp,curl)
$(MUSL_OBJ)/lib/libweb/html/document.o $(MUSL_OBJ)/lib/libweb/style/cascade.o $(MUSL_OBJ)/lib/libweb/style/prepare.o: $(call port_stamp,lexbor)
$(MUSL_OBJ)/lib/libweb/html/document.o $(addprefix $(MUSL_OBJ)/lib/libweb/script/,runtime.o dom.o scripts.o web_api.o): $(call port_stamp,quickjs) $(call port_stamp,lexbor)

$(MUSL_OBJ)/lib/libweb/script/web_api.o: $(call port_stamp,curl)

$(MUSL_OBJ)/lib/libweb/html/forms.o: $(call port_stamp,lexbor) $(call port_stamp,quickjs)

$(MUSL_OBJ)/lib/libweb/security/csp.o: $(MBEDTLS_STAMP) $(call port_stamp,curl)
