USER_LIB_C += lib/libaudio/audio_service.c
$(eval $(call musl_shlib,audio,lib/libaudio/audio_service.c,sys))
