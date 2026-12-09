#include "mem_stats.h"

#define MAX(a, b) (a) > (b) ? (a) : (b)

static mem_stats_t *s_stats = NULL;
#ifdef _MSC_VER
static __declspec(thread) mem_stats_scope_t *active_scope;
#else
static _Thread_local mem_stats_scope_t *active_scope;
#endif

void mem_stats_scope_enter(mem_stats_scope_t *scope, mem_stats_t *stats)
{
	*scope	     = (mem_stats_scope_t){.parent = active_scope, .stats = stats};
	active_scope = scope;
}

void mem_stats_scope_leave(mem_stats_scope_t *scope)
{
	active_scope = scope->parent;
}

static mem_stats_t **current_collector(void)
{
	return active_scope ? &active_scope->stats : &s_stats;
}

const mem_stats_t *mem_stats_set(mem_stats_t *stats)
{
	mem_stats_t **collector = current_collector();
	const mem_stats_t *tmp	= *collector;

	*collector = stats;

	return tmp;
}

const mem_stats_t *mem_stats_get()
{
	return *current_collector();
}

void mem_stats_alloc(size_t size)
{
	mem_stats_t *stats = *current_collector();
	if (stats == NULL) {
		return;
	}

	stats->mem += size;
	stats->peak = MAX(stats->mem, stats->peak);
	stats->total += size;
	stats->allocs++;
}

void mem_stats_realloc(size_t old_size, size_t new_size)
{
	mem_stats_t *stats = *current_collector();
	if (stats == NULL) {
		return;
	}

	stats->mem += new_size - old_size;
	stats->peak = MAX(stats->mem, stats->peak);
	stats->total -= old_size;
	stats->total += new_size;
	stats->reallocs++;
}

void mem_stats_free(size_t size)
{
	mem_stats_t *stats = *current_collector();
	if (stats == NULL) {
		return;
	}

	stats->mem -= size;
}
