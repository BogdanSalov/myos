ifneq ($(CXX_FOUND),)
$(eval $(call browser_dependency,simdutf,libsimdutf.so.39,simdutf.h,libsimdutf.a libsimdutf.so,yes))
endif
