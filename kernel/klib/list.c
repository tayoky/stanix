#include <kernel/list.h>
#include <kernel/kheap.h>
#include <kernel/string.h>
#include <kernel/spinlock.h>

void list_init(list_t *list) {
	memset(list, 0, sizeof(list_t));
}

void list_destroy(list_t *list) {
	(void)list;
}

void list_prepend(list_t *list, list_node_t *node) {
	node->prev = NULL;
	node->next = list->first;
	if (list->first) {
		list->first->prev = node;
	} else {
		list->last = node;
	}
	list->first = node;
}

void list_append(list_t *list, list_node_t *node) {
	node->prev = list->last;
	node->next = NULL;
	if (list->last) {
		list->last->next = node;
	} else {
		list->first = node;
	}
	list->last = node;
}

void list_add_after(list_t *list, list_node_t *ref, list_node_t *node) {
	if (!ref) {
		list_prepend(list, node);
		return;
	}

	node->prev = ref;
	node->next = ref->next;
	if (ref->next) {
		ref->next->prev = node;
	} else {
		list->last = node;
	}
	ref->next = node;
}

void list_add_before(list_t *list, list_node_t *ref, list_node_t *node) {
	if (ref) {
		list_add_after(list, ref->prev, node);
	} else {
		list_append(list, node);
	}
}

void list_remove(list_t *list, list_node_t *node) {
	if (!node) return;
	if (node->prev) {
		node->prev->next = node->next;
	} else {
		list->first = node->next;
	}
	if (node->next) {
		node->next->prev = node->prev;
	} else {
		list->last = node->prev;
	}
}
