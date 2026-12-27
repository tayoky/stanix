#ifndef KERNEL_LIST_H
#define KERNEL_LIST_H

#include <kernel/spinlock.h>
#include <kernel/macro.h>
#include <sys/types.h>

typedef struct list_node {
	struct list_node *next;
	struct list_node *prev;
} list_node_t;

typedef struct list {
	list_node_t *first_node;
	list_node_t *last_node;
	size_t node_count;
	spinlock_t lock;
} list_t;

void list_init(list_t *list);
void list_destroy(list_t *list);
void list_prepend(list_t *list, list_node_t *node);
void list_append(list_t *list, list_node_t *node);
void list_remove(list_t *list, list_node_t *node);
void list_add_after(list_t *list, list_node_t *ref, list_node_t *node);
void list_add_before(list_t *list, list_node_t *ref, list_node_t *node);
static inline int list_is_empty(list_t *list) {
	return list->first_node == NULL;
}

#define list_range_foreach(node, list, start, end) for (list_node_t *node = (start); node && node != (end); node = node->next)
#define list_foreach(node, list) list_range_foreach (node, list, (list)->first_node, NULL)

// OLD
#define foreach(node, list) list_foreach(node, list)

#endif
