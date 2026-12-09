#ifndef ALLOCATOR_H
#define ALLOCATOR_H

#include <stddef.h>

typedef struct alloc_s alloc_t;
struct alloc_s {
	void *(*alloc)(alloc_t *alloc, size_t size);
	int (*realloc)(alloc_t *alloc, void **ptr, size_t *old_size, size_t new_size);
	void (*free)(alloc_t *alloc, void *ptr, size_t size);
	void *priv;
};

#define alloc_alloc(_alloc, _size)			  (_alloc)->alloc(_alloc, _size)
#define alloc_realloc(_alloc, _ptr, _old_size, _new_size) ((_alloc)->realloc ? (_alloc)->realloc(_alloc, _ptr, _old_size, _new_size) : 1)
#define alloc_free(_alloc, _ptr, _size)                                                                                                    \
	if ((_alloc)->free) {                                                                                                              \
		(_alloc)->free(_alloc, _ptr, _size);                                                                                       \
	}

#endif
