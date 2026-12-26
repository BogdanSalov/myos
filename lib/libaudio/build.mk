$(eval $(call musl_shlib,audio,lib/libaudio/audio_service.c lib/libaudio/audio_stream.c lib/libaudio/music_remote.c,sys))
