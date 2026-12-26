ifneq ($(CXX_FOUND),)
$(eval $(call browser_dependency,zmij,libzmij.so,zmij.h zmij-to-chars.h,libzmij.a,yes))
endif
