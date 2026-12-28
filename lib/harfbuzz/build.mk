# OpenType shaping with FreeType interop; only enabled with the target C++ SDK.
$(eval $(call port,harfbuzz,system/libs/libharfbuzz.so.0,freetype libcxx,))
