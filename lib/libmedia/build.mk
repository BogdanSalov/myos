# libmedia: music files (include/media.h). A new format is one more format_*.c here
# and in the list of media.c. minimp3 is a header with its code: warnings of
# other people's code are not ours (-isystem)
MEDIA_C := $(wildcard lib/libmedia/*.c)
$(eval $(call musl_shlib,media,$(MEDIA_C)))
$(MUSL_OBJ)/lib/libmedia/format_mp3.o: MUSL_CFLAGS += -isystem $(call third_party,minimp3) -Wno-unused-function
