# HTTP/2 framing and HPACK; curl uses the shared library, SDK also gets headers.
$(eval $(call port,nghttp2,system/libs/libnghttp2.so.14,,))
