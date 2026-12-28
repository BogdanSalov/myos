LIBWEB_C := lib/libweb/network/fetch.c lib/libweb/network/session.c lib/libweb/html/document.c lib/libweb/style/cascade.c lib/libweb/layout/lines.c
$(eval $(call musl_shlib,web,$(LIBWEB_C),curl.so.4 lexbor.so.3 gd_rgba))
$(MUSL_OBJ)/lib/libweb/network/fetch.o $(MUSL_OBJ)/lib/libweb/network/session.o: $(call port_stamp,curl)
$(MUSL_OBJ)/lib/libweb/html/document.o $(MUSL_OBJ)/lib/libweb/style/cascade.o: $(call port_stamp,lexbor)
