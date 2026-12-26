# Git in /system/bin/git, with http:// and https:// through libcurl
GIT_ALIASES := git-remote-https git-upload-pack git-upload-archive git-receive-pack
$(eval $(call port,git,$(addprefix system/bin/git/,git git-remote-http $(GIT_ALIASES)),zlib curl,\
	system/bin/git/alias.c kernel/include/shared/myos_paths.h))
