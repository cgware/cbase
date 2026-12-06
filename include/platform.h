#ifndef PLATFORM_H
#define PLATFORM_H

#if defined(WIN32) || defined(_WIN32) || defined(__WIN32__) || defined(__NT__)
	#define C_WIN
	#define C_PATH_SEP "\\"
	#if defined(_WIN64)
		#define C_WIN64
	#else
		#define C_WIN32
	#endif
#elif __linux__
	#define C_LINUX
	#define C_PATH_SEP "/"
#else
	#error "Platform not supported"
#endif

#define C_MAX_PATH 256

#endif
