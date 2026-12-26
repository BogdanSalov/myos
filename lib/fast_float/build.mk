ifneq ($(CXX_FOUND),)
$(eval $(call browser_dependency,fast_float,,fast_float/fast_float.h,,yes))
endif
